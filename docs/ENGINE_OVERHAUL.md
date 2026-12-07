# Engine overhaul notes

This document describes the systems added in the `feature/engine-overhaul`
change and how a future editor is expected to drive them.

## 1. Quaternion rotations (`src/math/Quat.h`)

* `Quat`: Hamilton unit quaternion (`fromAxisAngle`, `expMap`, `fromBasis`,
  `lookRotation`, `fromTo`, `slerp`/`nlerp`, `fromEulerYXZ`/`toEulerYXZ`,
  `toMatrix4`). Engine convention: +X right, +Y up, -Z forward.
* **Camera**: `Scene` stores the orientation as a `Quat`
  (`Scene::cameraRotation()`); mouse look is applied incrementally with
  `cameraApplyLook()` (yaw about world-up, pitch about the camera's right axis,
  clamped, never rolls). `cameraYaw()/cameraPitch()` are derived read-only.
* **Portals**: `PortalSystem::portalRotation()` / `mapRotation()` express the
  entry->exit transform as a quaternion; `mapPosition`/`mapDirection` use it and
  a new `tryTeleport(..., Quat& orientation, ...)` overload maps the full
  orientation without a yaw/pitch round trip.
* **Rigid bodies**: `RigidBody::orientation` / `angularVelocity`, integrated with
  the exponential map (always unit length).

## 2. Lighting (`src/lighting/`)

| Class | Notes |
|-------|-------|
| `Light` (base) | name, color, intensity, room, position, `Quat rotation`, shadows flag |
| `SunLight` | directional, angular diameter (soft shadows), `setAzimuthElevation`, `setTimeOfDay(hour, lat, day)` |
| `PointLight` | cutoff radius + source radius |
| `SpotLight` | inner/outer cone, quaternion aim |
| `SkyLight` (base) | only source of ambient light |
| `SkyDomeLight` | procedural gradient dome: zenith/horizon/ground, sunset reddening, Mie glow, sun disc, auto-driven by the sun |
| `CubemapSkyLight` | six float faces (PFM / PPM loader), rotatable |
| `FogVolume` | see below |
| `Environment` | owns lights, the optional sky and the fog volumes of a level |

**Golden rule:** a room receives ambient/environment light only if the
`Environment` has an enabled `SkyLight` *and* the room is in `skyRoomMask`.
No sky => no ambient at all: the hard-coded `0.06` ambient terms and the
built-in environment gradient were removed. The sky walls of the open lab now
display the sky light (black without one). The portal-rooms map has no sky.

## 3. Fog (`lighting/Fog.h`, `render.frag`)

`FogDensityType`: `None`, `Exponential`, `ExponentialSquared`, `Linear`,
`Height`, `Layer`. Each type changes (a) how much light survives the path from a
light to a surface (per-channel Beer–Lambert, tinted by albedo/absorption),
(b) the in-scattered light along the view ray (20-step ray march, Henyey–
Greenstein phase, point/spot/sun lights, sky ambient) and (c) the CPU GI
(`TFFSELSystem::mediumTransmittance`). Fog has no colour of its own: with no
lights and no sky it is black. In-game, **F** cycles the fog chamber's type.
Limitation: in-scattering is not shadowed (no volumetric shadows).

## 4. Virtualized geometry (`src/render/VirtualGeometry.*`)

"Nanite-lite": clusters (128 tris) -> groups (8) -> QEM edge-collapse
simplification with locked group boundaries -> a LOD DAG. Each frame the
renderer picks, per cluster, the coarsest level whose projected screen-space
error is below 1 px (sibling-consistent, therefore crack free), frustum culls,
and enforces a triangle budget by raising the threshold. The open lab terrain
(72k triangles at full resolution) is rendered this way and the HUD shows the
selected/total triangle count.

## 5. Editor-facing API (`src/core/Reflection.h`, `src/world/World.h`)

`World` is the facade an editor calls:

```cpp
World world;
world.addObject("PointLight", "Lamp");               // SunLight, SpotLight, SkyDomeLight, CubemapSkyLight, FogVolume
for (Property& p : world.objectProperties("Lamp")) { /* build widgets from p.type, p.minimum, p.maximum, p.options */ }
world.setObjectProperty("Lamp", "intensity", "4.5");
world.save("level.world");  world.load("level.world");
```

Every object is `Reflectable`: properties are typed (`Bool, Int, Float, String,
Vec3, Color, Quat, Enum`), read/written as text (=> undo/redo and
serialization for free). `Environment::revision()` / `skyRevision()` tell the
viewport when to refresh / re-bake. `Scene::editableEnvironment(map)` gives
the same access to the live scene.

## 6. Bug fixes

* **Fog chamber unreachable**: the lab clamped `x` to 99.75 *before* the doorway
  test, so `x >= 100` was never reached (`scenes/MapMovement.h`).
* **WorkerPool deadlock** on single-core machines and for nested calls below the
  parallel threshold (serial paths re-locked `invocationMutex_`).
* **Collisions** were only resolved along X; now full 3D normal impulse, and
  separating bodies are left alone.

## 7. Mutation policy and runtime helpers

`Property` carries editor/runtime write permissions and a read-only reason.
Object names are stable content identities and can only be assigned on create
or during trusted world loading; renderer classification (`Light::role`) is
editor-writable but not runtime-writable. `World::setObjectProperty` defaults
to editor context and accepts an explicit runtime context. World loading is
transactional, rejects unknown/invalid property data and duplicate names, and
uses the private loader path to restore read-only identities.

`src/animation/ProceduralFootPlacement.h` provides a per-foot, waist-height
downward ray query and exponentially smoothed ground/normal target. It is
renderer- and skeleton-independent so character rigs can consume the result.
`src/physics/InteractionSystem.h` provides typed door/window/weapon state
transitions and reports collision impulse and stability for the character
controller to apply.

`Project/Content/Demo/DREAMCORE.world` is the loadable lighting fixture used
by `LightingTests`. General scene, material, script, automation, and rig import
pipelines remain future work; the current Vulkan renderer still has its test
geometry authored in C++.

## 8. Separate C# editor and C++ runtime

The C++ executable starts directly in the runtime and does not embed an editor
UI. The independent WPF application in `Editor/RePhoGE.Editor/` opens project
manifests and starts its content browser at `Content/`. It lists only the
current folder's immediate files and directories; double-clicking a directory
navigates into it without recursively loading its contents. The project
manifest is identified separately from `.world` scene files, and editing is
restricted to assets under `Content/`. New-project creation rejects existing project
roots, Git working trees, and protected system locations. The `.mat` editor
stores a versioned JSON material graph (migrating version 1 files on load),
with parameters, constants, UV, Time, Pixel Normal, Panner, Noise, math,
reroute, and a required Material Output node. Its searchable palette supports
adding nodes; typed pins can be connected or disconnected, and selected-node
inputs are editable. A CPU graph evaluator drives a WPF 3D preview of primitive
shapes or ASCII/binary STL meshes. The preview remains an approximation and is
not connected to the C++ renderer. Animation editing, script
diagnostics/debugging, and runtime viewport integration remain future work.

The `src/editor/` C++ sources are retained for `WorldEditorTests`, but are not
compiled into `Game3DBase`. `VulkanRenderer.cpp` owns device/frame orchestration,
`VulkanRendererGeometry.*` builds test meshes, `VulkanRendererMath.*` contains
camera/matrix helpers, and `VulkanRendererOverlay.*` renders the runtime HUD.

## 9. Runtime error reports

The application logs startup/GLFW diagnostics and uncaught C++ failures. On
Windows a fatal error opens a native dialog offering restart, opening the
diagnostic report, or exiting. Reports and the persistent log are written under
`%LOCALAPPDATA%/RePhoGE/Logs`.