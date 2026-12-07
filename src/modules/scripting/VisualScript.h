#pragma once
// Scripting visual en tiempo de ejecución: los grafos se cargan de un archivo
// de texto, se validan y se interpretan; al cambiar el archivo se recargan sin
// recompilar nada y conservando las variables (por nombre).
//
// Formato (una instrucción por línea, '#' comenta):
//   var <nombre> <valor>            variable global
//   node <id> <Tipo> [argumento]    nodo
//   exec <desde> <pin> <hasta>      flujo de ejecución (pin de salida del nodo origen)
//   data <desde> <hasta> <entrada>  la salida de <desde> alimenta la entrada <entrada> de <hasta>
//
// Tipos: Event(nombre) Const(v) GetVar(n) SetVar(n) Add Sub Mul Div Less Greater
//   Equal And Or Not Branch Sequence(n) ForLoop(varIndice) CallHost(fn) Print
//   Pines de ejecución: Branch 0=true 1=false; Sequence 0..n-1; ForLoop 0=cuerpo 1=fin;
//   el resto solo el pin 0 ("siguiente").
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace script {

// Punto de extensión para otros lenguajes. Un host C# (hostfxr) implementaría esta
// interfaz; NO se incluye ninguna implementación C# en este módulo.
class IScriptHost {
public:
    virtual ~IScriptHost() = default;
    virtual bool load(const std::filesystem::path& file) = 0;
    virtual bool reloadIfChanged() = 0;
    virtual void update(double dt) = 0;
    virtual void fireEvent(const std::string& name) = 0;
    virtual const std::string& lastError() const = 0;
};

using HostFunction = std::function<double(const double* args, int count)>;

struct Node {
    int id = 0;
    std::string type, arg;
    double value = 0.0;
    std::vector<int> execOut;        // pin -> id del nodo (0 = nada)
    std::vector<int> dataIn;         // entrada -> id del nodo (0 = ninguno)
};

struct Program {
    std::map<int, Node> nodes;
    std::map<std::string, double> vars;
    static bool parse(const std::string& text, Program& out, std::string& error);
};

class ScriptRuntime : public IScriptHost {
public:
    size_t stepLimit = 20000;                        // por evento: corta bucles infinitos
    std::function<void(const std::string&)> printSink;  // por defecto, se acumula en output()

    void registerFunction(const std::string& name, HostFunction fn) { functions_[name] = std::move(fn); }
    bool loadText(const std::string& text);
    bool load(const std::filesystem::path& file) override;
    bool reloadIfChanged() override;
    void update(double dt) override;
    void fireEvent(const std::string& name) override;
    const std::string& lastError() const override { return error_; }

    double var(const std::string& name) const;
    void setVar(const std::string& name, double v) { vars_[name] = v; }
    const std::map<std::string, double>& vars() const { return vars_; }
    const std::vector<std::string>& output() const { return output_; }
    size_t lastStepCount() const { return steps_; }

    // Serialización del estado para la recarga del módulo.
    std::string saveState() const;
    void restoreState(const std::string& text);

private:
    bool run(int nodeId);
    bool eval(int nodeId, int depth, double& out);
    bool fail(const std::string& message) { error_ = message; return false; }

    Program program_;
    std::map<std::string, double> vars_;
    std::map<std::string, HostFunction> functions_;
    std::vector<std::string> output_;
    std::string error_;
    std::filesystem::path file_;
    std::filesystem::file_time_type stamp_{};
    size_t steps_ = 0;
};

}  // namespace script
