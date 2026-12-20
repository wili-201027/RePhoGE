#include "ui/WidgetRuntime.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <utility>

namespace rpge::ui {
namespace {
constexpr std::uint64_t MaxSection=16ull*1024ull*1024ull;
bool readSection(std::istream& in,const char* expected,std::string& out) {
    std::string header;if(!std::getline(in,header))return false;
    std::istringstream parser(header);std::string label,extra;std::uint64_t size=0;
    if(!(parser>>label>>size)||label!=expected||(parser>>extra)||size>MaxSection)return false;
    out.resize(static_cast<std::size_t>(size));
    if(size&&!in.read(&out[0],static_cast<std::streamsize>(size)))return false;
    if(in.peek()=='\r')in.get();if(in.peek()=='\n')in.get();
    return true;
}
bool writeSection(std::ostream& out,const char* label,const std::string& data) {
    out<<label<<' '<<data.size()<<'\n';out.write(data.data(),static_cast<std::streamsize>(data.size()));
    out<<'\n';return static_cast<bool>(out);
}
const std::vector<WidgetComponentDescriptor> kCatalog={
 {"Canvas Panel","Layout","<div class=\"rpge-canvas-panel\"></div>",".rpge-canvas-panel{position:relative;width:100%;height:100%;}","Root canvas for absolute-positioned children."},
 {"Wrap Box","Layout","<div class=\"rpge-wrap-box\"></div>",".rpge-wrap-box{display:flex;flex-wrap:wrap;gap:8px;}","Flows children into new rows or columns."},
 {"Input","Controls","<input class=\"rpge-input\" type=\"text\" placeholder=\"Enter text\">",".rpge-input{box-sizing:border-box;padding:8px 10px;border:1px solid #53627a;border-radius:6px;background:#172235;color:#fff;}","Editable text field."},
 {"Image","Media","<img class=\"rpge-image\" src=\"\" alt=\"Image\">",".rpge-image{max-width:100%;height:auto;object-fit:contain;}","Responsive image."},
 {"Border","Layout","<div class=\"rpge-border\"></div>",".rpge-border{border:1px solid #53627a;border-radius:8px;}","Visual or grouping border."},
 {"Spacing","Layout","<div class=\"rpge-spacing\" aria-hidden=\"true\"></div>",".rpge-spacing{flex:1 1 auto;min-width:8px;min-height:8px;}","Flexible spacer."},
 {"List Box","Controls","<ul class=\"rpge-list-box\"><li>Item</li></ul>",".rpge-list-box{list-style:none;padding:0;margin:0;display:grid;gap:4px;}","Selectable list container."},
 {"Button","Controls","<button class=\"rpge-button\" type=\"button\">Button</button>",".rpge-button{padding:9px 14px;border:0;border-radius:6px;background:#286bba;color:white;cursor:pointer;}","Accessible interactive button."},
 {"Text","Content","<span class=\"rpge-text\">Text</span>",".rpge-text{color:#eaf1fa;}","Text label or rich text container."},
 {"Scroll Box","Layout","<div class=\"rpge-scroll-box\"></div>",".rpge-scroll-box{overflow:auto;overscroll-behavior:contain;}","Clipped scroll container."},
 {"Grid","Layout","<div class=\"rpge-grid\"></div>",".rpge-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px;}","Responsive CSS grid."},
 {"Progress Bar","Controls","<progress class=\"rpge-progress\" max=\"100\" value=\"50\"></progress>",".rpge-progress{width:100%;accent-color:#36c995;}","Accessible progress indicator."}
};
}
bool WidgetDocument::load(const std::string& path,std::string* error) {
 std::ifstream in(path,std::ios::binary);if(!in){if(error)*error="Could not open widget file: "+path;return false;}
 std::string signature;if(!std::getline(in,signature)||signature!="RePhoGE-Widget 1"){if(error)*error="Unsupported widget document header";return false;}
 WidgetDocument next;
 if(!readSection(in,"HTML",next.html)||!readSection(in,"CSS",next.css)||!readSection(in,"JS",next.javascript)){if(error)*error="Widget document is truncated or invalid";return false;}
 *this=std::move(next);return true;
}
bool WidgetDocument::save(const std::string& path,std::string* error) const {
 if(html.size()>MaxSection||css.size()>MaxSection||javascript.size()>MaxSection){if(error)*error="Widget section exceeds 16 MiB";return false;}
 std::ofstream out(path,std::ios::binary|std::ios::trunc);if(!out){if(error)*error="Could not create widget file: "+path;return false;}
 out<<"RePhoGE-Widget 1\n";
 if(!writeSection(out,"HTML",html)||!writeSection(out,"CSS",css)||!writeSection(out,"JS",javascript)){if(error)*error="Could not write widget document";return false;}return true;
}
WidgetDocument WidgetDocument::createDefault() {
 WidgetDocument d;d.html="<main class=\"rpge-widget\"><h1>New Widget</h1></main>";
 d.css=":root{color-scheme:dark;font-family:system-ui,sans-serif;}body{margin:0;background:transparent;color:#eef4fc;}.rpge-widget{padding:12px;}";
 d.javascript="window.addEventListener('DOMContentLoaded',()=>{document.documentElement.dataset.rpgeReady='true';});";return d;
}
const std::vector<WidgetComponentDescriptor>& widgetComponentCatalog(){return kCatalog;}
WidgetRuntime::WidgetRuntime()=default;WidgetRuntime::~WidgetRuntime(){shutdown();}
bool WidgetRuntime::initialize(std::unique_ptr<IWidgetBackend> backend,const WidgetBackendInfo& info,std::string* error) {
 shutdown();if(!backend){if(error)*error="No HTML widget backend was supplied";return false;}
 std::string message;if(!backend->initialize(info,message)){if(error)*error=message;backend->shutdown();return false;}backend_=std::move(backend);return true;
}
void WidgetRuntime::shutdown() noexcept {
 if(backend_){for(std::uint32_t i=0;i<slots_.size();++i)if(slots_[i].alive)backend_->destroy({i,slots_[i].generation});backend_->shutdown();backend_.reset();}
 slots_.clear();freeHead_=WidgetHandle::Invalid;count_=0;
}
WidgetRuntime::Slot* WidgetRuntime::find(WidgetHandle h) noexcept{return valid(h)?&slots_[h.index]:nullptr;}
const WidgetRuntime::Slot* WidgetRuntime::find(WidgetHandle h) const noexcept{return valid(h)?&slots_[h.index]:nullptr;}
bool WidgetRuntime::valid(WidgetHandle h) const noexcept{return h.index<slots_.size()&&slots_[h.index].alive&&slots_[h.index].generation==h.generation;}
WidgetHandle WidgetRuntime::create(const WidgetDocument& doc,const WidgetBounds& bounds,std::string* error) {
 if(!backend_){if(error)*error="Widget runtime has no browser backend";return {};}
 std::uint32_t index;if(freeHead_!=WidgetHandle::Invalid){index=freeHead_;freeHead_=slots_[index].nextFree;}else{if(slots_.size()>=WidgetHandle::Invalid)return {};index=static_cast<std::uint32_t>(slots_.size());slots_.emplace_back();}
 Slot& s=slots_[index];s.document=doc;s.bounds=bounds;s.visible=true;s.alive=true;s.nextFree=WidgetHandle::Invalid;WidgetHandle h{index,s.generation};
 std::string message;if(!backend_->create(h,doc,message)||!backend_->setBounds(h,bounds,message)){backend_->destroy(h);s.alive=false;++s.generation;s.nextFree=freeHead_;freeHead_=index;if(error)*error=message;return {};}
 ++count_;return h;
}
bool WidgetRuntime::destroy(WidgetHandle h){Slot* s=find(h);if(!s)return false;if(backend_)backend_->destroy(h);s->alive=false;++s->generation;if(s->generation==0)++s->generation;s->nextFree=freeHead_;freeHead_=h.index;--count_;return true;}
bool WidgetRuntime::setBounds(WidgetHandle h,const WidgetBounds& b,std::string* error){
 Slot* s=find(h);if(!s||!std::isfinite(b.x)||!std::isfinite(b.y)||!std::isfinite(b.width)||!std::isfinite(b.height)||b.width<0||b.height<0)return false;
 std::string message;if(backend_&&!backend_->setBounds(h,b,message)){if(error)*error=message;return false;}s->bounds=b;return true;
}
bool WidgetRuntime::setVisible(WidgetHandle h,bool v,std::string* error){Slot* s=find(h);if(!s)return false;std::string m;if(backend_&&!backend_->setVisible(h,v,m)){if(error)*error=m;return false;}s->visible=v;return true;}
bool WidgetRuntime::setBinding(WidgetHandle h,std::string_view n,std::string_view v,std::string* error){if(!valid(h)||!backend_)return false;std::string m;if(backend_->setBinding(h,n,v,m))return true;if(error)*error=m;return false;}
bool WidgetRuntime::dispatchEvent(WidgetHandle h,std::string_view n,std::string_view p,std::string* error){if(!valid(h)||!backend_)return false;std::string m;if(backend_->dispatchEvent(h,n,p,m))return true;if(error)*error=m;return false;}
bool WidgetRuntime::render(WidgetHandle h,WidgetFrame& f,std::string* error){const Slot* s=find(h);if(!s||!backend_||!s->visible)return false;std::string m;if(backend_->render(h,f,m))return true;if(error)*error=m;return false;}
bool WidgetRuntime::renderComposition(std::uint32_t width,std::uint32_t height,
                                      WidgetFrame& frame,std::string* error) {
    if(!backend_) return false;
    std::string message;
    if(backend_->renderComposition(width,height,frame,message)) return true;
    if(error) *error=message;
    return false;
}
std::size_t WidgetRuntime::size() const noexcept{return count_;}
} // namespace rpge::ui
