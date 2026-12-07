#pragma once
// ============================================================================
// RePhoGE module ABI (C, estable).
//
// El motor solo conoce ESTE header y ModuleHost. Cada sistema opcional
// (navegación, partículas, audio 3D, scripting...) se compila como una
// biblioteca dinámica independiente que exporta `rpge_module_describe`, y se
// carga/descarga/recarga en caliente sin recompilar el motor.
//
// Reglas del ABI:
//  * Solo tipos C (sin std::string/vector a través de la frontera).
//  * Las interfaces compartidas entre módulos son structs de punteros a
//    función ("servicios") registrados por nombre y versión.
//  * Aumentar RPGE_ABI_VERSION solo cuando cambie el layout de estas structs.
// ============================================================================
#include <stdint.h>

#if defined(_WIN32)
#define RPGE_EXPORT __declspec(dllexport)
#else
#define RPGE_EXPORT __attribute__((visibility("default")))
#endif

#define RPGE_ABI_VERSION 1u

#ifdef __cplusplus
extern "C" {
#endif

enum { RPGE_LOG_INFO = 0, RPGE_LOG_WARN = 1, RPGE_LOG_ERROR = 2 };

// Lo que el motor ofrece a los módulos.
typedef struct RpgeHostApi {
    uint32_t abiVersion;
    uint32_t structSize;  // sizeof(RpgeHostApi) del host (para extensiones futuras)
    void (*log)(int level, const char* message);
    // Publica una interfaz. Devuelve 1 si se registró, 0 si el nombre ya existe.
    int (*registerService)(const char* name, uint32_t version, void* iface);
    // Devuelve la interfaz o NULL si no existe o su versión < minVersion.
    void* (*queryService)(const char* name, uint32_t minVersion);
    void (*unregisterService)(const char* name, void* iface);
} RpgeHostApi;

// Lo que cada módulo ofrece al motor.
typedef struct RpgeModuleDesc {
    uint32_t abiVersion;  // = RPGE_ABI_VERSION con el que se compiló
    const char* name;     // único, estable entre recargas
    uint32_t version;     // versión del módulo
    // savedState/savedSize: estado serializado por la versión anterior en una
    // recarga en caliente (NULL/0 en la primera carga). Devolver 0 = OK.
    int (*onLoad)(const RpgeHostApi* host, const void* savedState, uint64_t savedSize);
    void (*onUpdate)(double dt);  // puede ser NULL
    // Serializa el estado. Si buffer==NULL devuelve el tamaño necesario; si no,
    // copia hasta `capacity` bytes y devuelve el tamaño total. Puede ser NULL.
    uint64_t (*onSave)(void* buffer, uint64_t capacity);
    void (*onUnload)(void);  // puede ser NULL
} RpgeModuleDesc;

// Símbolo que debe exportar toda biblioteca de módulo.
typedef const RpgeModuleDesc* (*RpgeDescribeFn)(void);
#define RPGE_DESCRIBE_SYMBOL "rpge_module_describe"

#ifdef __cplusplus
}
#endif
