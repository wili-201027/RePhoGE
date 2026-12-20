#pragma once
#include "core/LocalEditorBridge.h"
#include "ui/WidgetRuntime.h"
#include <mutex>
#include <unordered_map>

namespace rpge::ui {

// Remote WebView2 process backend. Rendering is produced by a separate
// widget-host process and returned as validated RGBA8 frames over the local
// authenticated editor bridge.
class BridgeWidgetBackend final : public IWidgetBackend {
public:
    explicit BridgeWidgetBackend(rpge::core::LocalEditorBridge& bridge):bridge_(bridge){}
    bool initialize(const WidgetBackendInfo&,std::string& error)override;
    void shutdown()noexcept override;
    bool create(WidgetHandle,const WidgetDocument&,std::string& error)override;
    void destroy(WidgetHandle)noexcept override;
    bool setBounds(WidgetHandle,const WidgetBounds&,std::string& error)override;
    bool setVisible(WidgetHandle,bool,std::string& error)override;
    bool setBinding(WidgetHandle,std::string_view,std::string_view,std::string& error)override;
    bool dispatchEvent(WidgetHandle,std::string_view,std::string_view,std::string& error)override;
    bool render(WidgetHandle,WidgetFrame&,std::string& error)override;
    bool renderComposition(std::uint32_t width,std::uint32_t height,
                           WidgetFrame& output,std::string& error)override;
    bool handleMessage(const rpge::json::Value& message);
    void flush();
    bool compose(std::uint32_t width,std::uint32_t height,WidgetFrame& output) const;

private:
    static std::uint64_t key(WidgetHandle h)noexcept{
        return (static_cast<std::uint64_t>(h.generation)<<32)|h.index;
    }
    bool send(rpge::json::Value::Object message,std::string& error);
    static bool decodeBase64(std::string_view text,std::vector<std::uint8_t>& output);
    rpge::core::LocalEditorBridge& bridge_;
    mutable std::mutex mutex_;
    struct Surface { WidgetFrame frame; WidgetBounds bounds; bool visible=true; };
    std::unordered_map<std::uint64_t,Surface> frames_;
    std::vector<rpge::json::Value> pendingCommands_;
    std::uint64_t surfaceRevision_=1;
    mutable std::uint64_t lastCompositeRevision_=0;
    mutable std::uint64_t compositeRevision_=0;
    mutable std::uint32_t compositeWidth_=0,compositeHeight_=0;
    mutable WidgetFrame compositeCache_;
    bool initialized_=false;
};

} // namespace rpge::ui
