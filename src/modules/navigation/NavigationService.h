#pragma once
// Interfaz C del servicio "navigation" (registrado por el módulo dinámico).
// Uso desde el motor u otros módulos:
//   auto* nav = (RpgeNavigationService*)host->queryService("navigation", 1);
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct RpgeNavigationService {
    uint32_t size;
    int (*create)(void);  // devuelve un handle >= 0
    void (*destroy)(int handle);
    // vertices: xyz*vertexCount; indices: triángulos CCW vistos desde arriba.
    // params: {cellSize, agentHeight, agentRadius, maxSlopeDeg, maxStep} o NULL.
    int (*buildFromTriangles)(int handle, const float* vertices, uint32_t vertexCount,
                              const uint32_t* indices, uint32_t indexCount, const float* params);
    // Devuelve el nº de puntos escritos en outPoints (xyz) o 0 si no hay camino.
    int (*findPath)(int handle, const float* start3, const float* end3,
                    float* outPoints, uint32_t maxPoints);
    int (*addBoxObstacle)(int handle, const float* min3, const float* max3);
    int (*addCircleObstacle)(int handle, float x, float z, float radius, float minY, float maxY);
    int (*removeObstacle)(int handle, int obstacleId);
    uint32_t (*polygonCount)(int handle);
} RpgeNavigationService;
#ifdef __cplusplus
}
#endif
