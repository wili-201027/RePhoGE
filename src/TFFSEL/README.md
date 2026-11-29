# TFFSEL — Prototipo inicial en Unreal Engine (Archivado)

> **Estado:** Archivado / Solo referencia histórica.  
> Este directorio contiene el prototipo original de **TFF + SEL** (*Temporal Field Flow + Singular Event Layer*) implementado como plugin de Unreal Engine 5 (`FSceneViewExtension` + Render Dependency Graph). **No forma parte del motor principal en Vulkan ni es compilado por `CMakeLists.txt`.**

## Por qué se archivó

El diseño se probó primero dentro de Unreal Engine para iterar rápido sobre shaders e iluminación, pero las limitaciones y fricciones al integrarlo en el pipeline diferido de UE llevaron a crear un motor propio en C++17 y Vulkan en la raíz de este repositorio (`src/render/` y `src/Systems/TFFSELSystem.*`).

## Qué incluye esta carpeta

- `Source/TFFSELRuntime/`: Código C++ del módulo RDG (`TFFSELRender`, `TFFSELViewExtension`, `TFFSELShaders` y construcción de grafo de vecinos `BuildTFFAnchorNeighborGraph`).
- `Shaders/Private/`: Shaders HLSL/USF de cómputo y composición (`TFFAnchorTransport.usf`, `TFFOracle.usf`, `SELShadow.usf`, `SELSpecular.usf`, `SELCaustic.usf`, `TFFComposition.usf`, etc.).
- `Config/DefaultTFFSEL.ini`: Configuración base de CVars (`TFFSEL.Hook`, `TFFSEL.DebugMode`).

## Notas si alguien quisiera revisarlo o compilarlo

- Requiere **Unreal Engine 5.x** (no compila de forma independiente con CMake).
- Ten en cuenta que `.gitignore` excluye `TFFSEL.uplugin`, `TFFSELRuntime.Build.cs`, `Binaries/` e `Intermediate/`, por lo que si quieres integrarlo en un proyecto UE deberás restaurar o generar los descriptores del plugin y respetar la EULA de Epic Games para las dependencias de Unreal Engine.