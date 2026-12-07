#include "modules/scripting/VisualScript.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace script;

static const char* kCounter = R"(
var counter 0
node 1 Event OnUpdate
node 2 GetVar counter
node 3 Const 1
node 4 Add
node 5 SetVar counter
exec 1 0 5
data 2 4 0
data 3 4 1
data 4 5 0
)";

int main() {
    // Evento + variables
    ScriptRuntime rt;
    assert(rt.loadText(kCounter));
    for (int i = 0; i < 5; ++i) rt.update(0.016);
    assert(rt.var("counter") == 5.0);

    // ForLoop + Branch + CallHost: suma 0..4 y llama a sqrt(16)
    ScriptRuntime loop;
    loop.registerFunction("sqrt", [](const double* a, int) { return std::sqrt(a[0]); });
    assert(loop.loadText(R"(
var sum 0
var r 0
node 1 Event OnStart
node 2 Const 5
node 3 ForLoop i
node 4 GetVar sum
node 5 GetVar i
node 6 Add
node 7 SetVar sum
node 8 Const 16
node 9 CallHost sqrt
node 10 SetVar r
node 11 GetVar sum
node 12 Const 10
node 13 Equal
node 14 Branch
node 15 Print
node 16 Const 111
node 17 Const 222
node 18 Print
exec 1 0 3
exec 3 0 7
exec 3 1 10
exec 10 0 14
exec 14 0 15
exec 14 1 18
data 2 3 0
data 4 6 0
data 5 6 1
data 6 7 0
data 8 9 0
data 9 10 0
data 11 13 0
data 12 13 1
data 13 14 0
data 16 15 0
data 17 18 0
)"));
    loop.fireEvent("OnStart");
    assert(loop.lastError().empty());
    assert(loop.var("sum") == 10.0 && loop.var("r") == 4.0);
    assert(loop.output().size() == 1 && loop.output()[0] == "111");   // rama verdadera

    // Bucle larguísimo: el límite de pasos lo corta con un error claro
    ScriptRuntime inf;
    inf.stepLimit = 1000;
    assert(inf.loadText(R"(
node 1 Event OnStart
node 2 Const 1000000000
node 3 ForLoop
node 4 Const 1
node 5 Print
exec 1 0 3
exec 3 0 5
data 2 3 0
data 4 5 0
)"));
    inf.printSink = [](const std::string&) {};
    inf.fireEvent("OnStart");
    assert(inf.lastError().find("step limit") != std::string::npos);

    // Errores de parseo
    ScriptRuntime bad;
    assert(!bad.loadText("node 1 Banana\n") && bad.lastError().find("unknown node type") != std::string::npos);
    assert(!bad.loadText("node 1 Add\nexec 1 0 9\n"));
    ScriptRuntime cyc;
    assert(cyc.loadText("var x 0\nnode 1 Event OnStart\nnode 2 Add\nnode 3 SetVar x\nexec 1 0 3\ndata 2 2 0\ndata 2 3 0\n"));
    cyc.fireEvent("OnStart");
    assert(cyc.lastError().find("too deep") != std::string::npos);

    // Hot-reload desde archivo conservando variables
    namespace fs = std::filesystem;
    const fs::path f = fs::temp_directory_path() / "rpge_test_script.vs";
    { std::ofstream(f) << kCounter; }
    ScriptRuntime hot;
    assert(hot.load(f));
    for (int i = 0; i < 3; ++i) hot.update(0.016);
    assert(hot.var("counter") == 3.0);
    // Cambia el script: ahora suma 10 y declara una variable nueva
    { std::ofstream(f) << std::string(kCounter).replace(std::string(kCounter).find("Const 1"), 7, "Const 10") << "var extra 7\n"; }
    fs::last_write_time(f, fs::file_time_type::clock::now() + std::chrono::seconds(3));
    hot.update(0.016);
    assert(hot.var("counter") == 13.0);   // conservó 3 y aplicó el comportamiento nuevo (+10)
    assert(hot.var("extra") == 7.0);
    // Un archivo roto no tumba el script en marcha
    { std::ofstream(f) << "node 1 Banana\n"; }
    fs::last_write_time(f, fs::file_time_type::clock::now() + std::chrono::seconds(6));
    hot.update(0.016);
    assert(!hot.lastError().empty());
    assert(hot.var("counter") == 23.0);   // el programa anterior sigue ejecutándose
    // Estado serializable
    ScriptRuntime other;
    other.restoreState(hot.saveState());
    assert(other.var("counter") == 23.0);
    fs::remove(f);
    std::cout << "ScriptingTests OK\n";
}
