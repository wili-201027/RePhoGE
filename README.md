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

---

## Controles

- `W A S D`: Moverse
- `Espacio` / `Ctrl Izq.`: Subir / bajar
- `Ratón`: Mirar alrededor
- `Rueda del ratón`: Cambiar vista de diagnóstico (`LIT`, `TFF INDIRECT`, `SEL DIRECT`, `NORMALS`, `DISTANCE LOG`, `MATERIAL INPUTS`, `ALBEDO`)
- `1` / `2`: Cambiar entre el mapa de salas con portales y el laboratorio de iluminación abierta
- `[` / `]`: Bajar / subir exposición
- `F1`: Mostrar/ocultar ayuda
- `Esc`: Salir

---

## Estructura del proyecto

- `src/core/`: Ciclo de vida del motor, ECS básico y `WorkerPool`.
- `src/scenes/`: Controles de cámara y definición de mapas de prueba.
- `src/physics/`: Vectores, materiales, cuerpos rígidos y motor de física.
- `src/Systems/`: `TFFSELSystem`, `PortalSystem`, `CameraMath`, `GravityConfig` y `Chemistry`.
- `src/render/`: Renderer Vulkan (`VulkanRenderer.cpp`) y shaders GLSL (`render.*`, `fxaa.*`).
- `src/TFFSEL/`: **Prototipo inicial archivado** para Unreal Engine (no se compila ni se usa en el ejecutable Vulkan).
- `tests/`: Tests unitarios CTest.
- `config/`: Configuración en tiempo de ejecución (`gravity.cfg`).

---

## Inspiración y agradecimientos

- La idea conceptual de la sala de portales y el teletransporte continuo está inspirada parcialmente en [HackerPoet/NonEuclidean](https://github.com/HackerPoet/NonEuclidean) (implementado aquí de forma independiente sobre Vulkan y GLFW).

## Licencia

Este proyecto se distribuye bajo la licencia **[MIT / Apache 2.0]** — consulta el archivo `LICENSE` para más detalles.