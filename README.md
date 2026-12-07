# RePhoGE — Renders Photorealistics in Game Engines

Motor gráfico experimental en **C++17 y Vulkan** enfocado en pruebas de iluminación híbrida (**TFF + SEL**), PBR con IBL, visibilidad selectiva de sombras y renderizado de portales y espejos.

> **Origen del proyecto:** La arquitectura **TFF + SEL** nació inicialmente como un plugin experimental para Unreal Engine (conservado como referencia histórica en `src/TFFSEL/`), pero al no comportarse como necesitaba dentro de UE decidí construir este motor gráfico propio desde cero en C++ y Vulkan.

---

## Características principales

- **Renderer Vulkan propio (`src/render/`):**
  - Pipeline PBR con mapas de normales, AO, parallax, IBL prefiltrado (irradiancia + entorno + BRDF LUT) y niebla dependiente de la altura.
  - Renderizado de espejo y un par de portales mediante stencil buffer, limpieza selectiva de profundidad y plano de recorte en shader.
  - Postprocesado HDR con tone mapping ACES y FXAA.
  - Consultas de timestamps GPU y métricas de rendimiento en CPU (`[Perf]`).
- **Iluminación híbrida TFF + SEL (`src/Systems/TFFSELSystem.*`):**
  - Transporte indirecto por anclas de superficie en CPU con caché SoA, `WorkerPool` persistente y ruta SIMD AVX2/FMA (con fallback escalar).
  - Corrección selectiva de sombras directas mediante oráculo de visibilidad.
- **Subsistemas base:** ECS ligero (`src/core/`), física con broad-phase sweep-and-prune (`src/physics/`), configuración de gravedad (`config/gravity.cfg`) y tests unitarios con CTest (`tests/`).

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
viewport 3D y la ejecución del juego aún no están conectados. El runtime y el
renderer permanecen separados en C++/Vulkan.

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

Con el SDK de .NET 9 instalado, se puede compilar y abrir desde la raíz:

```powershell
dotnet build Editor\RePhoGE.Editor.sln -c Release
dotnet run --project Editor\RePhoGE.Editor\RePhoGE.Editor.csproj
```

Los cambios del inspector se guardan en el archivo `.world` cargado. No se
añaden objetos o assets ficticios; el resto de formatos solo aparece si existe
bajo la carpeta `Content` del proyecto. La integración con el renderer C++ se
realizará más adelante.

---

## Controles

- `W A S D`: Moverse
- `Espacio` / `Ctrl Izq.`: Subir / bajar
- `Ratón`: Mirar alrededor
- `Rueda del ratón`: Cambiar vista de diagnóstico (`LIT`, `TFF INDIRECT`, `SEL DIRECT`, `NORMALS`, `DISTANCE LOG`, `MATERIAL INPUTS`, `ALBEDO`)
- `1` / `2`: Cambiar entre el mapa de salas con portales y el laboratorio de iluminación abierta
- `[` / `]`: Bajar / subir exposición
- `F1`: Mostrar/ocultar ayuda
- `F2`: Alternar entre el editor visual de `DREAMCORE` y la vista de juego
- En el editor: `↑` / `↓` seleccionar, `A` añadir luz puntual, `X` eliminar,
  `←` / `→` ajustar intensidad/densidad, `Ctrl+S` guardar.
- `Esc`: Salir

El editor se abre por defecto. La jerarquía, el inspector, la barra de
herramientas y el estado rodean un viewport integrado dentro de la ventana;
`F2` alterna a la vista de juego y vuelve al editor. La geometría de prueba
sigue siendo la del mapa existente; `Project/Content/Demo/DREAMCORE.world`
aporta el entorno y las luces editables.

En el editor el cursor permanece visible: puedes seleccionar elementos de la
jerarquía y usar los botones `ADD LIGHT`, `DELETE` y `SAVE`; los atajos de
teclado siguen disponibles. La ventana se maximiza y la interfaz escala según
la resolución del framebuffer. En Windows, los errores fatales muestran un
diálogo con opciones para reiniciar, abrir el informe o cerrar. Los registros
y reportes se guardan en `%LOCALAPPDATA%\RePhoGE\Logs`.

---

## Estructura del proyecto

- `src/core/`: Ciclo de vida del motor, ECS básico y `WorkerPool`.
- `src/editor/`: Sesión de edición, controles de teclado y modelo del panel
  visual del editor.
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
