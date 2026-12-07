#include "world/world.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <sstream>

using namespace lighting;

namespace {
bool close(double a, double b, double e = 1e-6) { return std::abs(a - b) < e; }
double luminance(const Vec3& c) { return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z; }

// Same face layout as VulkanRenderer.cpp cubeDirection().
Vec3 rendererCubeDirection(int face, int x, int y, int size) {
    const double u = 2.0 * (x + 0.5) / size - 1.0, v = 2.0 * (y + 0.5) / size - 1.0;
    switch (face) {
    case 0: return qmath::normalize(Vec3(1, -v, -u));
    case 1: return qmath::normalize(Vec3(-1, -v, u));
    case 2: return qmath::normalize(Vec3(u, 1, v));
    case 3: return qmath::normalize(Vec3(u, -1, -v));
    case 4: return qmath::normalize(Vec3(u, -v, 1));
    default: return qmath::normalize(Vec3(-u, -v, -1));
    }
}
}

int main() {
    // ---- point / spot ---------------------------------------------------
    PointLight point;
    point.position = Vec3(0, 3, 0);
    point.intensity = 2.0;
    point.radius = 10.0;
    assert(point.attenuation(Vec3(0, 2, 0)) > point.attenuation(Vec3(0, 0, 0)));
    assert(close(point.attenuation(Vec3(0, 3 - 14, 0)), 0.0));  // beyond cutoff

    SpotLight spot;
    spot.position = Vec3(0, 3, 0);
    spot.rotation = Quat::lookRotation(Vec3(0, -1, 0), Vec3(0, 0, -1));  // points down
    assert(close(spot.direction().y, -1.0));
    assert(spot.attenuation(Vec3(0, 0, 0)) > 0.0);                // inside cone
    assert(close(spot.attenuation(Vec3(30, 0, 0)), 0.0));         // far outside the cone
    assert(spot.attenuation(Vec3(0.5, 0, 0)) <= spot.attenuation(Vec3(0, 0, 0)) + 1e-12);

    // ---- sun --------------------------------------------------------------
    SunLight sun;
    sun.setAzimuthElevation(90.0, 30.0);  // east, 30 degrees up
    const Vec3 toSun = sun.directionToSun();
    assert(close(toSun.y, 0.5, 1e-9) && toSun.x > 0.8);
    assert(close(sun.attenuation(Vec3(1, 2, 3)), sun.intensity));
    sun.setTimeOfDay(12.0, 40.0, 172);  // summer solstice noon
    assert(std::abs(sun.elevationRadians() / kDegToRad - 73.44) < 0.3);
    assert(sun.directionToSun().z > 0.0);  // sun is to the south (+Z)
    sun.setTimeOfDay(0.0, 40.0, 172);
    assert(sun.elevationRadians() < 0.0);   // midnight: below the horizon
    sun.setTimeOfDay(6.0, 40.0, 172);
    assert(sun.directionToSun().x > 0.0);   // morning: east
    sun.setTimeOfDay(18.0, 40.0, 172);
    assert(sun.directionToSun().x < 0.0);   // evening: west
    assert(SunLight::colorForElevation(2.0).z < SunLight::colorForElevation(60.0).z);

    // ---- sky dome -----------------------------------------------------------
    SkyDomeLight dome;
    dome.sunDirection = Vec3(0.0, 1.0, 0.0);
    dome.showSunDisc = false;
    const double zenithDay = luminance(dome.radiance(Vec3(0, 1, 0)));
    const double horizonDay = luminance(dome.radiance(Vec3(1, 0.02, 0)));
    assert(horizonDay > zenithDay * 0.5);                         // brighter haze at horizon
    assert(luminance(dome.radiance(Vec3(0, -1, 0))) < zenithDay);  // ground darker than sky
    dome.sunDirection = qmath::normalize(Vec3(0, -0.5, 1));        // night
    assert(luminance(dome.radiance(Vec3(0, 1, 0))) < zenithDay * 0.1);
    dome.sunDirection = qmath::normalize(Vec3(1, 0.03, 0));        // sunset
    const Vec3 sunsetTowards = dome.radiance(qmath::normalize(Vec3(1, 0.05, 0)));
    assert(sunsetTowards.x > sunsetTowards.z);                      // reddened
    dome.showSunDisc = true;
    assert(luminance(dome.radiance(dome.sunDirection)) > 5.0);      // sun disc
    // averageRadiance / irradiance are finite & non-negative.
    const Vec3 avg = dome.averageRadiance();
    assert(avg.x >= 0 && avg.y >= 0 && avg.z >= 0);
    const Vec3 irr = dome.irradiance(Vec3(0, 1, 0));
    assert(irr.x >= 0 && std::isfinite(irr.y));

    // ---- cubemap ------------------------------------------------------------
    CubemapSkyLight cube;
    const int size = 8;
    for (int face = 0; face < 6; ++face) {
        std::vector<float> px(size * size * 3);
        for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
            float* p = &px[(y * size + x) * 3];
            p[0] = float(face); p[1] = float(x); p[2] = float(y);   // encode texel
        }
        cube.setFace(face, size, px);
    }
    for (int face = 0; face < 6; ++face) {
        for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
            const Vec3 r = cube.radiance(rendererCubeDirection(face, x, y, size));
            assert(close(r.x, face, 1e-4) && close(r.y, x, 1e-4) && close(r.z, y, 1e-4));
        }
    }
    cube.setUniformColor(4, Vec3(0.25, 0.5, 1.0));
    cube.intensity = 2.0;
    assert(close(cube.radiance(Vec3(0.3, -0.2, 0.9)).z, 2.0, 1e-5));
    CubemapSkyLight empty;
    assert(luminance(empty.radiance(Vec3(0, 1, 0))) == 0.0);

    // ---- environment: no sky => no ambient -------------------------------------
    Environment env;
    assert(!env.hasSky() && env.skyRoomMask() == 0);
    assert(luminance(env.ambientRadiance(8)) == 0.0);
    SkyDomeLight* sky = static_cast<SkyDomeLight*>(
        env.setSkyLight(std::make_unique<SkyDomeLight>(), (1u << 8)));
    assert(env.hasSky());
    assert(luminance(env.ambientRadiance(8)) > 0.0);
    assert(luminance(env.ambientRadiance(9)) == 0.0);  // enclosed room gets nothing
    sky->enabled = false;
    assert(luminance(env.ambientRadiance(8)) == 0.0);
    sky->enabled = true;
    env.clearSkyLight();
    assert(luminance(env.ambientRadiance(8)) == 0.0);

    // ---- fog: every density type attenuates light differently -----------------
    const Vec3 eye(0, 1.5, 0), target(12, 1.5, 0);
    double tau[6] = {};
    for (int t = 1; t <= 5; ++t) {
        FogVolume f = FogVolume::preset(static_cast<FogDensityType>(t), 0);
        tau[t] = f.viewOpticalDepth(eye, target);
        assert(tau[t] > 0.0);
        const Vec3 tr = f.transmittance(tau[t]);
        assert(tr.x > 0.0 && tr.x < 1.0);
    }
    for (int a = 1; a <= 5; ++a) for (int b = a + 1; b <= 5; ++b) assert(std::abs(tau[a] - tau[b]) > 1e-3);

    FogVolume linear = FogVolume::preset(FogDensityType::Linear);
    assert(close(linear.viewDensity(Vec3(), 0.5), 0.0));              // clear before `start`
    assert(close(linear.viewDensity(Vec3(), linear.end * 2), linear.density));
    FogVolume sq = FogVolume::preset(FogDensityType::ExponentialSquared);
    assert(sq.viewDensity(Vec3(), 10.0) > sq.viewDensity(Vec3(), 1.0));  // builds with distance
    FogVolume expo = FogVolume::preset(FogDensityType::Exponential);
    assert(close(expo.viewDensity(Vec3(), 1.0), expo.viewDensity(Vec3(), 20.0)));
    // exp-squared closed form: optical depth along s is (d*s)^2.
    assert(std::abs(sq.viewOpticalDepth(Vec3(0, 0, 0), Vec3(10, 0, 0), 4096) -
                    std::pow(sq.density * 10.0, 2.0)) < 1e-3);
    FogVolume height = FogVolume::preset(FogDensityType::Height);
    assert(height.mediumDensity(Vec3(0, 0, 0)) > height.mediumDensity(Vec3(0, 4, 0)));
    FogVolume layer = FogVolume::preset(FogDensityType::Layer);
    assert(layer.mediumDensity(Vec3(0, layer.baseHeight, 0)) > 0.5);
    assert(close(layer.mediumDensity(Vec3(0, layer.baseHeight + layer.thickness + 1, 0)), 0.0));
    FogVolume disabled = expo; disabled.enabled = false;
    assert(close(disabled.viewDensity(Vec3(), 5.0), 0.0));
    assert(disabled.toGpu().params0[0] == 0.0f);
    // Thicker fog => colour shifts: absorption keeps channel ratios, albedo tints.
    FogVolume tinted = expo; tinted.albedo = Vec3(0.2, 0.5, 0.9);
    const Vec3 tt = tinted.transmittance(2.0);
    assert(tt.x < tt.z || tt.x > tt.z);

    // Environment-level light transmittance changes with the fog type.
    Environment foggy;
    PointLight* lamp = foggy.create<PointLight>("lamp");
    lamp->room = 3; lamp->position = Vec3(0, 2.5, 0);
    const LightRenderData rd = lamp->renderData();
    assert(close(foggy.fogLightTransmittance(rd, Vec3(8, 0.5, 0)), 1.0));  // no fog yet
    FogVolume f = FogVolume::preset(FogDensityType::Exponential, 3);
    foggy.addFog(f);
    const double tExp = foggy.fogLightTransmittance(rd, Vec3(8, 0.5, 0));
    assert(tExp < 1.0 && tExp > 0.0);
    foggy.removeFog(f.name);
    foggy.addFog(FogVolume::preset(FogDensityType::Layer, 3));   // lamp above the slab
    const double tLayer = foggy.fogLightTransmittance(rd, Vec3(8, 0.5, 0));
    assert(std::abs(tLayer - tExp) > 1e-3);
    assert(foggy.gatherLights().size() == 1);

    // ---- World: reflection + serialization --------------------------------------
    World world;
    assert(world.addObject("SunLight", "Sun"));
    assert(world.addObject("SpotLight", "Torch"));
    assert(world.addObject("SkyDomeLight", "Sky"));
    assert(world.addObject("FogVolume", "Mist"));
    assert(!world.addObject("Nope", "x"));
    assert(!world.addObject("PointLight", "Torch"));  // duplicate name
    assert(!world.addObject("PointLight", "Sky"));    // names are unique across all kinds
    assert(!world.addObject("PointLight", ""));
    assert(!world.addObject("PointLight", "bad\nname"));
    assert(world.objects().size() == 4);
    const std::uint64_t before = world.revision();
    assert(world.setObjectProperty("Torch", "intensity", "7.5"));
    assert(!world.setObjectProperty("Torch", "name", "Renamed"));
    assert(!world.setObjectProperty("Torch", "name", "Renamed", MutationContext::Runtime));
    assert(!world.setObjectProperty(
        "Torch", "intensity", "2", static_cast<MutationContext>(99)));
    assert(world.setObjectProperty("Torch", "role", "2"));
    assert(!world.setObjectProperty("Torch", "role", "1", MutationContext::Runtime));
    assert(world.revision() > before);
    assert(world.setObjectProperty("Torch", "rotationEulerDeg", "-90 0 0"));
    assert(close(static_cast<SpotLight*>(world.find("Torch"))->direction().y, -1.0, 1e-9));
    assert(world.setObjectProperty("Mist", "type", "Height"));
    assert(!world.setObjectProperty("Mist", "type", "Soup"));
    assert(!world.setObjectProperty("Mist", "density", "abc"));
    assert(!world.setObjectProperty("Mist", "density", "5garbage"));
    assert(!world.setObjectProperty("Mist", "albedo", "1 0 nan"));
    assert(world.setObjectProperty("Mist", "density", "9999"));   // clamped by range
    std::string value;
    assert(world.find("Mist")->getProperty("density", value) && close(std::stod(value), 10.0));
    world.environment.setSkyRoomMask(1u << 8);

    std::stringstream stream;
    world.serialize(stream);
    World copy;
    assert(copy.deserialize(stream));
    assert(copy.objects().size() == 4);
    assert(close(static_cast<SpotLight*>(copy.find("Torch"))->intensity, 7.5));
    assert(Quat::angleBetween(static_cast<SpotLight*>(copy.find("Torch"))->rotation,
                              static_cast<SpotLight*>(world.find("Torch"))->rotation) < 1e-6);
    assert(copy.environment.fogForRoom(0) && copy.environment.fogForRoom(0)->type == FogDensityType::Height);
    assert(copy.environment.roomReceivesSky(8) && !copy.environment.roomReceivesSky(3));
    std::stringstream again;
    copy.serialize(again);
    std::stringstream original;
    world.serialize(original);
    assert(again.str() == original.str());                 // stable round trip

    std::stringstream garbage("not a world file");
    assert(!copy.deserialize(garbage));
    assert(copy.objects().size() == 4);                    // untouched on failure
    std::stringstream malformed(
        "RePhoGE-World 1\n[World]\nname=bad\n[PointLight]\nname=Torch\nintensity=NaN\n");
    assert(!copy.deserialize(malformed));
    assert(copy.objects().size() == 4);
    assert(world.removeObject("Torch") && world.objects().size() == 3);

    World geometryWorld;
    assert(geometryWorld.addObject("Cube", "Crate"));
    assert(geometryWorld.setObjectProperty("Crate", "position", "2 1 -3"));
    assert(geometryWorld.setObjectProperty("Crate", "size", "1.5 2 0.75"));
    assert(geometryWorld.setObjectProperty(
        "Crate", "material", "Materials/Metal.rephoge.mat"));
    assert(geometryWorld.setObjectProperty("Crate", "room", "4"));
    assert(geometryWorld.addObject("Mirror", "MirrorSurface"));
    assert(geometryWorld.setObjectProperty(
        "MirrorSurface", "position", "40 1.5 -5"));
    std::stringstream geometryStream;
    geometryWorld.serialize(geometryStream);
    World geometryCopy;
    assert(geometryCopy.deserialize(geometryStream));
    const auto& crate = geometryCopy.geometryObjects().front();
    assert(crate->type == "Cube");
    assert(crate->room == 4);
    assert(crate->material == "Materials/Metal.rephoge.mat");
    assert(close(crate->size.x, 1.5));
    assert(geometryCopy.find("MirrorSurface") != nullptr);

    World dreamcore;
    assert(dreamcore.load(DREAMCORE_WORLD_PATH));
    assert(dreamcore.name == "DREAMCORE");
    assert(dreamcore.objects().size() == 5);
    assert(dreamcore.find("ImpactLaneLight") != nullptr);
}