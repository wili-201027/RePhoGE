# C# visual-scripting bridge

The WPF editor can load a `.vs` graph into the native visual-script interpreter,
fire events, update the graph, and read/write numeric variables through the
`rpge_script_runtime_*` C ABI. The same interpreter implementation is used by
the engine's scripting module. Each C ABI handle owns an independent runtime.

## Requirements

- Build the native `rephoge_scripting` module with `REPHOGE_BUILD_MODULES=ON`.
  On Windows its library is `build/modules/rephoge_scripting.dll`.
- Use a DLL matching the editor process architecture and built with a compatible
  Windows C++ runtime.
- The WPF editor and smoke-test project target .NET 9; the editor additionally
  requires Windows Desktop/WPF.
- The native module needs the C++ runtime DLLs from the toolchain that built it.
  CMake stages the available MinGW/Clang runtime DLLs (including `libc++.dll` and
  `libunwind.dll` when present) beside the module in `build/modules`. The C#
  wrapper uses `LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`, so
  dependent DLLs are resolved from that same directory without changing `PATH`.
- Set `REPHOGE_SCRIPTING_LIBRARY` to the DLL path, put the DLL under
  `build/modules` beneath the working tree, or select it in the bridge window.

There is no embedded CLR, hostfxr, NuGet bridge package, or additional runtime
dependency. `Editor/RePhoGE.ScriptBridgeSmoke` exercises the actual managed
wrapper and native DLL:

```powershell
dotnet run --project Editor\RePhoGE.ScriptBridgeSmoke -- build\modules\rephoge_scripting.dll
```

## Scope boundary

The editor and game runtime are currently separate processes. The C ABI gives
the editor direct, in-process access to an instance of the native scripting
interpreter; it does not attach to the game process, control the module host's
separate runtime instance, or expose engine entities/components. Connecting
script host calls to live engine services requires a separately designed
host-service or IPC contract.
