#pragma once

// Generation-checked entity handles and packed sparse-set component storage.
// Mutations are single-writer; readers may use const access on the owning thread.
#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <typeindex>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

struct EntityHandle {
    static constexpr std::uint32_t InvalidIndex =
        std::numeric_limits<std::uint32_t>::max();

    std::uint32_t index = InvalidIndex;
    std::uint32_t generation = 0;

    explicit operator bool() const noexcept { return index != InvalidIndex; }
    friend bool operator==(EntityHandle a, EntityHandle b) noexcept {
        return a.index == b.index && a.generation == b.generation;
    }
    friend bool operator!=(EntityHandle a, EntityHandle b) noexcept {
        return !(a == b);
    }
};

struct EntityHandleHash {
    std::size_t operator()(EntityHandle handle) const noexcept {
        const std::uint64_t packed =
            (static_cast<std::uint64_t>(handle.generation) << 32) |
            handle.index;
        return std::hash<std::uint64_t>{}(packed);
    }
};

template <typename T>
class SparseSet {
public:
    using value_type = T;

    bool contains(EntityHandle entity) const noexcept {
        if (entity.index >= sparse_.size()) return false;
        const std::uint32_t slot = sparse_[entity.index];
        return slot != 0 && slot <= entities_.size() &&
               entities_[slot - 1] == entity;
    }

    T* get(EntityHandle entity) noexcept {
        if (!contains(entity)) return nullptr;
        return &values_[sparse_[entity.index] - 1];
    }
    const T* get(EntityHandle entity) const noexcept {
        if (!contains(entity)) return nullptr;
        return &values_[sparse_[entity.index] - 1];
    }

    template <typename... Args>
    T& emplace(EntityHandle entity, Args&&... args) {
        if (!entity) throw std::invalid_argument("Invalid entity handle");
        if (contains(entity)) {
            T* value = get(entity);
            *value = T(std::forward<Args>(args)...);
            return *value;
        }

        if (entity.index >= sparse_.size())
            sparse_.resize(static_cast<std::size_t>(entity.index) + 1, 0);

        entities_.push_back(entity);
        try {
            values_.emplace_back(std::forward<Args>(args)...);
        } catch (...) {
            entities_.pop_back();
            throw;
        }
        sparse_[entity.index] = static_cast<std::uint32_t>(entities_.size());
        return values_.back();
    }

    bool erase(EntityHandle entity) {
        if (!contains(entity)) return false;
        const std::size_t dense = sparse_[entity.index] - 1;
        const std::size_t last = values_.size() - 1;
        if (dense != last) {
            entities_[dense] = entities_[last];
            values_[dense] = std::move(values_[last]);
            sparse_[entities_[dense].index] =
                static_cast<std::uint32_t>(dense + 1);
        }
        entities_.pop_back();
        values_.pop_back();
        sparse_[entity.index] = 0;
        return true;
    }

    std::size_t size() const noexcept { return values_.size(); }
    const std::vector<EntityHandle>& entities() const noexcept {
        return entities_;
    }

private:
    std::vector<std::uint32_t> sparse_; // dense index + 1; zero means absent
    std::vector<EntityHandle> entities_;
    std::vector<T> values_;
};

class EntityRegistry {
    struct IStorage {
        virtual ~IStorage() = default;
        virtual void erase(EntityHandle entity) = 0;
    };

    template <typename T>
    struct Storage final : IStorage {
        SparseSet<T> values;
        void erase(EntityHandle entity) override { values.erase(entity); }
    };

public:
    EntityRegistry() = default;
    EntityRegistry(const EntityRegistry&) = delete;
    EntityRegistry& operator=(const EntityRegistry&) = delete;

    EntityHandle create() {
        std::uint32_t index;
        if (freeHead_ != EntityHandle::InvalidIndex) {
            index = freeHead_;
            freeHead_ = nextFree_[index];
        } else {
            if (generations_.size() >= EntityHandle::InvalidIndex)
                throw std::overflow_error("Entity index space exhausted");
            index = static_cast<std::uint32_t>(generations_.size());
            generations_.push_back(1);
            nextFree_.push_back(EntityHandle::InvalidIndex);
            alive_.push_back(0);
        }
        alive_[index] = 1;
        ++aliveCount_;
        return {index, generations_[index]};
    }

    bool valid(EntityHandle entity) const noexcept {
        return entity.index < alive_.size() &&
               alive_[entity.index] != 0 &&
               generations_[entity.index] == entity.generation;
    }

    bool destroy(EntityHandle entity) {
        if (!valid(entity)) return false;
        for (auto& entry : storages_) entry.second->erase(entity);

        alive_[entity.index] = 0;
        ++generations_[entity.index];
        if (generations_[entity.index] == 0) ++generations_[entity.index];
        nextFree_[entity.index] = freeHead_;
        freeHead_ = entity.index;
        --aliveCount_;
        return true;
    }

    void clear() {
        storages_.clear();
        generations_.clear();
        nextFree_.clear();
        alive_.clear();
        freeHead_ = EntityHandle::InvalidIndex;
        aliveCount_ = 0;
    }

    std::size_t size() const noexcept { return aliveCount_; }

    template <typename T, typename... Args>
    T& emplace(EntityHandle entity, Args&&... args) {
        requireValid(entity);
        return storage<T>().values.emplace(
            entity, std::forward<Args>(args)...);
    }

    template <typename T>
    T* get(EntityHandle entity) noexcept {
        if (!valid(entity)) return nullptr;
        auto found = storages_.find(std::type_index(typeid(T)));
        if (found == storages_.end()) return nullptr;
        return static_cast<Storage<T>*>(found->second.get())->values.get(entity);
    }

    template <typename T>
    const T* get(EntityHandle entity) const noexcept {
        if (!valid(entity)) return nullptr;
        auto found = storages_.find(std::type_index(typeid(T)));
        if (found == storages_.end()) return nullptr;
        return static_cast<const Storage<T>*>(found->second.get())->values.get(entity);
    }

    template <typename T>
    bool has(EntityHandle entity) const noexcept {
        return get<T>(entity) != nullptr;
    }

    template <typename T>
    bool remove(EntityHandle entity) {
        auto found = storages_.find(std::type_index(typeid(T)));
        if (found == storages_.end()) return false;
        return static_cast<Storage<T>*>(found->second.get())->values.erase(entity);
    }

    template <typename T, typename Function>
    void each(Function&& function) {
        auto found = storages_.find(std::type_index(typeid(T)));
        if (found == storages_.end()) return;
        auto& set = static_cast<Storage<T>*>(found->second.get())->values;
        std::size_t index = 0;
        // A callback may destroy the current entity. swap-erase keeps the next
        // live element at the same dense index, so only advance if unchanged.
        while (index < set.entities().size()) {
            const EntityHandle entity = set.entities()[index];
            T* value = set.get(entity);
            function(entity, *value);
            if (index < set.entities().size() &&
                set.entities()[index] == entity) {
                ++index;
            }
        }
    }

    template <typename T>
    std::vector<EntityHandle> view() const {
        std::vector<EntityHandle> result;
        auto found = storages_.find(std::type_index(typeid(T)));
        if (found == storages_.end()) return result;
        const auto& set =
            static_cast<const Storage<T>*>(found->second.get())->values;
        result = set.entities();
        return result;
    }

private:
    template <typename T>
    Storage<T>& storage() {
        const std::type_index type(typeid(T));
        auto& slot = storages_[type];
        if (!slot) slot = std::make_unique<Storage<T>>();
        return *static_cast<Storage<T>*>(slot.get());
    }

    void requireValid(EntityHandle entity) const {
        if (!valid(entity))
            throw std::out_of_range("Entity handle is stale or invalid");
    }

    std::vector<std::uint32_t> generations_;
    std::vector<std::uint32_t> nextFree_;
    std::vector<std::uint8_t> alive_;
    std::uint32_t freeHead_ = EntityHandle::InvalidIndex;
    std::size_t aliveCount_ = 0;
    std::unordered_map<std::type_index, std::unique_ptr<IStorage>> storages_;
};
