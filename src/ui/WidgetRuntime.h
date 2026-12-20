#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace rpge::ui {
struct WidgetDocument {
    static constexpr std::uint32_t FormatVersion=1;
    std::string html,css,javascript;
    bool load(const std::string& path,std::string* error=nullptr);
    bool save(const std::string& path,std::string* error=nullptr) const;
    static WidgetDocument createDefault();
};
struct WidgetHandle {
    static constexpr std::uint32_t Invalid=0xFFFFFFFFu;
    std::uint32_t index=Invalid,generation=0;
    explicit operator bool() const noexcept{return index!=Invalid;}
    friend bool operator==(WidgetHandle a,WidgetHandle b) noexcept {
        return a.index==b.index&&a.generation==b.generation;
    }
};
struct WidgetBounds {float x=0,y=0,width=0,height=0;};
struct WidgetFrame {
    std::uint32_t width=0,height=0;
    std::uint64_t revision=0;
    std::vector<std::uint8_t> rgba8;
};
struct WidgetBackendInfo {
    void* nativeWindow=nullptr;
    std::uint32_t width=0,height=0;
    float deviceScale=1.0f;
    std::string platform,preferredBackend;
};
class IWidgetBackend {
public:
    virtual ~IWidgetBackend()=default;
    virtual bool initialize(const WidgetBackendInfo&,std::string& error)=0;
    virtual void shutdown() noexcept=0;
    virtual bool create(WidgetHandle,const WidgetDocument&,std::string& error)=0;
    virtual void destroy(WidgetHandle) noexcept=0;
    virtual bool setBounds(WidgetHandle,const WidgetBounds&,std::string& error)=0;
    virtual bool setVisible(WidgetHandle,bool,std::string& error)=0;
    virtual bool setBinding(WidgetHandle,std::string_view,std::string_view,std::string&)=0;
    virtual bool dispatchEvent(WidgetHandle,std::string_view,std::string_view,std::string&)=0;
    virtual bool render(WidgetHandle,WidgetFrame&,std::string& error)=0;
    virtual bool renderComposition(std::uint32_t,std::uint32_t,WidgetFrame&,std::string& error) {
        error = "This widget backend does not provide a composed surface";
        return false;
    }
};
struct WidgetComponentDescriptor {
    const char* name;const char* category;const char* html;const char* css;const char* description;
};
const std::vector<WidgetComponentDescriptor>& widgetComponentCatalog();
class WidgetRuntime {
    struct Slot;
public:
    WidgetRuntime();~WidgetRuntime();
    WidgetRuntime(const WidgetRuntime&)=delete;
    WidgetRuntime& operator=(const WidgetRuntime&)=delete;
    bool initialize(std::unique_ptr<IWidgetBackend>,const WidgetBackendInfo&,std::string* error=nullptr);
    void shutdown() noexcept;
    WidgetHandle create(const WidgetDocument&,const WidgetBounds&,std::string* error=nullptr);
    bool destroy(WidgetHandle);bool valid(WidgetHandle) const noexcept;
    bool setBounds(WidgetHandle,const WidgetBounds&,std::string* error=nullptr);
    bool setVisible(WidgetHandle,bool,std::string* error=nullptr);
    bool setBinding(WidgetHandle,std::string_view,std::string_view,std::string* error=nullptr);
    bool dispatchEvent(WidgetHandle,std::string_view,std::string_view payload="{}",std::string* error=nullptr);
    bool render(WidgetHandle,WidgetFrame&,std::string* error=nullptr);
    bool renderComposition(std::uint32_t width,std::uint32_t height,
                           WidgetFrame& frame,std::string* error=nullptr);
    bool available() const noexcept{return backend_!=nullptr;}
    std::size_t size() const noexcept;
private:
    struct Slot {
        WidgetDocument document;WidgetBounds bounds;
        std::uint32_t generation=1,nextFree=WidgetHandle::Invalid;
        bool alive=false,visible=true;
    };
    Slot* find(WidgetHandle) noexcept;
    const Slot* find(WidgetHandle) const noexcept;
    std::vector<Slot> slots_;
    std::uint32_t freeHead_=WidgetHandle::Invalid;
    std::size_t count_=0;
    std::unique_ptr<IWidgetBackend> backend_;
};
} // namespace rpge::ui
