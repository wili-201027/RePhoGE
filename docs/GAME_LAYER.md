# Project game layer

Implement a C-linkage factory returning a newly allocated IGameLayer:

    extern "C" IGameLayer* CreateMyGame() { return new MyGame(); }

In the project's CMakeLists.txt:

    rephoge_add_game_layer(FACTORY CreateMyGame SOURCES src/MyGame.cpp)

Engine owns the layer. onInit runs after the Scene and renderer initialize;
onInput receives an InputState snapshot plus queued events; onUpdate runs once
per variable frame; onFixedUpdate runs per fixed step; onRender runs just
before drawing; onShutdown runs before engine resources are destroyed.
The legacy Scene hook API remains for existing projects.
