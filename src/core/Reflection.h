#pragma once

// Lightweight property reflection used by editor-facing classes (lights, sky,
// fog, world objects). An editor can enumerate properties, show widgets by
// PropertyType and read/write them as text, which also gives serialization and
// undo/redo (store old/new strings) for free.

#include "math/Quat.h"

#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

enum class PropertyType { Bool, Int, Float, String, Vec3, Color, Quat, Enum };
enum class MutationContext { Editor, Runtime, Load };

struct Property {
    std::string name;
    PropertyType type = PropertyType::Float;
    std::string category;
    double minimum = 0.0;
    double maximum = 0.0;
    std::vector<std::string> options;  // Enum
    bool derived = false;              // computed from another property (skip when saving)
    bool editorWritable = true;
    bool runtimeWritable = true;
    std::string readOnlyReason;
    std::function<std::string()> get;
    std::function<bool(const std::string&)> set;
};

namespace reflect {

inline std::string fmt(double v) {
    std::ostringstream o;
    o.precision(10);
    o << v;
    return o.str();
}
inline bool parseDouble(const std::string& s, double& out) {
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(v)) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;
    out = v;
    return true;
}
inline bool parseList(const std::string& s, double* out, int count) {
    std::istringstream in(s);
    for (int i = 0; i < count; ++i) {
        std::string token;
        if (!(in >> token)) return false;
        if (!parseDouble(token, out[i])) return false;
    }
    std::string extra;
    return !(in >> extra);
}
inline std::string fmtVec3(const Vec3& v) {
    return fmt(v.x) + " " + fmt(v.y) + " " + fmt(v.z);
}
inline std::string fmtQuat(const Quat& q) {
    return fmt(q.w) + " " + fmt(q.x) + " " + fmt(q.y) + " " + fmt(q.z);
}

inline Property boolProp(const std::string& name, bool* ref, const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::Bool; p.category = cat;
    p.get = [ref] { return std::string(*ref ? "true" : "false"); };
    p.set = [ref](const std::string& s) {
        if (s == "true" || s == "1") { *ref = true; return true; }
        if (s == "false" || s == "0") { *ref = false; return true; }
        return false;
    };
    return p;
}
inline Property floatProp(const std::string& name, double* ref, double lo, double hi,
                          const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::Float; p.category = cat;
    p.minimum = lo; p.maximum = hi;
    p.get = [ref] { return fmt(*ref); };
    p.set = [ref, lo, hi](const std::string& s) {
        double v; if (!parseDouble(s, v)) return false;
        *ref = v < lo ? lo : (v > hi ? hi : v);
        return true;
    };
    return p;
}
inline Property intProp(const std::string& name, int* ref, int lo, int hi,
                        const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::Int; p.category = cat;
    p.minimum = lo; p.maximum = hi;
    p.get = [ref] { return std::to_string(*ref); };
    p.set = [ref, lo, hi](const std::string& s) {
        double v; if (!parseDouble(s, v)) return false;
        if (std::floor(v) != v) return false;
        v = v < lo ? lo : (v > hi ? hi : v);
        const int i = static_cast<int>(v);
        *ref = i < lo ? lo : (i > hi ? hi : i);
        return true;
    };
    return p;
}
inline Property stringProp(const std::string& name, std::string* ref, const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::String; p.category = cat;
    p.get = [ref] { return *ref; };
    p.set = [ref](const std::string& s) { *ref = s; return true; };
    return p;
}
inline Property identityProp(const std::string& name, std::string* ref,
                             const std::string& cat = "") {
    Property p = stringProp(name, ref, cat);
    p.editorWritable = false;
    p.runtimeWritable = false;
    p.readOnlyReason = "Object identity is managed by the content system";
    return p;
}
inline Property vec3Prop(const std::string& name, Vec3* ref, const std::string& cat = "",
                         PropertyType type = PropertyType::Vec3) {
    Property p; p.name = name; p.type = type; p.category = cat;
    p.get = [ref] { return fmtVec3(*ref); };
    p.set = [ref](const std::string& s) {
        double v[3]; if (!parseList(s, v, 3)) return false;
        *ref = Vec3(v[0], v[1], v[2]);
        return true;
    };
    return p;
}
inline Property colorProp(const std::string& name, Vec3* ref, const std::string& cat = "") {
    return vec3Prop(name, ref, cat, PropertyType::Color);
}
inline Property quatProp(const std::string& name, Quat* ref, const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::Quat; p.category = cat;
    p.get = [ref] { return fmtQuat(*ref); };
    p.set = [ref](const std::string& s) {
        double v[4]; if (!parseList(s, v, 4)) return false;
        *ref = Quat(v[0], v[1], v[2], v[3]).normalized();
        return true;
    };
    return p;
}
// Rotation edited as Euler degrees (pitch yaw roll) but stored as a quaternion.
inline Property eulerDegProp(const std::string& name, Quat* ref, const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::Vec3; p.category = cat;
    p.derived = true;
    p.get = [ref] {
        const Vec3 e = ref->toEulerYXZ();
        const double k = 180.0 / 3.14159265358979323846;
        return fmtVec3(Vec3(e.x * k, e.y * k, e.z * k));
    };
    p.set = [ref](const std::string& s) {
        double v[3]; if (!parseList(s, v, 3)) return false;
        const double k = 3.14159265358979323846 / 180.0;
        *ref = Quat::fromEulerYXZ(v[0] * k, v[1] * k, v[2] * k);
        return true;
    };
    return p;
}
inline Property enumProp(const std::string& name, std::vector<std::string> options,
                         std::function<int()> getIndex, std::function<void(int)> setIndex,
                         const std::string& cat = "") {
    Property p; p.name = name; p.type = PropertyType::Enum; p.category = cat;
    p.options = options;
    p.get = [options, getIndex] {
        const int i = getIndex();
        return i >= 0 && i < static_cast<int>(options.size()) ? options[i] : std::string();
    };
    p.set = [options, setIndex](const std::string& s) {
        for (std::size_t i = 0; i < options.size(); ++i) {
            if (options[i] == s) { setIndex(static_cast<int>(i)); return true; }
        }
        return false;
    };
    return p;
}

}  // namespace reflect

class Reflectable {
public:
    virtual ~Reflectable() = default;
    virtual const char* className() const = 0;
    virtual void collectProperties(std::vector<Property>& out) = 0;

    std::vector<Property> properties() {
        std::vector<Property> out;
        collectProperties(out);
        return out;
    }
    bool setProperty(const std::string& name, const std::string& value,
                     MutationContext context = MutationContext::Editor) {
        if (context != MutationContext::Editor && context != MutationContext::Runtime)
            return false;
        for (Property& p : properties()) {
            if (p.name != name) continue;
            if (context == MutationContext::Editor && !p.editorWritable) return false;
            if (context == MutationContext::Runtime && !p.runtimeWritable) return false;
            return p.set(value);
        }
        return false;
    }
    bool getProperty(const std::string& name, std::string& value) {
        for (Property& p : properties()) {
            if (p.name == name) { value = p.get(); return true; }
        }
        return false;
    }

private:
    friend class World;
    bool setLoadedProperty(const std::string& name, const std::string& value) {
        for (Property& p : properties()) {
            if (p.name == name) return p.set(value);
        }
        return false;
    }
};