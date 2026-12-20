#include "ui/BridgeWidgetBackend.h"
#include <algorithm>
#include <limits>

namespace rpge::ui {
using rpge::json::Value;

bool BridgeWidgetBackend::initialize(const WidgetBackendInfo&,std::string& error){
    if(!bridge_.running()){error="Local runtime bridge is not running";return false;}
    if(bridge_.broadcast("widget-host",Value::Object{{"type","widget-host.ping"}})==0){
        error="No authenticated WebView2 widget-host process is connected";return false;
    }
    initialized_=true;return true;
}
void BridgeWidgetBackend::shutdown()noexcept{
    if(initialized_)bridge_.broadcast("widget-host",Value::Object{{"type","widget-host.shutdown"}});
    std::lock_guard<std::mutex> lock(mutex_);frames_.clear();initialized_=false;
}
bool BridgeWidgetBackend::send(Value::Object message,std::string& error){
    if(!initialized_){error="Widget bridge backend is not initialized";return false;}
    if(bridge_.broadcast("widget-host",Value(std::move(message)))==0){
        error="No widget-host client is connected";return false;
    }
    return true;
}
bool BridgeWidgetBackend::create(WidgetHandle h,const WidgetDocument& d,std::string& error){
    const std::string id=std::to_string(h.index)+":"+std::to_string(h.generation);
    {
        std::lock_guard<std::mutex> lock(mutex_);frames_.erase(key(h));
    }
    return send(Value::Object{{"type","widget.create"},{"widgetId",id},
        {"html",d.html},{"css",d.css},{"javascript",d.javascript}},error);
}
void BridgeWidgetBackend::destroy(WidgetHandle h)noexcept{
    {std::lock_guard<std::mutex> lock(mutex_);frames_.erase(key(h));}
    if(initialized_)bridge_.broadcast("widget-host",Value::Object{
        {"type","widget.destroy"},{"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)}});
}
bool BridgeWidgetBackend::setBounds(WidgetHandle h,const WidgetBounds& b,std::string& error){
    if(!std::isfinite(b.x)||!std::isfinite(b.y)||!std::isfinite(b.width)||
       !std::isfinite(b.height)||b.width<0||b.height<0){error="Invalid widget bounds";return false;}
    return send(Value::Object{{"type","widget.bounds"},
        {"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)},
        {"x",b.x},{"y",b.y},{"width",b.width},{"height",b.height}},error);
}
bool BridgeWidgetBackend::setVisible(WidgetHandle h,bool visible,std::string& error){
    return send(Value::Object{{"type","widget.visible"},
        {"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)},
        {"visible",visible}},error);
}
bool BridgeWidgetBackend::setBinding(WidgetHandle h,std::string_view name,
                                     std::string_view value,std::string& error){
    return send(Value::Object{{"type","widget.binding"},
        {"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)},
        {"name",std::string(name)},{"value",std::string(value)}},error);
}
bool BridgeWidgetBackend::dispatchEvent(WidgetHandle h,std::string_view name,
                                        std::string_view payload,std::string& error){
    return send(Value::Object{{"type","widget.event"},
        {"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)},
        {"name",std::string(name)},{"payload",std::string(payload)}},error);
}
bool BridgeWidgetBackend::render(WidgetHandle h,WidgetFrame& frame,std::string& error){
    std::lock_guard<std::mutex> lock(mutex_);
    auto it=frames_.find(key(h));
    if(it==frames_.end()){error="No WebView2 frame has arrived for this widget";return false;}
    frame=it->second;return true;
}
bool BridgeWidgetBackend::decodeBase64(std::string_view text,std::vector<std::uint8_t>& out){
    static constexpr signed char invalid=-1;
    static const std::array<signed char,256> table=[] {
        std::array<signed char,256> t{};t.fill(invalid);
        for(int i=0;i<26;++i){t['A'+i]=static_cast<signed char>(i);t['a'+i]=static_cast<signed char>(i+26);}
        for(int i=0;i<10;++i)t['0'+i]=static_cast<signed char>(i+52);
        t[static_cast<unsigned char>('+')]=62;t[static_cast<unsigned char>('/')]=63;
        return t;
    }();
    if(text.size()%4!=0)return false;
    if(text.size()>24u*1024u*1024u)return false;
    out.clear();out.reserve(text.size()/4*3);
    std::uint32_t accumulator=0;int bits=0;bool padding=false;
    for(char raw:text){
        const auto c=static_cast<unsigned char>(raw);
        if(c=='='){padding=true;continue;}
        if(padding||table[c]==invalid)return false;
        accumulator=(accumulator<<6)|static_cast<unsigned char>(table[c]);bits+=6;
        if(bits>=8){bits-=8;out.push_back(static_cast<std::uint8_t>((accumulator>>bits)&255));}
    }
    const std::size_t pad=text.size()>=2&&text.back()=='='?
        (text[text.size()-2]=='='?2:1):0;
    if(pad>2||out.size()<pad)return false;
    if(pad)out.resize(out.size()-pad);
    return true;
}
bool BridgeWidgetBackend::handleMessage(const Value& message){
    if(message["type"].string()!="widget.frame")return false;
    const auto id=message["widgetId"].string();
    const auto split=id.find(':');if(split==std::string::npos)return false;
    std::uint32_t index=0,generation=0;
    try{
        index=static_cast<std::uint32_t>(std::stoul(id.substr(0,split)));
        generation=static_cast<std::uint32_t>(std::stoul(id.substr(split+1)));
    }catch(...){return false;}
    const auto width=static_cast<std::uint32_t>(message["width"].number());
    const auto height=static_cast<std::uint32_t>(message["height"].number());
    const auto revision=static_cast<std::uint64_t>(message["revision"].number());
    if(width==0||height==0||width>1920||height>1080)return false;
    const std::uint64_t bytes=static_cast<std::uint64_t>(width)*height*4;
    if(bytes>8u*1024u*1024u)return false;
    std::vector<std::uint8_t> pixels;
    if(!decodeBase64(message["rgbaBase64"].string(),pixels)||pixels.size()!=bytes)return false;
    WidgetFrame frame;frame.width=width;frame.height=height;frame.revision=revision;
    frame.rgba8=std::move(pixels);
    std::lock_guard<std::mutex> lock(mutex_);
    auto& existing=frames_[(static_cast<std::uint64_t>(generation)<<32)|index];
    if(revision<=existing.revision)return true;
    existing=std::move(frame);return true;
}
} // namespace rpge::ui
