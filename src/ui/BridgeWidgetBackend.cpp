#include "ui/BridgeWidgetBackend.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <limits>

namespace rpge::ui {
using rpge::json::Value;

bool BridgeWidgetBackend::initialize(const WidgetBackendInfo&,std::string& error){
    if(!bridge_.running()){error="Local runtime bridge is not running";return false;}
    initialized_=true;
    bridge_.broadcast("widget-host",Value::Object{{"type","widget-host.ping"}});
    return true;
}
void BridgeWidgetBackend::shutdown()noexcept{
    if(initialized_)bridge_.broadcast("widget-host",Value::Object{{"type","widget-host.shutdown"}});
    std::lock_guard<std::mutex> lock(mutex_);
    frames_.clear();pendingCommands_.clear();initialized_=false;
}
bool BridgeWidgetBackend::send(Value::Object message,std::string& error){
    if(!initialized_){error="Widget bridge backend is not initialized";return false;}
    Value command(std::move(message));
    if(bridge_.broadcast("widget-host",command)>0)return true;
    std::lock_guard<std::mutex> lock(mutex_);
    constexpr std::size_t MaxPendingCommands=256;
    if(pendingCommands_.size()>=MaxPendingCommands){
        error="Widget-host command queue is full";return false;
    }
    pendingCommands_.push_back(std::move(command));
    return true;
}
void BridgeWidgetBackend::flush(){
    if(!initialized_)return;
    std::vector<Value> pending;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending.swap(pendingCommands_);
    }
    std::vector<Value> unsent;
    for(auto& command:pending){
        if(bridge_.broadcast("widget-host",command)==0)unsent.push_back(std::move(command));
    }
    if(!unsent.empty()){
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& command:unsent){
            if(pendingCommands_.size()>=256)break;
            pendingCommands_.push_back(std::move(command));
        }
    }
}
bool BridgeWidgetBackend::create(WidgetHandle h,const WidgetDocument& d,std::string& error){
    const std::string id=std::to_string(h.index)+":"+std::to_string(h.generation);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        frames_.erase(key(h));++surfaceRevision_;
        frames_[key(h)].bounds={0,0,1280,720};
    }
    return send(Value::Object{{"type","widget.create"},{"widgetId",id},
        {"html",d.html},{"css",d.css},{"javascript",d.javascript}},error);
}
void BridgeWidgetBackend::destroy(WidgetHandle h)noexcept{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        frames_.erase(key(h));++surfaceRevision_;
    }
    if(initialized_){
        std::string ignored;
        send(Value::Object{{"type","widget.destroy"},
            {"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)}},ignored);
    }
}
bool BridgeWidgetBackend::setBounds(WidgetHandle h,const WidgetBounds& b,std::string& error){
    if(!std::isfinite(b.x)||!std::isfinite(b.y)||!std::isfinite(b.width)||
       !std::isfinite(b.height)||b.width<0||b.height<0){error="Invalid widget bounds";return false;}
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& surface=frames_[key(h)];surface.bounds=b;++surfaceRevision_;
    }
    return send(Value::Object{{"type","widget.bounds"},
        {"widgetId",std::to_string(h.index)+":"+std::to_string(h.generation)},
        {"x",b.x},{"y",b.y},{"width",b.width},{"height",b.height}},error);
}
bool BridgeWidgetBackend::setVisible(WidgetHandle h,bool visible,std::string& error){
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto& surface=frames_[key(h)];surface.visible=visible;++surfaceRevision_;
    }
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
    if(it==frames_.end()||it->second.frame.rgba8.empty()){
        error="No WebView2 frame has arrived for this widget";return false;
    }
    frame=it->second.frame;return true;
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
    if(text.empty()||text.size()%4!=0||text.size()>24u*1024u*1024u)return false;
    std::size_t padding=0;
    if(text.back()=='='){padding=1;if(text.size()>=2&&text[text.size()-2]=='=')padding=2;}
    out.clear();out.reserve(text.size()/4*3-padding);
    for(std::size_t offset=0;offset<text.size();offset+=4){
        const bool last=offset+4==text.size();
        const unsigned char c0=static_cast<unsigned char>(text[offset]);
        const unsigned char c1=static_cast<unsigned char>(text[offset+1]);
        const unsigned char c2=static_cast<unsigned char>(text[offset+2]);
        const unsigned char c3=static_cast<unsigned char>(text[offset+3]);
        if(table[c0]<0||table[c1]<0)return false;
        const bool pad2=c2=='=',pad3=c3=='=';
        if((pad2&&!pad3)||((pad2||pad3)&&!last))return false;
        if(!pad2&&table[c2]<0)return false;
        if(!pad3&&!pad2&&table[c3]<0)return false;
        const std::uint32_t value=(static_cast<std::uint32_t>(table[c0])<<18)|
            (static_cast<std::uint32_t>(table[c1])<<12)|
            (pad2?0u:(static_cast<std::uint32_t>(table[c2])<<6))|
            ((pad2||pad3)?0u:static_cast<std::uint32_t>(table[c3]));
        out.push_back(static_cast<std::uint8_t>((value>>16)&255));
        if(!pad2)out.push_back(static_cast<std::uint8_t>((value>>8)&255));
        if(!pad3)out.push_back(static_cast<std::uint8_t>(value&255));
        if(pad2&&(table[c1]&0x0F)!=0)return false;
        if(pad3&&!pad2&&(table[c2]&0x03)!=0)return false;
    }
    return true;
}

bool BridgeWidgetBackend::handleMessage(const Value& message){
    if(message["type"].string()!="widget.frame")return false;
    const auto id=message["widgetId"].string();
    const auto split=id.find(':');if(split==std::string::npos)return false;
    std::uint32_t index=0,generation=0;
    try{
        const auto first=std::stoul(id.substr(0,split));
        const auto second=std::stoul(id.substr(split+1));
        if(first>std::numeric_limits<std::uint32_t>::max()||
           second>std::numeric_limits<std::uint32_t>::max())return false;
        index=static_cast<std::uint32_t>(first);generation=static_cast<std::uint32_t>(second);
    }catch(...){return false;}
    const double wd=message["width"].number(),hd=message["height"].number();
    const double rd=message["revision"].number();
    if(wd<1||hd<1||wd>1920||hd>1080||rd<0||
       std::floor(wd)!=wd||std::floor(hd)!=hd)return false;
    const auto width=static_cast<std::uint32_t>(wd),height=static_cast<std::uint32_t>(hd);
    const auto revision=static_cast<std::uint64_t>(rd);
    const std::uint64_t bytes=static_cast<std::uint64_t>(width)*height*4;
    if(bytes>8u*1024u*1024u)return false;
    std::vector<std::uint8_t> pixels;
    if(!decodeBase64(message["rgbaBase64"].string(),pixels)||pixels.size()!=bytes)return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it=frames_.find((static_cast<std::uint64_t>(generation)<<32)|index);
    if(it==frames_.end())return false;
    auto& frame=it->second.frame;
    if(revision<=frame.revision)return true;
    frame.width=width;frame.height=height;frame.revision=revision;frame.rgba8=std::move(pixels);
    ++surfaceRevision_;return true;
}

bool BridgeWidgetBackend::compose(std::uint32_t width,std::uint32_t height,WidgetFrame& output)const{
    if(width==0||height==0||width>1920||height>1080)return false;
    const std::uint64_t byteCount=static_cast<std::uint64_t>(width)*height*4;
    if(byteCount>8u*1024u*1024u)return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if(lastCompositeRevision_==surfaceRevision_&&compositeWidth_==width&&
       compositeHeight_==height&&!compositeCache_.rgba8.empty()){
        output=compositeCache_;
        return false;
    }
    output.width=width;output.height=height;output.revision=++compositeRevision_;
    output.rgba8.assign(static_cast<std::size_t>(byteCount),0);
    for(const auto& item:frames_){
        const Surface& surface=item.second;
        const WidgetFrame& src=surface.frame;
        if(!surface.visible||src.rgba8.empty()||src.width==0||src.height==0||
           surface.bounds.width<=0||surface.bounds.height<=0)continue;
        const int left=static_cast<int>(std::floor(surface.bounds.x));
        const int top=static_cast<int>(std::floor(surface.bounds.y));
        const int right=static_cast<int>(std::ceil(surface.bounds.x+surface.bounds.width));
        const int bottom=static_cast<int>(std::ceil(surface.bounds.y+surface.bounds.height));
        for(int y=std::max(0,top);y<std::min(static_cast<int>(height),bottom);++y){
            const auto sy=static_cast<std::uint32_t>(std::clamp(
                static_cast<int>((y-surface.bounds.y)*src.height/surface.bounds.height),
                0,static_cast<int>(src.height)-1));
            for(int x=std::max(0,left);x<std::min(static_cast<int>(width),right);++x){
                const auto sx=static_cast<std::uint32_t>(std::clamp(
                    static_cast<int>((x-surface.bounds.x)*src.width/surface.bounds.width),
                    0,static_cast<int>(src.width)-1));
                const std::size_t si=(static_cast<std::size_t>(sy)*src.width+sx)*4;
                const std::size_t di=(static_cast<std::size_t>(y)*width+x)*4;
                const float sa=src.rgba8[si+3]/255.0f;
                const float da=output.rgba8[di+3]/255.0f;
                const float oa=sa+da*(1.0f-sa);
                if(oa<=1e-8f)continue;
                for(int channel=0;channel<3;++channel){
                    const float sc=src.rgba8[si+channel]/255.0f;
                    const float dc=output.rgba8[di+channel]/255.0f;
                    const float oc=(sc*sa+dc*da*(1.0f-sa))/oa;
                    output.rgba8[di+channel]=static_cast<std::uint8_t>(
                        std::clamp(oc*255.0f,0.0f,255.0f));
                }
                output.rgba8[di+3]=static_cast<std::uint8_t>(
                    std::clamp(oa*255.0f,0.0f,255.0f));
            }
        }
    }
    lastCompositeRevision_=surfaceRevision_;
    compositeWidth_=width;compositeHeight_=height;
    compositeCache_=output;
    return true;
}
bool BridgeWidgetBackend::renderComposition(
    std::uint32_t width,std::uint32_t height,WidgetFrame& output,std::string& error) {
    if(compose(width,height,output)) return true;
    // No new surface revision: preserve the last completed texture in the renderer.
    error.clear();
    return false;
}

void BridgeWidgetBackend::flush(){
    if(!initialized_)return;
    std::vector<Value> commands;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        commands.swap(pendingCommands_);
    }
    std::vector<Value> unsent;
    for(auto& command:commands)
        if(bridge_.broadcast("widget-host",command)==0)unsent.push_back(std::move(command));
    if(!unsent.empty()){
        std::lock_guard<std::mutex> lock(mutex_);
        for(auto& command:unsent){
            if(pendingCommands_.size()>=256)break;
            pendingCommands_.push_back(std::move(command));
        }
    }
}
} // namespace rpge::ui
