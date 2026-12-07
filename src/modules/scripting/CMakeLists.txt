rephoge_add_module(scripting
    SOURCES VisualScript.cpp ScriptingCAPI.cpp
    PLUGIN scripting_plugin.cpp
    TESTS ScriptingTests.cpp ScriptingCAbiTests.cpp)

# Make the same C ABI available from the scripting module DLL and the tests.
target_sources(rephoge_scripting PRIVATE ScriptingCAPI.cpp)
