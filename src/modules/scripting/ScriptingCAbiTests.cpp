#include "modules/scripting/ScriptingCAPI.h"

#include <cassert>
#include <cstring>
#include <iostream>

int main() {
    assert(rpge_script_runtime_abi_version() == 1);
    void* runtime = rpge_script_runtime_create();
    assert(runtime);

    constexpr char scriptText[] =
        "var counter 0\n"
        "node 1 Event OnStart\n"
        "node 2 GetVar counter\n"
        "node 3 Const 1\n"
        "node 4 Add\n"
        "node 5 SetVar counter\n"
        "exec 1 0 5\n"
        "data 2 4 0\n"
        "data 3 4 1\n"
        "data 4 5 0\n"
        "node 6 Event OnUpdate\n"
        "node 7 GetVar counter\n"
        "node 8 GetVar deltaTime\n"
        "node 9 Add\n"
        "node 10 SetVar counter\n"
        "exec 6 0 10\n"
        "data 7 9 0\n"
        "data 8 9 1\n"
        "data 9 10 0\n"
        "var root 0\n"
        "node 11 Event OnMath\n"
        "node 12 Const 16\n"
        "node 13 CallHost sqrt\n"
        "node 14 SetVar root\n"
        "exec 11 0 14\n"
        "data 12 13 0\n"
        "data 13 14 0\n";
    assert(rpge_script_runtime_load_text(runtime, scriptText));
    assert(rpge_script_runtime_fire_event(runtime, "OnStart"));
    assert(rpge_script_runtime_update(runtime, 0.5));
    assert(rpge_script_runtime_fire_event(runtime, "OnMath"));

    double value = 0.0;
    assert(rpge_script_runtime_get_variable(runtime, "counter", &value));
    assert(value == 1.5);
    assert(rpge_script_runtime_get_variable(runtime, "root", &value));
    assert(value == 4.0);
    assert(rpge_script_runtime_set_variable(runtime, "counter", 7.0));
    assert(rpge_script_runtime_get_variable(runtime, "counter", &value));
    assert(value == 7.0);

    constexpr char brokenScript[] =
        "node 1 Event OnStart\n"
        "node 2 Const 1\n"
        "node 3 Const 0\n"
        "node 4 Div\n"
        "node 5 Print\n"
        "exec 1 0 5\n"
        "data 2 4 0\n"
        "data 3 4 1\n"
        "data 4 5 0\n";
    assert(rpge_script_runtime_load_text(runtime, brokenScript));
    assert(!rpge_script_runtime_fire_event(runtime, "OnStart"));
    char error[64]{};
    const size_t errorLength =
        rpge_script_runtime_last_error(runtime, error, sizeof(error));
    assert(errorLength > 0);
    assert(std::strstr(error, "division by zero"));
    assert(!rpge_script_runtime_load_file(
        runtime, "__rephoge_missing_script_file__.vs"));
    std::memset(error, 0, sizeof(error));
    assert(rpge_script_runtime_last_error(runtime, error, sizeof(error)) > 0);
    assert(std::strstr(error, "cannot open"));
    rpge_script_runtime_destroy(runtime);
    assert(!rpge_script_runtime_load_text(nullptr, scriptText));

    std::cout << "ScriptingCAbiTests OK\n";
}
