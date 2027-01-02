#pragma once

// Editor-facing facade. A future editor only needs this header:
//   World world;  world.addObject("PointLight", "Lamp");
//   for (Property& p : world.objectProperties("Lamp")) ... build widgets ...
//   world.setObjectProperty("Lamp", "intensity", "4.5");
//   world.save("level.world");  world.load("level.world");
// Every mutation bumps `revision()` so the viewport knows when to rebake.

#include "lighting/Environment.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

class WorldGeometryObject : public Reflectable {
public:
    std::string type;
    std::string name = "Object";
    Vec3 position;
    Vec3 size{1.0, 1.0, 1.0};
    Vec3 color{0.7, 0.7, 0.7};
    std::string material = "Materials/Stone.rephoge.mat";
    int room = 0;
    double yaw = 0.0;
    double roughness = 0.8;
    double metallic = 0.0;
    double ambientOcclusion = 1.0;
    double opacity = 1.0;
    double transmission = 0.0;
    double emissive = 0.0;
    double energy = 1.0;
    double massKg = 0.0; // optional explicit gravitational source mass
    std::string motionAxis = "None";
    double motionAmplitude = 0.0;
    double motionFrequency = 0.0;
    double motionPhase = 0.0;

    explicit WorldGeometryObject(std::string className) : type(std::move(className)) {}

    const char* className() const override { return type.c_str(); }

    bool valid() const {
        const auto finite = [](const Vec3& value) {
            return std::isfinite(value.x) && std::isfinite(value.y) &&
                std::isfinite(value.z);
        };
        if (name.empty() || !finite(position) || !finite(size) ||
            !finite(color) || !std::isfinite(yaw) ||
            !std::isfinite(roughness) || !std::isfinite(metallic) ||
            !std::isfinite(ambientOcclusion) || !std::isfinite(opacity) ||
            !std::isfinite(transmission) || !std::isfinite(emissive) ||
            !std::isfinite(energy) ||
            !std::isfinite(motionAmplitude) || !std::isfinite(motionFrequency) ||
            !std::isfinite(motionPhase) || yaw < -360.0 || yaw > 360.0 ||
            motionPhase < -1000.0 || motionPhase > 1000.0 ||
            (motionAxis != "None" && motionAxis != "X" &&
             motionAxis != "Y" && motionAxis != "Z")) {
            return false;
        }

        if (room < 0 || room > 31 || material.empty() ||
            material.find_first_of("\r\n") != std::string::npos ||
            roughness < 0.045 || roughness > 1.0 ||
            metallic < 0.0 || metallic > 1.0 ||
            ambientOcclusion < 0.0 || ambientOcclusion > 1.0 ||
            opacity < 0.0 || opacity > 1.0 ||
            transmission < 0.0 || transmission > 1.0 ||
            emissive < 0.0 || emissive > 100.0 ||
            energy < 0.0 || energy > 100000.0 ||
            motionAmplitude < 0.0 || motionAmplitude > 1000.0 ||
            motionFrequency < 0.0 || motionFrequency > 1000.0) {
            return false;
        }
        if (type == "Plane") {
            return size.x > 0.0 && size.z > 0.0;
        }
        return size.x > 0.0 && size.y > 0.0 && size.z > 0.0;
    }

    void collectProperties(std::vector<Property>& out) override {
        using namespace reflect;
        out.push_back(identityProp("name", &name, "Identity"));
        out.push_back(vec3Prop("position", &position, "Transform"));
        out.push_back(vec3Prop("size", &size, "Geometry"));
        out.push_back(colorProp("color", &color, "Surface"));
        out.push_back(stringProp("material", &material, "Surface"));
        out.push_back(intProp("room", &room, 0, 31, "Lighting"));
        out.push_back(floatProp("yaw", &yaw, -360.0, 360.0, "Transform"));
        out.push_back(floatProp("roughness", &roughness, 0.045, 1.0, "Surface"));
        out.push_back(floatProp("metallic", &metallic, 0.0, 1.0, "Surface"));
        out.push_back(floatProp("ambientOcclusion", &ambientOcclusion, 0.0, 1.0, "Surface"));
        out.push_back(floatProp("opacity", &opacity, 0.0, 1.0, "Surface"));
        out.push_back(floatProp("transmission", &transmission, 0.0, 1.0, "Surface"));
        out.push_back(floatProp("emissive", &emissive, 0.0, 100.0, "Surface"));
        out.push_back(floatProp("massKg", &massKg, 0.0, 1.0e12, "Physics"));
        if (type == "MovingLight") {
            out.push_back(floatProp("energy", &energy, 0.0, 100000.0, "Light"));
        }
        if (type == "MovingCube" || type == "MovingLight") {
            out.push_back(enumProp("motionAxis", {"None", "X", "Y", "Z"},
                [this] {
                    if (motionAxis == "X") return 1;
                    if (motionAxis == "Y") return 2;
                    if (motionAxis == "Z") return 3;
                    return 0;
                },
                [this](int value) {
                    motionAxis = value == 1 ? "X" : value == 2 ? "Y" : value == 3 ? "Z" : "None";
                }, "Motion"));
            out.push_back(floatProp("motionAmplitude", &motionAmplitude, 0.0, 1000.0, "Motion"));
            out.push_back(floatProp("motionFrequency", &motionFrequency, 0.0, 1000.0, "Motion"));
            out.push_back(floatProp("motionPhase", &motionPhase, -1000.0, 1000.0, "Motion"));
        }
    }
};

class World {
public:
    enum class ObjectKind { Light, Sky, Fog, Geometry };
    struct ObjectInfo { std::string name; std::string className; ObjectKind kind; };

    lighting::Environment environment;
    std::string name = "Untitled";
    // Relative path to the world-owned visual script (normally Scripts/<world>.vs).
    std::string visualScript;

    // ---- discovery (for "Add object" menus) -------------------------------
    static std::vector<std::string> creatableClasses() {
        return {"SunLight", "PointLight", "SpotLight", "SkyDomeLight", "CubemapSkyLight",
                "FogVolume", "Cube", "Plane", "MovingCube", "MovingLight", "Mirror", "Glass",
                "Sphere", "Cylinder", "Cone", "Prism", "TriangularPrism", "Pyramid",
                "Wedge", "Torus", "Capsule", "Octahedron"};
    }

    // ---- creation / removal -----------------------------------------------
    bool addObject(const std::string& className, const std::string& objectName) {
        if (!validObjectName(objectName) || hasObjectName(objectName)) return false;
        if (auto light = lighting::createLight(className)) {
            light->name = objectName;
            environment.addLight(std::move(light));
            return touch();
        }
        if (auto sky = lighting::createSkyLight(className)) {
            sky->name = objectName;
            environment.setSkyLight(std::move(sky), skyMaskOrAll());
            return touch();
        }
        if (className == "FogVolume") {
            lighting::FogVolume fog;
            fog.name = objectName;
            environment.addFog(fog);
            return touch();
        }
        if (isGeometryClass(className)) {
            auto object = std::make_unique<WorldGeometryObject>(className);
            object->name = objectName;
            geometry_.push_back(std::move(object));
            return touch();
        }
        return false;
    }
    bool removeObject(const std::string& objectName) {
        if (environment.removeLight(objectName)) return touch();
        if (environment.removeFog(objectName)) return touch();
        if (environment.skyLight() && environment.skyLight()->name == objectName) {
            environment.clearSkyLight();
            return touch();
        }
        for (auto it = geometry_.begin(); it != geometry_.end(); ++it) {
            if ((*it)->name == objectName) {
                geometry_.erase(it);
                return touch();
            }
        }
        return false;
    }
    std::vector<ObjectInfo> objects() const {
        std::vector<ObjectInfo> out;
        for (const auto& l : environment.lights()) out.push_back({l->name, l->className(), ObjectKind::Light});
        if (environment.skyLight()) out.push_back({environment.skyLight()->name, environment.skyLight()->className(), ObjectKind::Sky});
        for (const auto& f : environment.fogVolumes()) out.push_back({f->name, f->className(), ObjectKind::Fog});
        for (const auto& object : geometry_) {
            out.push_back({object->name, object->className(), ObjectKind::Geometry});
        }
        return out;
    }
    const std::vector<std::unique_ptr<WorldGeometryObject>>& geometryObjects() const {
        return geometry_;
    }

    // ---- property access ---------------------------------------------------
    Reflectable* find(const std::string& objectName) {
        if (auto* l = environment.findLight(objectName)) return l;
        if (environment.skyLight() && environment.skyLight()->name == objectName) return environment.skyLight();
        for (const auto& f : environment.fogVolumes()) if (f->name == objectName) return f.get();
        for (const auto& object : geometry_) if (object->name == objectName) return object.get();
        return nullptr;
    }
    std::vector<Property> objectProperties(const std::string& objectName) {
        Reflectable* o = find(objectName);
        return o ? o->properties() : std::vector<Property>();
    }
    bool setObjectProperty(const std::string& objectName, const std::string& property,
                           const std::string& value,
                           MutationContext context = MutationContext::Editor) {
        if (context != MutationContext::Editor && context != MutationContext::Runtime)
            return false;
        Reflectable* o = find(objectName);
        if (!o || !o->setProperty(property, value, context)) return false;
        const lighting::SkyLight* sky = environment.skyLight();
        if (static_cast<const Reflectable*>(sky) == o) {
            environment.markSkyDirty();            // re-bake environment maps
        } else {
            environment.markDirty();
            if (dynamic_cast<lighting::SunLight*>(o)) environment.syncSkyWithSun();
        }
        return touch();
    }

    std::uint64_t revision() const { return revision_; }

    // ---- serialization (plain text, diff friendly) ---------------------------
    void serialize(std::ostream& out) {
        out << "RePhoGE-World 1\n[World]\nname=" << name << "\nskyRoomMask=" << environment.skyRoomMask() << "\n";
        if (!visualScript.empty()) out << "visualScript=" << visualScript << "\n";
        const auto dump = [&](Reflectable& object) {
            out << "\n[" << object.className() << "]\n";
            for (const Property& p : object.properties()) {
                if (!p.derived) out << p.name << "=" << p.get() << "\n";
            }
        };
        for (const auto& l : environment.lights()) dump(*l);
        if (environment.skyLight()) dump(*environment.skyLight());
        for (const auto& f : environment.fogVolumes()) dump(*f);
        for (const auto& object : geometry_) dump(*object);
    }
    bool save(const std::string& path) {
        std::ofstream file(path);
        if (!file) return false;
        serialize(file);
        return static_cast<bool>(file);
    }
    // Returns false (leaving the world untouched) if the file is malformed.
    bool deserialize(std::istream& in) {
        std::string line;
        if (!std::getline(in, line) || line != "RePhoGE-World 1") return false;
        lighting::Environment loaded;
        std::string worldName = name;
        std::string worldVisualScript;
        std::uint32_t mask = 0xFFFFFFFFu;
        Reflectable* current = nullptr;
        std::string section;
        std::unique_ptr<lighting::SkyLight> pendingSky;
        std::vector<std::unique_ptr<WorldGeometryObject>> loadedGeometry;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            if (line[0] == '[' && line.back() == ']') {
                section = line.substr(1, line.size() - 2);
                current = nullptr;
                if (section == "World") continue;
                if (auto light = lighting::createLight(section)) {
                    current = loaded.addLight(std::move(light));
                } else if (auto sky = lighting::createSkyLight(section)) {
                    if (pendingSky) return false;
                    pendingSky = std::move(sky);
                    current = pendingSky.get();
                } else if (section == "FogVolume") {
                    current = loaded.addFog(lighting::FogVolume());
                } else if (isGeometryClass(section)) {
                    auto object = std::make_unique<WorldGeometryObject>(section);
                    current = object.get();
                    loadedGeometry.push_back(std::move(object));
                } else {
                    return false;
                }
                continue;
            }
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos) return false;
            const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
            if (section == "World") {
                if (key == "name") worldName = value;
                else if (key == "visualScript") {
                    if (value.find_first_of("\\r\\n\\t") != std::string::npos) return false;
                    worldVisualScript = value;
                } else if (key == "skyRoomMask") {
                    std::istringstream parser(value);
                    std::uint64_t parsed = 0;
                    if (!(parser >> parsed) || parsed > 0xFFFFFFFFu) return false;
                    parser >> std::ws;
                    if (!parser.eof()) return false;
                    mask = static_cast<std::uint32_t>(parsed);
                } else {
                    return false;
                }
            } else if (current) {
                if (!current->setLoadedProperty(key, value)) return false;
            } else {
                return false;
            }
        }
        if (pendingSky) loaded.setSkyLight(std::move(pendingSky), mask);
        if (!validObjectName(worldName) ||
            hasDuplicateNames(loaded, loadedGeometry)) return false;
        for (const auto& object : loadedGeometry) {
            if (!object->valid()) return false;
        }
        environment = std::move(loaded);
        geometry_ = std::move(loadedGeometry);
        name = worldName;
        visualScript = worldVisualScript;
        touch();
        return true;
    }
    bool load(const std::string& path) {
        std::ifstream file(path);
        return file && deserialize(file);
    }

private:
    std::uint64_t revision_ = 1;
    std::vector<std::unique_ptr<WorldGeometryObject>> geometry_;
    bool touch() { ++revision_; return true; }
    static bool validObjectName(const std::string& objectName) {
        return !objectName.empty() &&
            std::none_of(objectName.begin(), objectName.end(), [](unsigned char c) {
                return c < 0x20 || c == 0x7f;
            });
    }
    bool hasObjectName(const std::string& objectName) const {
        for (const ObjectInfo& object : objects()) if (object.name == objectName) return true;
        return false;
    }
    static bool hasDuplicateNames(
        const lighting::Environment& candidate,
        const std::vector<std::unique_ptr<WorldGeometryObject>>& geometry) {
        std::vector<std::string> names;
        const auto addName = [&names](const std::string& candidateName) {
            if (!validObjectName(candidateName)) return false;
            for (const std::string& name : names) if (name == candidateName) return false;
            names.push_back(candidateName);
            return true;
        };
        for (const auto& light : candidate.lights()) if (!addName(light->name)) return true;
        if (candidate.skyLight() && !addName(candidate.skyLight()->name)) return true;
        for (const auto& fog : candidate.fogVolumes()) if (!addName(fog->name)) return true;
        for (const auto& object : geometry) if (!addName(object->name)) return true;
        return false;
    }
    static bool isGeometryClass(const std::string& className) {
        return className == "Cube" || className == "Plane" ||
            className == "MovingCube" || className == "MovingLight" || className == "Mirror" ||
            className == "Glass" || className == "Sphere" || className == "Cylinder" ||
            className == "Cone" || className == "Prism" || className == "TriangularPrism" ||
            className == "Pyramid" || className == "Wedge" || className == "Torus" ||
            className == "Capsule" || className == "Octahedron";
    }
    std::uint32_t skyMaskOrAll() const {
        return environment.skyRoomMask() ? environment.skyRoomMask() : 0xFFFFFFFFu;
    }
};