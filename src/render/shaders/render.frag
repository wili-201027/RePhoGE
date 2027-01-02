// render.frag
#version 450

const float PI = 3.14159265358979323846;
const float PREFILTERED_ENVIRONMENT_MAX_LOD = 6.0;
const float DIRECT_LIGHT_INTENSITY_SCALE = 0.40;

layout(location = 0) in vec3 worldPosition;
layout(location = 1) in vec3 worldNormal;
layout(location = 2) in vec3 vertexColor;
layout(location = 3) in float emissive;
layout(location = 4) in float alpha;
layout(location = 5) in vec3 indirectColor;
layout(location = 6) flat in int roomId;
layout(location = 7) in vec4 pbrProperties;
layout(location = 8) in vec4 surfaceEffects;
layout(location = 9) in vec3 textureOrigin;
layout(location = 10) in vec4 currentClip;
layout(location = 11) in vec4 previousClip;

struct LightData {
    vec4 positionEnergy;
    vec4 colorRadius;
    vec4 parameters;   // x cutoff, y role, z cosInner, w cosOuter
    ivec4 metadata;    // x room, y portal, z role, w type (0 point, 1 sun, 2 spot)
    vec4 direction;    // xyz: direction the light travels
};

struct OccluderData {
    vec4 minimum;
    vec4 maximum;
    ivec4 metadata;
};

struct PortalData {
    vec4 centerYaw;
    vec4 extents;
};

layout(set = 0, binding = 0, std140) uniform LightingBlock {
    mat4 prevMvps[8];
    ivec4 counts;
    LightData lights[32];

    PortalData portals[2];
    vec4 fogParams[30];   // 3 vec4 per room: see lighting::FogGpuData
} lighting;

layout(set = 0, binding = 8, std430) readonly buffer LightingOccluderBlock {
    OccluderData values[];
} lightingOccluders;

layout(set = 0, binding = 1) uniform sampler2D wallNormalMap;
layout(set = 0, binding = 2) uniform sampler2D wallAoMap;
layout(set = 0, binding = 3) uniform samplerCube diffuseIrradianceMap;
layout(set = 0, binding = 4) uniform samplerCube prefilteredEnvironmentMap;
layout(set = 0, binding = 5) uniform sampler2D brdfLookup;
layout(set = 0, binding = 6) uniform sampler2D cubeAlphaMask;

layout(push_constant) uniform DrawConstants {
    mat4 mvp;
    vec4 clipPlane;
    uint clipEnabled;
    uint debugMode;
    float depthNear;
    float depthFar;
    vec4 cameraPosition;
    uint passIndex;
} drawConstants;

layout(location = 0) out vec4 outColor;
layout(location = 1) out vec2 outVelocity;

int roomForPosition(vec3 position) {
    if (position.x >= 100.0 && position.x < 110.0) return 9;
    if (position.x >= 60.0 && position.x < 100.0) return 8;
    if (position.x >= 25.0 && position.x < 35.0 &&
        position.z < -5.0) return 6;
    if (position.x >= 25.0 && position.x < 35.0 &&
        position.z > 5.0) return 7;
    if (position.x < 5.0) return 0;
    if (position.x < 15.0) return 1;
    if (position.x < 25.0) return 2;
    if (position.x < 35.0) return 3;
    if (position.x < 45.0) return 4;
    return 5;
}


vec3 fresnelSchlick(float cosine, vec3 baseReflectance) {
    float m = clamp(1.0 - cosine, 0.0, 1.0);
    float m2 = m * m;
    float factor = m2 * m2 * m;   // (1-cos)^5 sin pow()
    return baseReflectance + (1.0 - baseReflectance) * factor;
}

vec3 fresnelSchlickRoughness(
    float cosine,
    vec3 baseReflectance,
    float roughness) {
    float m = clamp(1.0 - cosine, 0.0, 1.0);
    float m2 = m * m;
    float factor = m2 * m2 * m;   // (1-cos)^5 sin pow()
    vec3 grazing = max(vec3(1.0 - roughness), baseReflectance);
    return baseReflectance + (grazing - baseReflectance) * factor;
}

const float WALL_UV_SCALE = 0.45;

// Proyección planar por eje dominante. Es LINEAL en `position`, así que
// parallaxOcclusionUv la reutiliza para convertir vectores a incrementos de UV.
vec2 wallTextureCoordinates(vec3 position, vec3 normal) {
    vec3 axisWeights = abs(normal);
    if (axisWeights.x >= axisWeights.y && axisWeights.x >= axisWeights.z) {
        return position.zy * WALL_UV_SCALE;
    }
    if (axisWeights.y >= axisWeights.z) {
        return position.xz * WALL_UV_SCALE;
    }
    return position.xy * WALL_UV_SCALE;
}

mat3 surfaceTangentFrame(
    vec3 normal,
    vec3 positionDx,
    vec3 positionDy,
    vec2 uvDx,
    vec2 uvDy) {
    vec3 tangent = normalize(positionDx * uvDy.y - positionDy * uvDx.y);
    vec3 bitangent = normalize(-positionDx * uvDy.x + positionDy * uvDx.x);
    if (dot(cross(tangent, bitangent), normal) < 0.0) {
        bitangent = -bitangent;
    }
    return mat3(tangent, bitangent, normal);
}

vec3 applyWallNormalMap(
    vec3 normal,
    vec2 uv,
    vec2 uvDx,
    vec2 uvDy,
    mat3 tangentFrame) {
    vec3 tangentNormal =
        textureGrad(wallNormalMap, uv, uvDx, uvDy).xyz * 2.0 - 1.0;
    tangentNormal.xy *= 0.12;
    tangentNormal = normalize(tangentNormal);
    return normalize(tangentFrame * tangentNormal);
}

float distributionGGX(float normalHalf, float roughness) {
    float alpha = roughness * roughness;
    float alphaSquared = alpha * alpha;
    float denominator = normalHalf * normalHalf * (alphaSquared - 1.0) + 1.0;
    return alphaSquared / max(PI * denominator * denominator, 1e-6);
}

float geometrySchlickGGX(float normalDirection, float roughness) {
    float k = (roughness + 1.0) * (roughness + 1.0) * 0.125;
    return normalDirection /
        max(normalDirection * (1.0 - k) + k, 1e-5);
}

vec3 directBrdf(
    vec3 albedo,
    vec3 normal,
    vec3 viewDirection,
    vec3 lightDirection,
    float roughness,
    float metallic) {
    vec3 halfDirection = normalize(viewDirection + lightDirection);
    float normalView = max(dot(normal, viewDirection), 1e-4);
    float normalLight = max(dot(normal, lightDirection), 0.0);
    float normalHalf = max(dot(normal, halfDirection), 0.0);
    float viewHalf = max(dot(viewDirection, halfDirection), 0.0);
    vec3 f0 = mix(vec3(0.04), albedo, metallic);
    vec3 fresnel = fresnelSchlick(viewHalf, f0);
    float distribution = distributionGGX(normalHalf, roughness);
    float geometry = geometrySchlickGGX(normalView, roughness) *
        geometrySchlickGGX(normalLight, roughness);
    vec3 specular = distribution * geometry * fresnel /
        max(4.0 * normalView * normalLight, 1e-4);
    vec3 diffuse = (1.0 - fresnel) * (1.0 - metallic) *
        albedo / PI;
    return diffuse + specular;
}

bool passesOpening(
    vec3 surface,
    vec3 lightPosition,
    int portalIndex,
    out float maxFraction,
    out float crossingFraction) {
    maxFraction = 1.0;
    crossingFraction = 1.0;
    if (portalIndex >= 0) {
        PortalData portal = lighting.portals[portalIndex];
        float cosine = cos(portal.centerYaw.w);
        float sine = sin(portal.centerYaw.w);
        vec3 startDelta = surface - portal.centerYaw.xyz;
        vec3 endDelta = lightPosition - portal.centerYaw.xyz;
        vec3 start = vec3(
            cosine * startDelta.x - sine * startDelta.z,
            startDelta.y,
            sine * startDelta.x + cosine * startDelta.z);
        vec3 end = vec3(
            cosine * endDelta.x - sine * endDelta.z,
            endDelta.y,
            sine * endDelta.x + cosine * endDelta.z);
        if (start.z * end.z >= 0.0) return false;
        float crossing = start.z / (start.z - end.z);
        crossingFraction = crossing;
        float x = start.x + (end.x - start.x) * crossing;
        float y = start.y + (end.y - start.y) * crossing;
        if (abs(x) > portal.extents.x - 0.025 ||
            abs(y) > portal.extents.y - 0.025) return false;
        maxFraction = max(0.0, crossing - 0.01);
    } else if (portalIndex <= -2 && portalIndex != -100) {
        bool xDoor = portalIndex >= -5;
        float plane = xDoor
            ? -10.0 * float(portalIndex) - 5.0
            : (portalIndex == -6 ? -5.0 : 5.0);
        float startAxis = xDoor ? surface.x : surface.z;
        float endAxis = xDoor ? lightPosition.x : lightPosition.z;
        float denominator = endAxis - startAxis;
        if ((startAxis - plane) * (endAxis - plane) >= 0.0 ||
            abs(denominator) < 1e-8) return false;
        float crossing = (plane - startAxis) / denominator;
        float alongStart = xDoor ? surface.z : surface.x;
        float alongEnd = xDoor ? lightPosition.z : lightPosition.x;
        float along = alongStart + (alongEnd - alongStart) * crossing;
        float y = surface.y + (lightPosition.y - surface.y) * crossing;
        float doorCenter = plane == 15.0 || plane == 35.0
            ? 2.0
            : ((plane == 25.0 || plane == 45.0) ? -2.0 : 0.0);
        if (y < 0.425 || y > 2.575 ||
            abs(along - doorCenter) > 1.275) return false;
        maxFraction = max(0.0, crossing - 0.01);
    }
    return true;
}

bool passesZigzagPartitions(vec3 surface, vec3 lightPosition) {
    const float partitionPlanes[2] = float[2](10.0, 20.0);
    const float doorCenters[2] = float[2](2.0, -2.0);
    for (int i = 0; i < 2; ++i) {
        float denominator = lightPosition.x - surface.x;
        if (abs(denominator) < 1e-8) continue;
        float crossing = (partitionPlanes[i] - surface.x) / denominator;
        if (crossing <= 0.0 || crossing >= 1.0) continue;
        float z = mix(surface.z, lightPosition.z, crossing);
        float y = mix(surface.y, lightPosition.y, crossing);
        if (abs(z - doorCenters[i]) > 1.275 ||
            y < 0.425 || y > 2.575) return false;
    }
    return true;
}

float tffSegmentVisibility(
    vec3 surface,
    vec3 lightPosition,
    float maxFraction,
    int room) {
    vec3 ray = lightPosition - surface;
    float rayLengthSquared = dot(ray, ray);
    if (rayLengthSquared < 1e-8) return 1.0;
    vec3 direction = ray * inversesqrt(rayLengthSquared);
    float visibility = 1.0;
    for (int i = 0; i < lighting.counts.y; ++i) {
        OccluderData occluder = lightingOccluders.values[i];
        if (occluder.metadata.x != room) continue;

        vec3 center = (occluder.minimum.xyz + occluder.maximum.xyz) * 0.5;
        float fraction = dot(center - surface, ray) / rayLengthSquared;
        if (fraction <= 0.0 || fraction >= maxFraction) continue;

        vec3 closest = surface + ray * fraction;
        vec3 halfSize = (occluder.maximum.xyz - occluder.minimum.xyz) * 0.5;
        vec3 referenceAxis = abs(direction.y) < 0.9
            ? vec3(0.0, 1.0, 0.0)
            : vec3(1.0, 0.0, 0.0);
        vec3 tangent = normalize(cross(direction, referenceAxis));
        vec3 bitangent = cross(direction, tangent);
        float halfWidth = dot(abs(tangent), halfSize);
        float halfHeight = dot(abs(bitangent), halfSize);
        vec3 offset = closest - center;
        vec2 localOffset = vec2(
            dot(offset, tangent), dot(offset, bitangent));
        float distanceToSilhouette = max(
            abs(localOffset.x) - halfWidth,
            abs(localOffset.y) - halfHeight);
        visibility *= smoothstep(-0.24, 0.24, distanceToSilhouette);
        if (visibility <= 0.001) return 0.0;
    }
    return visibility;
}

vec3 mapPositionThroughPortal(vec3 position, int entryIndex) {
    PortalData entry = lighting.portals[entryIndex];
    PortalData exit = lighting.portals[entryIndex ^ 1];
    vec3 delta = position - entry.centerYaw.xyz;
    float entryCosine = cos(entry.centerYaw.w);
    float entrySine = sin(entry.centerYaw.w);
    float localX = entryCosine * delta.x - entrySine * delta.z;
    float localZ = entrySine * delta.x + entryCosine * delta.z;
    float mappedX = -localX;
    float mappedZ = -localZ;
    float exitCosine = cos(exit.centerYaw.w);
    float exitSine = sin(exit.centerYaw.w);
    return vec3(
        exit.centerYaw.x + exitCosine * mappedX + exitSine * mappedZ,
        exit.centerYaw.y + delta.y,
        exit.centerYaw.z - exitSine * mappedX + exitCosine * mappedZ);
}

float tffVisibility(vec3 surface, vec3 lightPosition, int portalIndex) {
    if (portalIndex == -1 &&
        !passesZigzagPartitions(surface, lightPosition)) {
        return 0.0;
    }
    float maxFraction;
    float crossingFraction;
    if (!passesOpening(
            surface, lightPosition, portalIndex,
            maxFraction, crossingFraction)) {
        return 0.0;
    }

    float visibility = tffSegmentVisibility(
        surface, lightPosition, maxFraction, roomForPosition(surface));
    if (portalIndex >= 0) {
        vec3 crossing = mix(surface, lightPosition, crossingFraction);
        vec3 sourceCrossing =
            mapPositionThroughPortal(crossing, portalIndex);
        vec3 sourceLight =
            mapPositionThroughPortal(lightPosition, portalIndex);
        PortalData sourcePortal = lighting.portals[portalIndex ^ 1];
        vec3 sourceNormal = vec3(
            sin(sourcePortal.centerYaw.w), 0.0,
            cos(sourcePortal.centerYaw.w));
        vec3 sourceStart = sourceCrossing + sourceNormal * 0.02;
        visibility *= tffSegmentVisibility(
            sourceStart,
            sourceLight,
            1.0,
            roomForPosition(sourceStart));
    }
    return visibility;
}

bool rayIntersectsAabb(
    vec3 start,
    vec3 end,
    vec3 minimum,
    vec3 maximum,
    float maxFraction) {
    vec3 ray = end - start;
    float nearFraction = 0.0;
    float farFraction = maxFraction;
    for (int axis = 0; axis < 3; ++axis) {
        if (abs(ray[axis]) < 1e-6) {
            if (start[axis] < minimum[axis] ||
                start[axis] > maximum[axis]) return false;
            continue;
        }
        float first = (minimum[axis] - start[axis]) / ray[axis];
        float second = (maximum[axis] - start[axis]) / ray[axis];
        nearFraction = max(nearFraction, min(first, second));
        farFraction = min(farFraction, max(first, second));
        if (nearFraction > farFraction) return false;
    }
    return farFraction > 0.001 && nearFraction < maxFraction;
}

bool exactSegmentOccluded(
    vec3 start,
    vec3 end,
    float maxFraction,
    int room) {
    for (int i = 0; i < lighting.counts.y; ++i) {
        OccluderData occluder = lightingOccluders.values[i];
        if (occluder.metadata.x != room) continue;
        if (rayIntersectsAabb(
                start, end, occluder.minimum.xyz,
                occluder.maximum.xyz, maxFraction)) return true;
    }
    return false;
}

bool exactSampleVisible(
    vec3 surface,
    vec3 lightPosition,
    int portalIndex) {
    if (portalIndex == -1 &&
        !passesZigzagPartitions(surface, lightPosition)) return false;
    float maxFraction;
    float crossingFraction;
    if (!passesOpening(
            surface, lightPosition, portalIndex,
            maxFraction, crossingFraction)) return false;
    if (exactSegmentOccluded(
            surface, lightPosition, maxFraction,
            roomForPosition(surface))) return false;
    if (portalIndex >= 0) {
        vec3 crossing = mix(surface, lightPosition, crossingFraction);
        vec3 sourceCrossing =
            mapPositionThroughPortal(crossing, portalIndex);
        vec3 sourceLight =
            mapPositionThroughPortal(lightPosition, portalIndex);
        PortalData sourcePortal = lighting.portals[portalIndex ^ 1];
        vec3 sourceNormal = vec3(
            sin(sourcePortal.centerYaw.w), 0.0,
            cos(sourcePortal.centerYaw.w));
        vec3 sourceStart = sourceCrossing + sourceNormal * 0.02;
        if (exactSegmentOccluded(
                sourceStart, sourceLight, 1.0,
                roomForPosition(sourceStart))) return false;
    }
    return true;
}

float selectedPixelVisibility(
    vec3 surface,
    vec3 lightPosition,
    int portalIndex,
    float sourceRadius) {
    float estimate = tffVisibility(surface, lightPosition, portalIndex);
    if (estimate >= 0.999) return 1.0;
    bool fullyOccludedEstimate = estimate <= 0.02;
    bool centerVisible =
        exactSampleVisible(surface, lightPosition, portalIndex);
    if (fullyOccludedEstimate && !centerVisible) return 0.0;
    if (sourceRadius <= 1e-5) {
        return centerVisible ? 1.0 : 0.0;
    }

    vec3 direction = normalize(lightPosition - surface);
    vec3 referenceAxis = abs(direction.y) < 0.9
        ? vec3(0.0, 1.0, 0.0)
        : vec3(1.0, 0.0, 0.0);
    vec3 tangent = normalize(cross(direction, referenceAxis));
    vec3 bitangent = cross(direction, tangent);
    const float goldenAngle = 2.39996323;
    const int sampleCount = 8;
    float visibleSamples = centerVisible ? 1.0 : 0.0;
    for (int sampleIndex = 1; sampleIndex < sampleCount; ++sampleIndex) {
        float diskRadius =
            sqrt(float(sampleIndex) / float(sampleCount - 1));
        float angle = float(sampleIndex) * goldenAngle;
        vec3 samplePosition = lightPosition + sourceRadius * diskRadius *
            (tangent * cos(angle) + bitangent * sin(angle));
        visibleSamples += exactSampleVisible(
            surface, samplePosition, portalIndex) ? 1.0 : 0.0;
    }
    return visibleSamples / float(sampleCount);
}

// ---------------------------------------------------------------------------
// Sky light + participating media (fog)
// ---------------------------------------------------------------------------
float roomSkyAmount(int room) {
    // Ambient/environment light exists only where a SkyLight reaches the room.
    if (room < 0) return 0.0;
    return ((lighting.counts.z >> min(room, 31)) & 1) != 0 ? 1.0 : 0.0;
}

struct FogParams {
    int type;           // 0 none 1 exp 2 exp^2 3 linear 4 height 5 layer
    float density;
    float falloff;
    float baseHeight;
    float start;
    float endOrThickness;
    float anisotropy;
    float absorption;
    vec3 albedo;
    float ambientScatter;
};

FogParams fogParamsForRoom(int room) {
    FogParams f;
    vec4 a = lighting.fogParams[room * 3 + 0];
    vec4 b = lighting.fogParams[room * 3 + 1];
    vec4 c = lighting.fogParams[room * 3 + 2];
    f.type = int(a.x + 0.5);
    f.density = a.y;
    f.falloff = a.z;
    f.baseHeight = a.w;
    f.start = b.x;
    f.endOrThickness = b.y;
    f.anisotropy = b.z;
    f.absorption = b.w;
    f.albedo = c.rgb;
    f.ambientScatter = c.w;
    return f;
}

// Density of the medium itself: used for light paths (independent of the eye).
float fogMediumDensity(FogParams f, vec3 p) {
    if (f.type == 1 || f.type == 2) return f.density;
    if (f.type == 3) return f.density * 0.5;
    if (f.type == 4) {
        return f.density * exp(-f.falloff * max(p.y - f.baseHeight, 0.0));
    }
    if (f.type == 5) {
        float t = abs(p.y - f.baseHeight) / max(f.endOrThickness, 1e-3);
        return f.density * (1.0 - smoothstep(0.0, 1.0, t));
    }
    return 0.0;
}

// Density along the camera ray, `s` units from the eye. Exp^2 and linear fog
// build up with distance; height/layer fog are position dependent.
float fogViewDensity(FogParams f, vec3 p, float s) {
    if (f.type == 1) return f.density;
    if (f.type == 2) return 2.0 * f.density * f.density * s;
    if (f.type == 3) {
        return f.density * clamp(
            (s - f.start) / max(f.endOrThickness - f.start, 1e-3), 0.0, 1.0);
    }
    return fogMediumDensity(f, p);
}

vec3 fogExtinctionTint(FogParams f) {
    return max(f.albedo + f.absorption * (vec3(1.0) - f.albedo), vec3(0.02));
}

float fogLightPathDepth(FogParams f, vec3 from, vec3 to) {
    float pathLength = length(to - from);
    float depth = 0.0;
    for (int i = 0; i < 3; ++i) {
        float t = (float(i) + 0.5) / 3.0;
        depth += fogMediumDensity(f, mix(from, to, t));
    }
    return depth * pathLength / 3.0;
}

float henyeyGreenstein(float cosTheta, float g) {
    float denominator = 1.0 + g * g - 2.0 * g * cosTheta;
    return (1.0 - g * g) /
        (4.0 * PI * pow(max(denominator, 1e-4), 1.5));
}

// Light scattered towards the eye at point p by every light of the room.
// The fog's density model changes both the light that survives the trip to p
// (transmittance, tinted per channel) and, through the phase function, how
// much of it is redirected to the camera.
vec3 fogLightInscatter(
    FogParams f, vec3 p, vec3 viewDirection, int room, vec3 tint) {
    vec3 total = vec3(0.0);
    for (int i = 0; i < lighting.counts.x; ++i) {
        LightData light = lighting.lights[i];
        if (light.metadata.x != room) continue;
        int lightType = light.metadata.w;
        vec3 toLight;
        vec3 pathEnd;
        float attenuation;
        if (lightType == 1) {
            toLight = -light.direction.xyz;
            pathEnd = p + toLight * 30.0;
            attenuation = light.positionEnergy.w *
                DIRECT_LIGHT_INTENSITY_SCALE;
        } else {
            vec3 delta = light.positionEnergy.xyz - p;
            float distanceToLight = max(length(delta), 1e-3);
            toLight = delta / distanceToLight;
            pathEnd = light.positionEnergy.xyz;
            float cutoffRadius = max(light.parameters.x, 0.1);
            float cutoff = 1.0 - smoothstep(
                0.45, 1.25, distanceToLight / cutoffRadius);
            float sourceRadius = max(light.colorRadius.w, 0.05);
            attenuation = light.positionEnergy.w *
                DIRECT_LIGHT_INTENSITY_SCALE * (4.0 * PI) *
                cutoff * cutoff /
                max(distanceToLight * distanceToLight +
                    sourceRadius * sourceRadius, 0.25);
            if (lightType == 2) {
                float cosAngle = dot(-toLight, light.direction.xyz);
                attenuation *= smoothstep(
                    light.parameters.w, light.parameters.z, cosAngle);
            }
        }
        if (attenuation <= 1e-5) continue;
        vec3 survived = exp(-fogLightPathDepth(f, p, pathEnd) * tint);
        float phase = henyeyGreenstein(
            dot(toLight, viewDirection), f.anisotropy) * 4.0 * PI;
        total += light.colorRadius.rgb * survived *
            (attenuation * phase / (4.0 * PI));
    }
    return total;
}

vec3 applyFog(vec3 color, vec3 position, int room) {
    if (room < 0 || room >= 10) return color;
    FogParams f = fogParamsForRoom(room);
    if (f.type == 0) return color;
    vec3 eye = drawConstants.cameraPosition.xyz;
    vec3 ray = position - eye;
    float rayLength = length(ray);
    if (rayLength < 1e-4) return color;
    vec3 direction = ray / rayLength;
    vec3 tint = fogExtinctionTint(f);
    // Ambient in-scatter exists only when a sky light reaches this room.
    vec3 ambient = roomSkyAmount(room) * f.ambientScatter * textureLod(
        prefilteredEnvironmentMap, vec3(0.0, 1.0, 0.0),
        PREFILTERED_ENVIRONMENT_MAX_LOD).rgb;
    const int steps = 20;
    float stepLength = rayLength / float(steps);
    const float jitter = 0.5;
    vec3 transmittance = vec3(1.0);
    vec3 scattered = vec3(0.0);
    for (int i = 0; i < steps; ++i) {
        float s = (float(i) + jitter) * stepLength;
        vec3 p = eye + direction * s;
        float sigma = fogViewDensity(f, p, s);
        if (sigma <= 1e-6) continue;
        vec3 stepTransmittance = exp(-sigma * tint * stepLength);
        vec3 incoming = ambient +
            fogLightInscatter(f, p, direction, room, tint);
        scattered += transmittance * (f.albedo * incoming / tint) *
            (vec3(1.0) - stepTransmittance);
        transmittance *= stepTransmittance;
    }
    return color * transmittance + scattered;
}

// Velocidad en espacio UV [0,1]. Las posiciones clip llegan interpoladas desde
// render.vert (lineales en clip space => interpolación exacta, sin matmul por
// pixel).
vec2 motionVector() {
    if (currentClip.w <= 1e-6 || previousClip.w <= 1e-6) {
        return vec2(2.0);
    }
    vec2 currentUv = currentClip.xy / currentClip.w * 0.5 + 0.5;
    vec2 previousUv = previousClip.xy / previousClip.w * 0.5 + 0.5;
    return currentUv - previousUv;
}

// ---------------------------------------------------------------------------
// Parallax Occlusion Mapping (referencia CPU y tests: src/render/ParallaxMath.h)
// El canal alfa de wallNormalMap es la altura h in [0,1]; h = 0.5 coincide con
// el polígono y el relieve total mide `reliefDepth` metros. El rayo de visión se
// recorre en capas (más capas en ángulos rasantes) y la intersección se refina
// por interpolación lineal. Todo en espacio mundo: no depende de la orientación
// del frame tangente. Sin escritura de profundidad (conserva early-Z).
// ---------------------------------------------------------------------------
const int POM_MIN_LAYERS = 8;
const int POM_MAX_LAYERS = 40;
const float POM_FADE_START = 12.0;   // metros: el efecto se desvanece con la distancia
const float POM_FADE_END = 30.0;

float pomHeight(vec2 uv, vec2 uvDx, vec2 uvDy) {
    return textureGrad(wallNormalMap, uv, uvDx, uvDy).a;
}

vec2 parallaxOcclusionUv(
    vec2 uv,
    vec3 normal,
    vec3 viewDirection,
    float reliefDepth,
    vec2 uvDx,
    vec2 uvDy) {
    float nv = dot(normal, viewDirection);
    if (nv <= 0.0 || reliefDepth <= 0.0) return uv;
    // UV por metro de altura a lo largo del rayo: uv(Q - N*H), Q = P0 + V*H/(V.N)
    vec2 uvPerHeight = wallTextureCoordinates(
        viewDirection / max(nv, 0.12) - normal, normal);
    float layers = mix(
        float(POM_MAX_LAYERS), float(POM_MIN_LAYERS), clamp(nv, 0.0, 1.0));
    float layerDepth = 1.0 / layers;
    vec2 layerUv = -uvPerHeight * (reliefDepth * layerDepth);
    vec2 currentUv = uv + uvPerHeight * (reliefDepth * 0.5);   // plano superior
    float rayDepth = 0.0;
    float surfaceDepth = 1.0 - pomHeight(currentUv, uvDx, uvDy);
    vec2 previousUv = currentUv;
    float previousRay = 0.0;
    float previousSurface = surfaceDepth;
    for (int i = 0; i < POM_MAX_LAYERS; ++i) {
        if (float(i) >= layers || rayDepth >= surfaceDepth) break;
        previousUv = currentUv;
        previousRay = rayDepth;
        previousSurface = surfaceDepth;
        rayDepth += layerDepth;
        currentUv += layerUv;
        surfaceDepth = 1.0 - pomHeight(currentUv, uvDx, uvDy);
    }
    float before = previousSurface - previousRay;   // > 0: el rayo aún está sobre la superficie
    float after = surfaceDepth - rayDepth;          // <= 0: ya la ha cruzado
    float denominator = before - after;
    float t = denominator > 1e-5 ? clamp(before / denominator, 0.0, 1.0) : 1.0;
    return mix(previousUv, currentUv, t);
}

void main() {
    outVelocity = vec2(0.0);
    vec3 derivativeNormal = normalize(worldNormal);
    vec3 surfaceTexturePosition = pbrProperties.w > 1.5
        ? worldPosition - textureOrigin
        : worldPosition;
    vec2 wallUv = wallTextureCoordinates(
        surfaceTexturePosition, derivativeNormal);
    vec3 positionDx = dFdx(worldPosition);
    vec3 positionDy = dFdy(worldPosition);
    vec2 wallUvDx = dFdx(wallUv);
    vec2 wallUvDy = dFdy(wallUv);
    if (any(isnan(vertexColor)) || any(isinf(vertexColor))) {
        outColor = vec4(1.0, 0.0, 1.0, 1.0);
        return;
    }
    if (drawConstants.clipEnabled != 0u &&
        dot(drawConstants.clipPlane, vec4(worldPosition, 1.0)) < 0.0) {
        discard;
    }

    if (any(isnan(worldPosition)) || any(isinf(worldPosition)) ||
        any(isnan(worldNormal)) || any(isinf(worldNormal)) ||
        any(isnan(indirectColor)) || any(isinf(indirectColor))) {
        outColor = vec4(1.0, 0.0, 1.0, 1.0);
        return;
    }
    outVelocity = motionVector();

    vec3 normal = derivativeNormal;
    vec3 viewDirection = normalize(
        drawConstants.cameraPosition.xyz - worldPosition);
    float roughness = clamp(pbrProperties.x, 0.045, 1.0);
    float metallic = clamp(pbrProperties.y, 0.0, 1.0);
    float ambientOcclusion = clamp(pbrProperties.z, 0.0, 1.0);
    vec3 albedo = max(vertexColor, vec3(0.0));
    if (pbrProperties.w > 0.5) {
        mat3 tangentFrame = surfaceTangentFrame(
            normal, positionDx, positionDy, wallUvDx, wallUvDy);
        if (pbrProperties.w > 1.5 && surfaceEffects.x > 0.0) {
            // surfaceEffects.x: amplitud histórica en UV; relieve en metros = x / escala UV.
            float cameraDistance = length(
                drawConstants.cameraPosition.xyz - worldPosition);
            float reliefFade = 1.0 -
                smoothstep(POM_FADE_START, POM_FADE_END, cameraDistance);
            wallUv = parallaxOcclusionUv(
                wallUv, normal, viewDirection,
                surfaceEffects.x / WALL_UV_SCALE * reliefFade,
                wallUvDx, wallUvDy);
        }
        if (surfaceEffects.w > 0.5 &&
            textureGrad(
                cubeAlphaMask, wallUv, wallUvDx, wallUvDy).r < 0.45) {
            discard;
        }
        normal = applyWallNormalMap(
            normal, wallUv, wallUvDx, wallUvDy, tangentFrame);
        ambientOcclusion *= textureGrad(
            wallAoMap, wallUv, wallUvDx, wallUvDy).r;
    }

    if (drawConstants.debugMode == 3u) {
        outVelocity = vec2(0.0);
        outColor = vec4(normal * 0.5 + 0.5, 1.0);
        return;
    }
    if (drawConstants.debugMode == 4u) {
        float nearPlane = max(drawConstants.depthNear, 1e-4);
        float farPlane = max(drawConstants.depthFar, nearPlane + 1e-3);
        float cameraDistance = nearPlane * farPlane /
            max(farPlane - gl_FragCoord.z * (farPlane - nearPlane), 1e-6);
        float depthVisualization =
            log2(1.0 + cameraDistance) / log2(21.0);
        outColor = vec4(vec3(clamp(depthVisualization, 0.0, 1.0)), 1.0);
        return;
    }
    if (drawConstants.debugMode == 5u) {
        outColor = vec4(roughness, metallic, ambientOcclusion, 1.0);
        return;
    }
    if (drawConstants.debugMode == 6u) {
        outColor = vec4(albedo, 1.0);
        return;
    }
    if (drawConstants.debugMode == 7u) {
        outVelocity = vec2(0.0);
        outColor = vec4(max(albedo + vertexColor * max(emissive, 0.0), vec3(0.0)), alpha);
        return;
    }
    if (drawConstants.debugMode == 0u && emissive > 1.5) {
        // Sky dome wall: shows the SkyLight, or black if the room has none.
        vec3 viewRay = normalize(worldPosition - drawConstants.cameraPosition.xyz);
        vec3 sky = roomSkyAmount(roomId) * textureLod(
            prefilteredEnvironmentMap, viewRay, 0.0).rgb;
        outColor = vec4(applyFog(sky, worldPosition, roomId), alpha);
        return;
    }
    if (drawConstants.debugMode == 0u && emissive > 0.5) {
        outColor = vec4(vertexColor, alpha);
        return;
    }

    float normalView = max(dot(normal, viewDirection), 0.0);
    vec3 f0 = mix(vec3(0.04), albedo, metallic);
    vec3 ambientFresnel = fresnelSchlickRoughness(
        normalView, f0, roughness);
    vec2 brdf = texture(
        brdfLookup, vec2(normalView, roughness)).rg;
    vec3 reflectedDirection = reflect(-viewDirection, normal);
    float skyAmount = roomSkyAmount(roomId);
    vec3 prefiltered = skyAmount * textureLod(
        prefilteredEnvironmentMap,
        reflectedDirection,
        roughness * PREFILTERED_ENVIRONMENT_MAX_LOD).rgb;
    vec3 diffuseIrradiance = skyAmount * texture(
        diffuseIrradianceMap, normal).rgb;
    vec3 indirectDiffuse = diffuseIrradiance * albedo *
        (1.0 - ambientFresnel) * (1.0 - metallic);
    vec3 indirectSpecular = prefiltered *
        (f0 * brdf.x + brdf.y);
    vec3 shadedColor =
        (indirectColor * (1.0 - metallic) +
         indirectDiffuse + indirectSpecular) * ambientOcclusion;
    vec3 selDirect = vec3(0.0);
    if (surfaceEffects.z > 0.0) {
        vec3 transmittedDirection = refract(
            -viewDirection, normal, 1.0 / 1.45);
        if (dot(transmittedDirection, transmittedDirection) < 1e-5) {
            transmittedDirection = reflect(-viewDirection, normal);
        }
        vec3 transmittedColor = skyAmount * textureLod(
            prefilteredEnvironmentMap,
            transmittedDirection,
            roughness * PREFILTERED_ENVIRONMENT_MAX_LOD).rgb;
        vec3 transmissionFresnel = fresnelSchlick(normalView, f0);
        float fresnel = max(
            max(transmissionFresnel.r, transmissionFresnel.g),
            transmissionFresnel.b);
        shadedColor = mix(
            shadedColor, transmittedColor,
            clamp(surfaceEffects.z, 0.0, 1.0) * (1.0 - fresnel));
    }
    if (roomId >= 0 &&
        (drawConstants.debugMode == 0u || drawConstants.debugMode == 2u)) {
        FogParams roomFog = fogParamsForRoom(roomId);   // invariante del bucle
        for (int i = 0; i < lighting.counts.x; ++i) {
            LightData light = lighting.lights[i];
            if (light.metadata.x != roomId) continue;
            int lightType = light.metadata.w;
            vec3 lightPosition = light.positionEnergy.xyz;
            vec3 direction;
            float distanceToLight;
            if (lightType == 1) {
                // Sun: parallel rays, no distance falloff.
                direction = -light.direction.xyz;
                distanceToLight = 500.0;
                lightPosition = worldPosition + direction * 500.0;
            } else {
                vec3 toLight = lightPosition - worldPosition;
                distanceToLight = length(toLight);
                if (distanceToLight < 1e-4) continue;
                direction = toLight / distanceToLight;
            }
            float normalLight = max(0.0, dot(normal, direction));
            if (normalLight <= 0.0) continue;
            float attenuation;
            if (lightType == 1) {
                attenuation = light.positionEnergy.w *
                    DIRECT_LIGHT_INTENSITY_SCALE;
            } else {
                float cutoffRadius = max(light.parameters.x, 0.1);
                float cutoffRatio = distanceToLight / cutoffRadius;
                float cutoff = 1.0 - smoothstep(0.45, 1.25, cutoffRatio);
                float sourceRadius = max(light.colorRadius.w, 0.05);
                attenuation = light.positionEnergy.w *
                    DIRECT_LIGHT_INTENSITY_SCALE * (4.0 * PI) *
                    cutoff * cutoff /
                    max(distanceToLight * distanceToLight +
                        sourceRadius * sourceRadius, 0.25);
                if (lightType == 2) {
                    float cosAngle = dot(-direction, light.direction.xyz);
                    attenuation *= smoothstep(
                        light.parameters.w, light.parameters.z, cosAngle);
                }
            }
            // Atenuación exactamente 0 (fuera del radio de corte o del cono):
            // evita la visibilidad por píxel, la parte más cara del bucle.
            if (attenuation == 0.0) continue;
            float visibility = selectedPixelVisibility(
                worldPosition + normal * 0.015,
                lightPosition,
                light.metadata.y,
                light.colorRadius.w);
            vec3 brdf = directBrdf(
                albedo, normal, viewDirection, direction,
                roughness, metallic);
            vec3 directContribution = brdf * light.colorRadius.rgb *
                (normalLight * attenuation * visibility);
            // Fog between the light and the surface dims and tints the light;
            // how much depends on the fog's density model.
            if (roomFog.type != 0 && attenuation > 0.0) {
                vec3 pathEnd = lightType == 1
                    ? worldPosition + direction * 30.0
                    : lightPosition;
                directContribution *= exp(
                    -fogLightPathDepth(roomFog, worldPosition, pathEnd) *
                    fogExtinctionTint(roomFog));
            }
            selDirect += directContribution;
            shadedColor += directContribution;
        }
    }

    if (drawConstants.debugMode == 1u) {
        outColor = vec4(max(indirectColor, vec3(0.0)), 1.0);
        return;
    }
    if (drawConstants.debugMode == 2u) {
        outColor = vec4(max(selDirect, vec3(0.0)), 1.0);
        return;
    }

    // Fog: type, density and scattering come from the room's FogVolume.
    shadedColor = applyFog(shadedColor, worldPosition, roomId);

    if (any(isnan(shadedColor)) || any(isinf(shadedColor))) {
        outColor = vec4(1.0, 0.0, 1.0, 1.0);
        return;
    }
    float baseAlpha = alpha * clamp(surfaceEffects.y, 0.0, 1.0);
    float finalAlpha = (drawConstants.clipEnabled != 0u) ? 0.5 : baseAlpha;
    outColor = vec4(shadedColor, finalAlpha);
}
