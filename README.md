# RePhoGE — Renders Photorealistics in Game Engines

Motor gráfico experimental en **C++17 y Vulkan** enfocado en pruebas de iluminación híbrida (**TFF + SEL**), PBR con IBL, visibilidad selectiva de sombras y renderizado de portales y espejos.

> **Origen del proyecto:** La arquitectura **TFF + SEL** nació inicialmente como un plugin experimental para Unreal Engine (conservado como referencia histórica en `src/TFFSEL/`), pero al no comportarse como necesitaba dentro de UE decidí construir este motor gráfico propio desde cero en C++ y Vulkan.

---

## Características principales

- **Renderer Vulkan propio (`src/render/`):**
  - Pipeline PBR con mapas de normales, AO, parallax, IBL prefiltrado (irradiancia + entorno + BRDF LUT) y niebla dependiente de la altura.
  - Generación de irradiancia, prefiltrado de entorno y BRDF LUT mediante Vulkan Compute, con fallback CPU cuando faltan formatos de almacenamiento.
  - Renderizado de espejo y un par de portales mediante stencil buffer, limpieza selectiva de profundidad y plano de recorte en shader.
  - Postprocesado HDR con tone mapping ACES y FXAA.
  - Métricas CPU y timestamps GPU por pasada para IBL, escena, TAAU y postproceso (`[Perf]`).
  - Reutilización de targets de postproceso cuando sus vidas no se solapan y tienen la misma resolución.
  - El ejecutor de postproceso se separó en `VulkanPostFxExecutor`; swapchain, TAAU y recursos generales siguen en `VulkanRenderer.cpp`.
- **Iluminación híbrida TFF + SEL (`src/Systems/TFFSELSystem.*`):**
  - Transporte indirecto por anclas de superficie en CPU con caché SoA, `WorkerPool` persistente y ruta SIMD AVX2/FMA (con fallback escalar).
  - Corrección selectiva de sombras directas mediante oráculo de visibilidad.
- **Subsistemas base:** ECS ligero (`src/core/`), física con broad-phase sweep-and-prune (`src/physics/`), configuración de gravedad (`config/gravity.cfg`) y tests unitarios con CTest (`tests/`).

---

## Riesgos y trabajo pendiente

### CI y validación

- `.github/workflows/ci.yml` ejecuta builds GCC con ASan/UBSan y Clang en Linux, build y tests en Windows, compila los shaders con `glslc -O` y valida SPIR-V. En Linux habilita `VK_LAYER_KHRONOS_validation` y arranca el renderer en un smoke test bajo Xvfb.
- Para habilitar la validación en una compilación local, configurar con `-DREPHOGE_ENABLE_VULKAN_VALIDATION=ON` y ejecutar `Game3DBase --smoke-test` en un entorno gráfico.
- La carga de texturas espera ahora su fence individual. La recreación de swapchain espera los fences de frames y la cola de presentación; `vkDeviceWaitIdle` queda reservado para teardown, no para el bucle normal.
- Corregidos los dos inicializadores parciales que generaban `-Wmissing-field-initializers` en `TFFSELSystemTests`.

### Renderer y postproceso

- El postproceso y el pase TAAU están extraídos; swapchain y gestión general de recursos siguen en `src/render/VulkanRenderer.cpp`.
- Bloom en compute queda pendiente hasta que las mediciones GPU indiquen que compensa.

### Sistemas y funcionalidades

- **Partículas:** la escena alimenta la ruta Vulkan compute de almacenamiento, dibujo indirecto y fade dependiente de profundidad. No hay una ruta CPU de billboards integrada en el renderer.
- **Módulos:** `StreamingTests` integra agentes de navegación, cruce de portales y carga/descarga de chunks; faltan mapas de producción y más cargas de agentes.
- **Scripting:** existe un ABI nativo consumible desde C#, un servicio .NET y un smoke test de ida y vuelta. El editor WPF solo es compatible con Windows; el runtime C++ se compila por separado en Linux y Windows.
- **Física:** cloth XPBD, fractura y vehículo se actualizan desde `ModuleHost`; el servicio `physicsx.runtime` permite conducir, fracturar y consultar tiempos/estado. Falta integrar sus resultados visuales con la escena del renderer.
- **Animación:** el renderer dibuja un mesh esquelético de demostración con skinning compute y motion vectors; si compute no está disponible, usa el skinning CPU. La gestión genérica de assets/esqueletos sigue pendiente.

---

## Requisitos y compilación

- Compilador compatible con **C++17** (GCC/MinGW, Clang o MSVC)
- **CMake** >= 3.18
- **Vulkan SDK** (incluyendo `glslc` para compilar los shaders a SPIR-V)
- **GLFW 3** (`glfw3`)

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Para una compilación Release con optimización LTO/IPO opcional:

```bash
cmake -B build-lto -DCMAKE_BUILD_TYPE=Release -DREPHOGE_ENABLE_LTO=ON
cmake --build build-lto
```

Para ejecutar los tests unitarios:

```bash
ctest --test-dir build --output-on-failure
```

## Editor visual independiente (C#)

`Editor/RePhoGE.Editor/` contiene una aplicación WPF independiente para
Windows, con paneles modulares, jerarquía, inspector, navegador de contenido y
consola. Arranca en una pantalla de bienvenida si no hay ningún proyecto
abierto. El editor solo abre manifiestos `*.proj.rephoge`: valida su cabecera,
el nombre y las carpetas obligatorias antes de cargar el contenido real. El
viewport 3D aloja la ventana nativa de `Game3DBase` dentro de WPF mediante
`HwndHost`. El runtime y el renderer siguen ejecutándose en C++/Vulkan como
proceso independiente. El editor puede iniciar y detener el runtime, cargar y
guardar mundos `.world` y editar en vivo los objetos reflejados compatibles.
La escena todavía no es un editor general de mallas: la importación de geometría
y assets, el ciclo completo de materiales GPU, los rigs de animación y la
ejecución de scripts dentro del bucle de juego siguen pendientes.

La estructura requerida para un proyecto es:

```text
<ProjectName>/
  <ProjectName>.proj.rephoge
  Content/
  Config/
  Bins/
  Saved/
  Temp/
```

El manifiesto empieza con `RePhoGE-Project 1` y debe declarar
`name=<ProjectName>`, coincidiendo con el nombre del archivo. En Windows, los
nombres de las carpetas requeridas se validan sin distinguir mayúsculas.
El manifiesto de ejemplo está en `Project/RePhoGE.proj.rephoge`.

El navegador muestra el manifiesto como archivo de proyecto y los `.world`
como escenas, dentro de un árbol de carpetas. `Content/` es editable; `Config/`,
`Bins/`, `Saved/`, `Temp/` y el manifiesto se abren en modo de solo lectura.
La creación de proyectos valida el nombre y bloquea ubicaciones dentro de otro
proyecto, un árbol Git o carpetas protegidas del sistema.

Con el SDK de .NET 9 instalado, se puede compilar y abrir desde la raíz:

```powershell
dotnet build Editor\RePhoGE.Editor.sln -c Release
dotnet run --project Editor\RePhoGE.Editor\RePhoGE.Editor.csproj
```

Los cambios del inspector se guardan en el archivo `.world` cargado. Los assets
de texto compatibles (`.cs`, etapas GLSL, `.json`, `.anim`, `.txt` y `.md`) se
pueden editar en pestañas o abrir en una ventana aparte. Los `.mat` usan JSON versionado: los materiales antiguos (v1) se migran a un
grafo editable y los nuevos (v2) guardan nodos y conexiones. El grafo incluye
parámetros e inputs, UV, tiempo, normal por píxel, panner, noise, operaciones
matemáticas, reroutes y un nodo de salida obligatorio. El menú contextual
permite buscar y añadir nodos; sus pines muestran el tipo y la dimensión, y los
valores predeterminados se editan desde el panel de selección. La vista previa
evalúa el grafo y muestra en WPF una esfera, cubo, cilindro, cono o STL
ASCII/binario; aproxima las propiedades de superficie, pero todavía no genera
el material compilado del renderer Vulkan. La edición tipada de animaciones, la depuración de scripts y la compilación
de los grafos de material al formato consumido por el renderer siguen pendientes.

---

## Controles

- `W A S D`: Moverse
- `Espacio` / `Ctrl Izq.`: Subir / bajar
- `Ratón`: Mirar alrededor
- `Rueda del ratón`: Acercar y alejar la cámara (dolly). Los modos de diagnóstico se seleccionan mediante `Scene::setDebugView`.
- `1` / `2`: Cambiar entre el mapa de salas con portales y el laboratorio de iluminación abierta
- `[` / `]`: Bajar / subir exposición
- `P`: Activar/desactivar la emisión de partículas
- `F1`: Mostrar/ocultar ayuda
- `Esc`: Salir

El ejecutable C++ inicia directamente el runtime, con el cursor capturado para
controlar la cámara. El editor WPF de C# es una aplicación independiente que hospeda el viewport
nativo del runtime Vulkan; ambos procesos se mantienen separados y se
comunican mediante el puente local. En Windows, los errores fatales
muestran un diálogo con opciones para reiniciar, abrir el informe o cerrar. Los
registros y reportes se guardan en `%LOCALAPPDATA%\RePhoGE\Logs`.

---

## Estructura del proyecto

- `src/core/`: Ciclo de vida del motor, ECS básico y `WorkerPool`.
- `src/editor/`: Código heredado del editor C++ usado por sus tests; no forma
  parte del runtime. El editor de usuario está en `Editor/RePhoGE.Editor/`.
- `src/scenes/`: Controles de cámara y definición de mapas de prueba.
- `src/physics/`: Vectores, materiales, cuerpos rígidos y motor de física.
- `src/Systems/`: `TFFSELSystem`, `PortalSystem`, `CameraMath`, `GravityConfig` y `Chemistry`.
- `src/render/`: Renderer Vulkan (`VulkanRenderer.cpp`) y shaders GLSL (`render.*`, `fxaa.*`).
- `src/TFFSEL/`: **Prototipo inicial archivado** para Unreal Engine (no se compila ni se usa en el ejecutable Vulkan).
- `src/modules/`: Módulos hot-reload (navegación, shader graph, postproceso, física, partículas, fluidos, animación, acústica, streaming, scripting). Ver [`docs/MODULES.md`](docs/MODULES.md).
- `tests/`: Tests unitarios CTest.
- `config/`: Configuración en tiempo de ejecución (`gravity.cfg`).

---

## Inspiración y agradecimientos

- La idea conceptual de la sala de portales y el teletransporte continuo está inspirada parcialmente en [HackerPoet/NonEuclidean](https://github.com/HackerPoet/NonEuclidean) (implementado aquí de forma independiente sobre Vulkan y GLFW).

## Licencia

Este proyecto se distribuye bajo la licencia **[Apache 2.0]** — consulta el archivo `LICENSE` para más detalles.
