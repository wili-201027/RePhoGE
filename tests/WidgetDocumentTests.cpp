#include "ui/WidgetRuntime.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <filesystem>
int main() {
 using namespace rpge::ui;
 const auto path=std::filesystem::temp_directory_path()/"rephoge-widget-test.widget";
 auto source=WidgetDocument::createDefault();source.html="<main>test</main>";source.css="main{color:white;}";source.javascript="void 0;";
 std::string error;assert(source.save(path.string(),&error));
 WidgetDocument loaded;assert(loaded.load(path.string(),&error));
 assert(loaded.html==source.html&&loaded.css==source.css&&loaded.javascript==source.javascript);
 assert(widgetComponentCatalog().size()>=10);std::filesystem::remove(path);
}