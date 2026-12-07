#include "modules/scripting/ScriptingCAPI.h"

#include "modules/scripting/VisualScript.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <new>
#include <exception>
#include <string>

namespace {
struct Runtime {
    script::ScriptRuntime script;
    std::string apiError;
};

Runtime* getRuntime(void* handle) {
    return static_cast<Runtime*>(handle);
}

template <typename Operation>
int invoke(void* handle, const char* operation, Operation&& action) noexcept {
    if (!handle) return 0;
    Runtime& runtime = *getRuntime(handle);
    runtime.apiError.clear();
    try {
        if (action(runtime.script)) return 1;
        runtime.apiError = runtime.script.lastError();
        if (runtime.apiError.empty()) runtime.apiError = operation;
    } catch (const std::exception& exception) {
        runtime.apiError = exception.what();
    } catch (...) {
        runtime.apiError = std::string(operation) + " failed with an unknown native exception";
    }
    return 0;
}
}

extern "C" {

uint32_t rpge_script_runtime_abi_version(void) {
    return RPGE_SCRIPT_C_ABI_VERSION;
}

void* rpge_script_runtime_create(void) {
    try {
        auto runtime = std::make_unique<Runtime>();
        runtime->script.registerFunction("sin", [](const double* args, int count) {
            return count > 0 ? std::sin(args[0]) : 0.0;
        });
        runtime->script.registerFunction("sqrt", [](const double* args, int count) {
            return count > 0 ? std::sqrt(args[0]) : 0.0;
        });
        runtime->script.registerFunction("min", [](const double* args, int count) {
            return count > 1 ? std::fmin(args[0], args[1]) : 0.0;
        });
        runtime->script.registerFunction("max", [](const double* args, int count) {
            return count > 1 ? std::fmax(args[0], args[1]) : 0.0;
        });
        return runtime.release();
    } catch (...) {
        return nullptr;
    }
}

void rpge_script_runtime_destroy(void* runtime) {
    delete getRuntime(runtime);
}

int rpge_script_runtime_load_file(void* runtime, const char* utf8Path) {
    if (!runtime || !utf8Path) return 0;
    return invoke(runtime, "Could not load script file.", [&](script::ScriptRuntime& script) {
        return script.load(std::filesystem::u8path(utf8Path));
    });
}

int rpge_script_runtime_load_text(void* runtime, const char* utf8Text) {
    if (!runtime || !utf8Text) return 0;
    return invoke(runtime, "Could not load script text.", [&](script::ScriptRuntime& script) {
        return script.loadText(utf8Text);
    });
}

int rpge_script_runtime_fire_event(void* runtime, const char* utf8Name) {
    if (!runtime || !utf8Name) return 0;
    return invoke(runtime, "Could not fire script event.", [&](script::ScriptRuntime& script) {
        script.fireEvent(utf8Name);
        return script.lastError().empty();
    });
}

int rpge_script_runtime_update(void* runtime, double deltaTime) {
    return invoke(runtime, "Could not update script.", [&](script::ScriptRuntime& script) {
        script.update(deltaTime);
        return script.lastError().empty();
    });
}

int rpge_script_runtime_get_variable(
    void* runtime, const char* utf8Name, double* value) {
    if (!runtime || !utf8Name || !value) return 0;
    return invoke(runtime, "Could not read script variable.", [&](script::ScriptRuntime& script) {
        *value = script.var(utf8Name);
        return true;
    });
}

int rpge_script_runtime_set_variable(
    void* runtime, const char* utf8Name, double value) {
    if (!runtime || !utf8Name) return 0;
    return invoke(runtime, "Could not set script variable.", [&](script::ScriptRuntime& script) {
        script.setVar(utf8Name, value);
        return true;
    });
}

size_t rpge_script_runtime_last_error(
    void* runtime, char* buffer, size_t capacity) {
    if (!runtime) return 0;
    Runtime& context = *getRuntime(runtime);
    const std::string& error = context.apiError.empty()
        ? context.script.lastError()
        : context.apiError;
    if (buffer && capacity > 0) {
        const size_t copied = std::min(error.size(), capacity - 1);
        std::memcpy(buffer, error.data(), copied);
        buffer[copied] = '\0';
    }
    return error.size();
}

}  // extern "C"
