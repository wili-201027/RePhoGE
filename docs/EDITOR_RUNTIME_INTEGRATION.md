# WPF editor with the native Vulkan viewport

This integration keeps the WPF tools and the C++ renderer as separate processes,
but hosts the renderer's real Win32 window inside the WPF viewport. It does not
replace the renderer with a WPF drawing or a screenshot.

## Requirements

- Windows 10/11, 64-bit.
- Visual Studio 2022 C++ toolchain (or another supported MSVC-compatible C++17 toolchain).
- CMake 3.18+, Vulkan SDK (including `glslc`), and GLFW 3 with its CMake package.
- .NET 9 SDK for the WPF editor.
- A Vulkan-capable GPU and driver.

## Build and launch

From the repository root in an x64 Developer PowerShell:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DBUILD_TESTING=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure

dotnet build Editor\RePhoGE.Editor.sln -c Release
```

The WPF editor searches parent directories for `build\Release\Game3DBase.exe`.
For a non-standard build location, set the exact executable path before launch:

```powershell
$env:REPHOGE_ENGINE_EXE = (Resolve-Path .\build\Release\Game3DBase.exe).Path
dotnet run --project Editor\RePhoGE.Editor\RePhoGE.Editor.csproj -c Release
```

The viewport's **START / RESTART** action retries discovery and launches the
native process again. The native process receives the viewport HWND and a
per-session named-pipe endpoint. The WPF side owns the project browser,
hierarchy, inspector, and save/add/delete commands. The native process owns the
GLFW window, Vulkan device/swapchain, scene update, and rendering.

## Live editing protocol

The WPF side serializes request/response messages over a local named pipe.
Commands are processed on the native engine's main thread, never on a pipe
worker thread, so `World` and Vulkan-facing scene state are not mutated
concurrently. Supported commands are:

- `LOAD <absolute-world-path>`: load the `.world` file into the live `World`.
- `SET <object> <property> <value>`: validate and apply a reflected property.
- `ADD <class> <name>` / `REMOVE <name>`: create or delete supported world objects.
- `SAVE` / `UNLOAD`: persist or detach the currently loaded world.
- `METRICS`: return native FPS and loaded world-object count.
- `STOP`: shut down the hosted runtime cleanly.

Property fields are single-line UTF-8 values. Tabs and line breaks are rejected.
The inspector commits values on focus loss; when the native reflection layer
rejects a value, the last accepted value is restored in the WPF inspector.

## What the viewport shows today

The viewport is the native RePhoGE Vulkan renderer and renders its existing
Open Lighting / DREAMCORE test environment with the `.world` file's lights,
sky, and fog applied live. The current renderer still authors its room geometry
and test props in C++; `DREAMCORE.world` is a lighting/world fixture, not a
general mesh or GameObject scene importer. This patch does not claim that
arbitrary meshes, materials, scripts, animation rigs, or an unrestricted scene
graph can already be imported and rendered.

The WPF hierarchy and inspector represent the supported `World` objects
(lights, one sky light, and fog volumes). Adding a second sky is rejected rather
than silently replacing the current sky. General mesh import, transformable
scene entities, material asset editing, undo/redo, and a full GPU resource
lifecycle for user assets remain follow-up engine work.

## Troubleshooting

- **ENGINE NOT FOUND**: set `REPHOGE_ENGINE_EXE` to the built executable.
- **Vulkan initialization failure**: verify the GPU driver, Vulkan SDK and
  `glslc`, then inspect `%LOCALAPPDATA%\RePhoGE\Logs`.
- **World rejected**: check the `RePhoGE-World 1` header, supported section
  types, unique object names, and property values accepted by reflection.
- **Tracked Visual Studio state**: old `.vs` files already committed in earlier
  revisions remain tracked until explicitly removed once with
  `git rm -r --cached Editor/RePhoGE.Editor/.vs`.

The WPF host is Windows-only. The standalone C++ renderer remains independently
launchable on other platforms supported by the existing GLFW/Vulkan build.