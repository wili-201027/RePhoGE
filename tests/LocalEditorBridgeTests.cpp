#include "core/LocalEditorBridge.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <filesystem>
#include <thread>

int main(){
    using namespace rpge::core;
    LocalEditorBridge bridge;
    const auto file=(std::filesystem::temp_directory_path()/"rephoge-bridge.endpoint").string();
    std::string error;
    assert(bridge.start(0,file,&error));
    assert(bridge.running()&&bridge.port()!=0&&bridge.token().size()==64);
    assert(std::filesystem::exists(file));
    BridgeMessage empty;assert(!bridge.poll(empty));
    assert(bridge.droppedMessages()==0);
    bridge.stop();assert(!bridge.running());
    std::filesystem::remove(file);
}