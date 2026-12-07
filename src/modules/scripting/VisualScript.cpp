#include "modules/scripting/VisualScript.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace script {
namespace {
bool isPure(const std::string& t) {
    return t == "Const" || t == "GetVar" || t == "Add" || t == "Sub" || t == "Mul" || t == "Div" ||
           t == "Less" || t == "Greater" || t == "Equal" || t == "And" || t == "Or" || t == "Not" ||
           t == "CallHost";
}
bool known(const std::string& t) {
    return isPure(t) || t == "Event" || t == "SetVar" || t == "Branch" || t == "Sequence" ||
           t == "ForLoop" || t == "Print";
}
}  // namespace

bool Program::parse(const std::string& text, Program& out, std::string& error) {
    out = Program();
    std::istringstream in(text);
    std::string line;
    int lineNo = 0;
    auto bad = [&](const std::string& m) { error = "line " + std::to_string(lineNo) + ": " + m; return false; };
    struct Link { int from, pin, to; int line; bool data; };
    std::vector<Link> links;
    while (std::getline(in, line)) {
        ++lineNo;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.erase(hash);
        std::istringstream ls(line);
        std::string kw;
        if (!(ls >> kw)) continue;
        if (kw == "var") {
            std::string name; double v = 0.0;
            if (!(ls >> name)) return bad("var needs a name");
            ls >> v;
            out.vars[name] = v;
        } else if (kw == "node") {
            Node n; std::string rest;
            if (!(ls >> n.id >> n.type) || n.id <= 0) return bad("node needs: <id> <Type>");
            if (!known(n.type)) return bad("unknown node type '" + n.type + "'");
            if (out.nodes.count(n.id)) return bad("duplicate node id " + std::to_string(n.id));
            ls >> n.arg;
            if (n.type == "Const") {
                try { n.value = std::stod(n.arg); } catch (...) { return bad("Const needs a number"); }
            }
            out.nodes[n.id] = n;
        } else if (kw == "exec") {
            Link l{0, 0, 0, lineNo, false};
            if (!(ls >> l.from >> l.pin >> l.to) || l.pin < 0 || l.pin > 64) return bad("exec needs: <from> <pin> <to>");
            links.push_back(l);
        } else if (kw == "data") {
            Link l{0, 0, 0, lineNo, true};
            if (!(ls >> l.from >> l.to >> l.pin) || l.pin < 0 || l.pin > 64) return bad("data needs: <from> <to> <input>");
            links.push_back(l);
        } else return bad("unknown keyword '" + kw + "'");
    }
    for (const Link& l : links) {
        lineNo = l.line;
        if (!out.nodes.count(l.from) || !out.nodes.count(l.to)) return bad("link references a missing node");
        Node& target = out.nodes[l.data ? l.to : l.from];
        std::vector<int>& slot = l.data ? target.dataIn : target.execOut;
        if (static_cast<int>(slot.size()) <= l.pin) slot.resize(l.pin + 1, 0);
        slot[l.pin] = l.data ? l.from : l.to;
    }
    return true;
}

bool ScriptRuntime::loadText(const std::string& text) {
    Program p;
    std::string err;
    if (!Program::parse(text, p, err)) return fail(err);
    // Las variables que ya existen (mismo nombre) conservan su valor; las nuevas toman el inicial.
    std::map<std::string, double> merged = p.vars;
    for (auto& kv : merged) { auto it = vars_.find(kv.first); if (it != vars_.end()) kv.second = it->second; }
    program_ = std::move(p);
    vars_ = std::move(merged);
    error_.clear();
    return true;
}

bool ScriptRuntime::load(const std::filesystem::path& file) {
    std::ifstream f(file);
    if (!f) return fail("cannot open " + file.string());
    std::stringstream ss; ss << f.rdbuf();
    file_ = file;
    std::error_code ec;
    stamp_ = std::filesystem::last_write_time(file, ec);
    return loadText(ss.str());
}

bool ScriptRuntime::reloadIfChanged() {
    if (file_.empty()) { error_.clear(); return false; }
    std::error_code ec;
    const auto now = std::filesystem::last_write_time(file_, ec);
    if (ec || now == stamp_) { error_.clear(); return false; }
    return load(file_);   // si el archivo nuevo es inválido, se conserva el programa anterior
}

void ScriptRuntime::update(double dt) {
    reloadIfChanged();
    const std::string reloadError = error_;
    vars_["deltaTime"] = dt;
    fireEvent("OnUpdate");
    if (error_.empty()) error_ = reloadError;
}

void ScriptRuntime::fireEvent(const std::string& name) {
    error_.clear();
    for (auto& kv : program_.nodes)
        if (kv.second.type == "Event" && kv.second.arg == name) {
            steps_ = 0;
            const int first = kv.second.execOut.empty() ? 0 : kv.second.execOut[0];
            if (first && !run(first)) return;
        }
}

double ScriptRuntime::var(const std::string& name) const {
    auto it = vars_.find(name);
    return it == vars_.end() ? 0.0 : it->second;
}

bool ScriptRuntime::eval(int id, int depth, double& out) {
    if (depth > 128) return fail("data graph too deep (cycle?)");
    if (id == 0) { out = 0.0; return true; }
    auto it = program_.nodes.find(id);
    if (it == program_.nodes.end()) return fail("missing node " + std::to_string(id));
    const Node& n = it->second;
    if (!isPure(n.type)) return fail("node " + std::to_string(id) + " (" + n.type + ") is not a value node");
    if (++steps_ > stepLimit) return fail("step limit exceeded");
    auto in = [&](size_t i, double& v) { return eval(i < n.dataIn.size() ? n.dataIn[i] : 0, depth + 1, v); };
    double a = 0, b = 0;
    if (n.type == "Const") { out = n.value; return true; }
    if (n.type == "GetVar") { out = var(n.arg); return true; }
    if (n.type == "Not") { if (!in(0, a)) return false; out = a == 0.0 ? 1.0 : 0.0; return true; }
    if (n.type == "CallHost") {
        auto f = functions_.find(n.arg);
        if (f == functions_.end()) return fail("host function '" + n.arg + "' not registered");
        double args[8]; int count = 0;
        for (size_t i = 0; i < n.dataIn.size() && i < 8; ++i) { if (!in(i, args[i])) return false; ++count; }
        out = f->second(args, count);
        return true;
    }
    if (!in(0, a) || !in(1, b)) return false;
    if (n.type == "Add") out = a + b;
    else if (n.type == "Sub") out = a - b;
    else if (n.type == "Mul") out = a * b;
    else if (n.type == "Div") { if (b == 0.0) return fail("division by zero"); out = a / b; }
    else if (n.type == "Less") out = a < b;
    else if (n.type == "Greater") out = a > b;
    else if (n.type == "Equal") out = std::abs(a - b) < 1e-12;
    else if (n.type == "And") out = (a != 0.0) && (b != 0.0);
    else if (n.type == "Or") out = (a != 0.0) || (b != 0.0);
    return true;
}

bool ScriptRuntime::run(int id) {
    // Cadena de ejecución iterativa: no consume pila con scripts largos.
    while (id != 0) {
        auto it = program_.nodes.find(id);
        if (it == program_.nodes.end()) return fail("missing node " + std::to_string(id));
        const Node& n = it->second;
        if (++steps_ > stepLimit) return fail("step limit exceeded (infinite loop?)");
        auto next = [&](size_t pin) { return pin < n.execOut.size() ? n.execOut[pin] : 0; };
        double v = 0.0;
        if (n.type == "SetVar") {
            if (!eval(n.dataIn.empty() ? 0 : n.dataIn[0], 0, v)) return false;
            vars_[n.arg] = v; id = next(0);
        } else if (n.type == "Print") {
            if (!eval(n.dataIn.empty() ? 0 : n.dataIn[0], 0, v)) return false;
            std::ostringstream os; os << v;
            if (printSink) printSink(os.str()); else output_.push_back(os.str());
            id = next(0);
        } else if (n.type == "Branch") {
            if (!eval(n.dataIn.empty() ? 0 : n.dataIn[0], 0, v)) return false;
            id = next(v != 0.0 ? 0 : 1);
        } else if (n.type == "Sequence") {
            for (size_t pin = 0; pin < n.execOut.size(); ++pin)
                if (n.execOut[pin] && !run(n.execOut[pin])) return false;
            return true;
        } else if (n.type == "ForLoop") {
            if (!eval(n.dataIn.empty() ? 0 : n.dataIn[0], 0, v)) return false;
            const long long count = static_cast<long long>(v);
            const std::string idx = n.arg.empty() ? "loopIndex" : n.arg;
            for (long long i = 0; i < count; ++i) {
                vars_[idx] = static_cast<double>(i);
                if (next(0) && !run(next(0))) return false;
                if (++steps_ > stepLimit) return fail("step limit exceeded (infinite loop?)");
            }
            id = next(1);
        } else if (isPure(n.type)) {
            if (!eval(id, 0, v)) return false;   // CallHost como sentencia
            id = next(0);
        } else return fail("node " + std::to_string(id) + " (" + n.type + ") cannot be executed");
    }
    return true;
}

std::string ScriptRuntime::saveState() const {
    std::ostringstream os;
    os.precision(17);
    for (const auto& kv : vars_) os << kv.first << ' ' << kv.second << '\n';
    return os.str();
}

void ScriptRuntime::restoreState(const std::string& text) {
    std::istringstream in(text);
    std::string name; double v;
    while (in >> name >> v) vars_[name] = v;
}

}  // namespace script
