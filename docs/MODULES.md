# Arquitectura modular de RePhoGE

**Idea:** el motor se queda con el *núcleo* (ventana, Vulkan, bucle, ECS/`World`, portales, física base)
y un *runtime de módulos*. Todo lo demás (navegación, shader graph, postproceso, física avanzada,
partículas, fluidos, animación, acústica, streaming, scripting) vive en **bibliotecas dinámicas**
que se compilan por separado y se **recargan en caliente**: cambiar un módulo no recompila el motor.

```
Game3DBase (núcleo)  ──  ModuleHost  ──  rephoge_<modulo>.so/.dll   (build/modules/)
                              │ servicios (registro nombre→versión→puntero)
                              └─ onLoad / onUpdate / onSave / onUnload
```

## ABI estable (`src/modules/ModuleAPI.h`)
C puro, sin STL en la frontera: `RpgeHostApi` (log, registerService, queryService, unregisterService)
y `RpgeModuleDesc` (abi, nombre, versión, `onLoad/onUpdate/onSave/onUnload`). Cada módulo exporta
`rpge_module_describe`. Mientras `RPGE_ABI_VERSION` no cambie, módulo y motor se compilan por separado.

## Hot-reload (`host/ModuleHost`)
1. Copia la biblioteca a un archivo temporal (así el compilador puede sobrescribir el original).
2. Llama `onSave` del módulo antiguo → descarga → carga el nuevo → `onLoad(estado)`.
3. Si el binario nuevo falla (símbolo ausente, ABI distinta, `onLoad != 0`), **vuelve al anterior**.

`Engine` carga al iniciar las bibliotecas `rephoge_*` de `build/modules/`, ejecuta
`onUpdate` y comprueba cambios de fecha para recargar. El código de motor puede
consultar un servicio con `Engine::queryModuleService(nombre, versiónMínima)`;
los punteros obtenidos pueden dejar de ser válidos durante una recarga y deben
volver a consultarse después.

## Escribir un módulo
```cmake
# src/modules/mimodulo/CMakeLists.txt
rephoge_add_module(mimodulo
    SOURCES MiModulo.cpp          # lógica, sin dependencias del renderer
    PLUGIN  mimodulo_plugin.cpp   # exporta rpge_module_describe
    TESTS   MiModuloTests.cpp     # un ejecutable CTest por archivo
    SHADERS shaders/x.comp)       # target opcional mimodulo_shaders (necesita glslc)
```
Añade el directorio en `src/modules/CMakeLists.txt`. El módulo publica sus servicios con
`host->registerService("nombre", version, &tabla_de_funciones_C)`.

## Módulos incluidos
| Módulo | Contenido |
|---|---|
| `navigation` | NavMesh, A\*, funnel, carving dinámico, `NavAgent` |
| `shadergraph` | Grafo de nodos (PBR) → GLSL / HLSL; compilar a SPIR-V con glslc/dxc |
| `postprocess` | Bloom (13 taps), SSAO, DoF, grading, ACES/Reinhard/AgX-lite, viñeta, grano; `buildPassList()` |
| `physicsx` | Joints/hinges/muelles, CCD, cloth XPBD, fractura Voronoi, vehículo raycast; actualización runtime vía `physicsx.runtime` v1 |
| `particles` | Sistema SoA en CPU, shaders compute y ejecutor Vulkan con SSBO, emisión/actualización, billboards indirectos y fade de profundidad |
| `fluids` | SPH 3D con hash espacial; humo Stable Fluids |
| `animation` | Esqueleto, blend trees 1D/2D, aditivas, máquina de estados, IK, palette CPU y shader compute de skinning |
| `acoustics` | Atenuación, Doppler, reverb, oclusión; propagación **a través de portales** |
| `streaming` | Streaming asíncrono de niveles con histéresis; prefabs con overrides; prueba integrada con agentes y portales |
| `scripting` | Scripts visuales, C ABI nativo y cliente .NET/WPF |

## Estado y límites (honestos)
- La lógica de los módulos está probada con CTest (`ctest`). `ValidateShaders` compila los
  shaders `.vert`, `.frag` y `.comp` registrados con `glslc -O`; CI también ejecuta `spirv-val`.
- `Engine` carga, actualiza y recarga los módulos. `VulkanRenderer` ejecuta la lista de pasadas
  de `postprocess::PostProcessStack` con objetivos por nombre y escala, y encadena FXAA/HUD
  después de la composición. La exposición sigue `Scene::exposure()`; los controles del servicio
  dinámico `postprocess` aún no se propagan a la pila usada por el renderer.
- `VulkanRenderer` ahora prepara un ejecutor reutilizable de partículas: SSBO de partículas y
  free-list, emisión/actualización compute, barreras compute→vertex/indirect, draw indirect de
  billboards y fade suave leyendo profundidad como input attachment en un subpass dedicado.
  `supportsGpuParticleRendering()` y `gpuParticleFallbackReason()` exponen la capacidad; el
  emisor de demostración de `Scene` alimenta cada frame; `setGpuParticleFrameInput()` permite
  sustituir esa entrada. El sistema CPU y sus pruebas permanecen intactos, pero no hay una ruta
  CPU de billboards integrada en este renderer.
- `physicsx` actualiza cloth, vehículo y fragmentos activos desde `ModuleHost::update`. El servicio
  `physicsx.runtime` v1 permite conducir el vehículo, solicitar fracturas y consultar tiempos de
  actualización/fractura y estado resumido; las métricas se leen bajo demanda, sin logs por frame.
- La validación de TAAU por ahora es de compilación/layout; el movimiento, los portales y el
  jitter requieren comprobación visual en una ejecución Vulkan. El pase y sus recursos están
  encapsulados en `VulkanTaauPass`; la coordinación de cámara y jitter permanece en el renderer.
- Implementaciones simplificadas: SPH/vehículo/navegación son bases correctas, no sustituyen a PhysX/Recast.
- Scripting: la ventana WPF conecta al runtime C++ mediante C ABI; el smoke test C# valida carga,
  eventos, variables y propagación de errores. El runtime aún no está conectado al bucle de juego.
- Animación: `Skinning.cpp` construye la palette de matrices desde `Skeleton`/`Pose`, ofrece el
  fallback de CPU y comparte layout con `shaders/skinning.comp`. `VulkanSkinningExecutor` mantiene
  buffers por frame, despacha skinning compute y dibuja el mesh esquelético de demostración con
  motion vectors; si compute no está disponible usa el fallback CPU.

## TAAU / vectores de movimiento
Cada vértice lleva `positionDelta` (posición − posición previa; 0 = estático). `render.vert` proyecta la
posición actual y la previa (`prevMvps[pasada]`) sin jitter; `render.frag` escribe la velocidad en UV
(`NDC·0.5`) a `R16G16_SFLOAT`. El historial por objeto se guarda en el renderer antes de integrar la física;
con portales se usa la pose previa del portal. `taau.frag` cancela el jitter y reproyecta con Catmull-Rom,
recorte por varianza + AABB y rechazo por velocidad/portal.
