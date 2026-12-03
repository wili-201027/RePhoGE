#pragma once

// Editor-facing facade. A future editor only needs this header:
//   World world;  world.addObject("PointLight", "Lamp");
//   for (Property& p : world.objectProperties("Lamp")) ... build widgets ...
//   world.setObjectProperty("Lamp", "intensity", "4.5");
//   world.save("level.world");  world.load("level.world");
// Every mutation bumps `revision()` so the viewport knows when to rebake.

#include "lighting/Environment.h"

#include <algorithm>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

class World {
public:
    enum class ObjectKind { Light, Sky, Fog };
    struct ObjectInfo { std::string name; std::string className; ObjectKind kind; };

    lighting::Environment environment;
    std::string name = "Untitled";

    // ---- discovery (for "Add object" menus) -------------------------------
    static std::vector<std::string> creatableClasses() {
        return {"SunLight", "PointLight", "SpotLight", "SkyDomeLight", "CubemapSkyLight", "FogVolume"};
    }

    // ---- creation / removal -----------------------------------------------
    bool addObject(const std::string& className, const std::string& objectName) {
        if (!validObjectName(objectName) || hasObjectName(objectName)) return false;
        if (auto light = lighting::createLight(className)) {
            light->name = objectName;
            environment.addLight(std::move(light));
            return touch();
        }
        if (auto sky = lighting::createSkyLight(className)) {
            sky->name = objectName;
            environment.setSkyLight(std::move(sky), skyMaskOrAll());
            return touch();
        }
        if (className == "FogVolume") {
            lighting::FogVolume fog;
            fog.name = objectName;
            environment.addFog(fog);
            return touch();
        }
        return false;
    }
    bool removeObject(const std::string& objectName) {
        if (environment.removeLight(objectName)) return touch();
        if (environment.removeFog(objectName)) return touch();
        if (environment.skyLight() && environment.skyLight()->name == objectName) {
            environment.clearSkyLight();
            return touch();
        }
        return false;
    }
    std::vector<ObjectInfo> objects() const {
        std::vector<ObjectInfo> out;
        for (const auto& l : environment.lights()) out.push_back({l->name, l->className(), ObjectKind::Light});
        if (environment.skyLight()) out.push_back({environment.skyLight()->name, environment.skyLight()->className(), ObjectKind::Sky});
        for (const auto& f : environment.fogVolumes()) out.push_back({f->name, f->className(), ObjectKind::Fog});
        return out;
    }

    // ---- property access ---------------------------------------------------
    Reflectable* find(const std::string& objectName) {
        if (auto* l = environment.findLight(objectName)) return l;
        if (environment.skyLight() && environment.skyLight()->name == objectName) return environment.skyLight();
        for (const auto& f : environment.fogVolumes()) if (f->name == objectName) return f.get();
        return nullptr;
    }
    std::vector<Property> objectProperties(const std::string& objectName) {
        Reflectable* o = find(objectName);
        return o ? o->properties() : std::vector<Property>();
    }
    bool setObjectProperty(const std::string& objectName, const std::string& property,
                           const std::string& value,
                           MutationContext context = MutationContext::Editor) {
        if (context != MutationContext::Editor && context != MutationContext::Runtime)
            return false;
        Reflectable* o = find(objectName);
        if (!o || !o->setProperty(property, value, context)) return false;
        const lighting::SkyLight* sky = environment.skyLight();
        if (static_cast<const Reflectable*>(sky) == o) {
            environment.markSkyDirty();            // re-bake environment maps
        } else {
            environment.markDirty();
            if (dynamic_cast<lighting::SunLight*>(o)) environment.syncSkyWithSun();
        }
        return touch();
    }

    std::uint64_t revision() const { return revision_; }

    // ---- serialization (plain text, diff friendly) ---------------------------
    void serialize(std::ostream& out) {
        out << "RePhoGE-World 1\n[World]\nname=" << name << "\nskyRoomMask=" << environment.skyRoomMask() << "\n";
        const auto dump = [&](Reflectable& object) {
            out << "\n[" << object.className() << "]\n";
            for (const Property& p : object.properties()) {
                if (!p.derived) out << p.name << "=" << p.get() << "\n";
            }
        };
        for (const auto& l : environment.lights()) dump(*l);
        if (environment.skyLight()) dump(*environment.skyLight());
        for (const auto& f : environment.fogVolumes()) dump(*f);
    }
    bool save(const std::string& path) {
        std::ofstream file(path);
        if (!file) return false;
        serialize(file);
        return static_cast<bool>(file);
    }
    // Returns false (leaving the world untouched) if the file is malformed.
    bool deserialize(std::istream& in) {
        std::string line;
        if (!std::getline(in, line) || line != "RePhoGE-World 1") return false;
        lighting::Environment loaded;
        std::string worldName = name;
        std::uint32_t mask = 0xFFFFFFFFu;
        Reflectable* current = nullptr;
        std::string section;
        std::unique_ptr<lighting::SkyLight> pendingSky;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            if (line[0] == '[' && line.back() == ']') {
                section = line.substr(1, line.size() - 2);
                current = nullptr;
                if (section == "World") continue;
                if (auto light = lighting::createLight(section)) {
                    current = loaded.addLight(std::move(light));
                } else if (auto sky = lighting::createSkyLight(section)) {
                    if (pendingSky) return false;
                    pendingSky = std::move(sky);
                    current = pendingSky.get();
                } else if (section == "FogVolume") {
                    current = loaded.addFog(lighting::FogVolume());
                } else {
                    return false;
                }
                continue;
            }
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos) return false;
            const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
            if (section == "World") {
                if (key == "name") worldName = value;
                else if (key == "skyRoomMask") {
                    std::istringstream parser(value);
                    std::uint64_t parsed = 0;
                    if (!(parser >> parsed) || parsed > 0xFFFFFFFFu) return false;
                    parser >> std::ws;
                    if (!parser.eof()) return false;
                    mask = static_cast<std::uint32_t>(parsed);
                } else {
                    return false;
                }
            } else if (current) {
                if (!current->setLoadedProperty(key, value)) return false;
            } else {
                return false;
            }
        }
        if (pendingSky) loaded.setSkyLight(std::move(pendingSky), mask);
        if (!validObjectName(worldName) || hasDuplicateNames(loaded)) return false;
        environment = std::move(loaded);
        name = worldName;
        touch();
        return true;
    }
    bool load(const std::string& path) {
        std::ifstream file(path);
        return file && deserialize(file);
    }

private:
    std::uint64_t revision_ = 1;
    bool touch() { ++revision_; return true; }
    static bool validObjectName(const std::string& objectName) {
        return !objectName.empty() &&
            std::none_of(objectName.begin(), objectName.end(), [](unsigned char c) {
                return c < 0x20 || c == 0x7f;
            });
    }
    bool hasObjectName(const std::string& objectName) const {
        for (const ObjectInfo& object : objects()) if (object.name == objectName) return true;
        return false;
    }
    static bool hasDuplicateNames(const lighting::Environment& candidate) {
        std::vector<std::string> names;
        const auto addName = [&names](const std::string& candidateName) {
            if (!validObjectName(candidateName)) return false;
            for (const std::string& name : names) if (name == candidateName) return false;
            names.push_back(candidateName);
            return true;
        };
        for (const auto& light : candidate.lights()) if (!addName(light->name)) return true;
        if (candidate.skyLight() && !addName(candidate.skyLight()->name)) return true;
        for (const auto& fog : candidate.fogVolumes()) if (!addName(fog->name)) return true;
        return false;
    }
    std::uint32_t skyMaskOrAll() const {
        return environment.skyRoomMask() ? environment.skyRoomMask() : 0xFFFFFFFFu;
    }
};