# Project Content

Open the containing project through `Project/RePhoGE.proj.rephoge`. The editor
validates that the project manifest and its required sibling folders exist
before loading this content.

`Demo/DREAMCORE.world` is the current editor-facing lighting/world fixture. It
uses the `RePhoGE-World 1` format implemented by `World::load` and contains
typed sun, point, spot, sky, and fog objects with unique content names.
Build and run `Game3DBase`, then press `F2` to open the in-engine editor. The
editor lists these objects, exposes selected lighting properties, and can save
changes back to the loaded world file.

The renderer still builds its geometry and test props in C++; this directory
does not yet define an importer for general GameObjects, scenes, materials,
scripts, or automation graphs. `DREAMCORE.world` is therefore a loadable
lighting fixture, not a claim that those asset pipelines already exist.
