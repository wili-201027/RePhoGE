//taau.frag --> Temporal Anti-Aliasing Upsampling
//
// Pipeline por pixel de salida (alta resolución):
//   1. Reconstruye el color actual con un kernel gaussiano 3x3 en baja
//      resolución, ponderado por profundidad (mantiene los bordes nítidos).
//   2. Lee el motion vector del vecino 3x3 MÁS CERCANO (dilatación): evita
//      el ghosting y el temblor en las siluetas de objetos en movimiento.
//   3. Reproyecta el historial con un filtro Catmull-Rom de 5 taps
//      (mucho menos desenfoque acumulado que el bilineal).
//   4. Rectifica el historial en espacio "tonemapeado" (anti-fireflies) con
//      recorte por varianza hacia la caja AABB de la vecindad.
//   5. Mezcla con un factor adaptativo: más historial en zonas estáticas,
//      más color actual con movimiento rápido o historial rechazado.
//
// El motion vector llega SIN jitter de TAAU: render.vert proyecta cada vértice
// con la matriz actual y con la del fotograma anterior (más su
// `positionDelta` para objetos dinámicos); el término de jitter se resta aquí.
#version 450

layout(binding = 0) uniform sampler2D lowResColor;
layout(binding = 1) uniform sampler2D lowResDepth;
layout(binding = 2) uniform sampler2D highResHistory;
layout(binding = 3) uniform sampler2D velocityBuffer;

layout(push_constant) uniform PushConstants {
    vec2 jitterLowRes;
    vec2 previousJitterLowRes;
    vec2 lowResSize;
    vec2 highResSize;
    uint historyValid;
    uint debugMode;
} pc;

layout(location = 0) in vec2 outUV;
layout(location = 0) out vec4 fragColor;

// --- Parámetros de calidad / estabilidad --------------------------------
const float BLEND_STATIC      = 0.10;  // peso del color actual con cámara/objeto quieto
const float BLEND_MOVING      = 0.32;  // peso del color actual con movimiento rápido
const float BLEND_MAX         = 0.90;  // techo cuando el historial se recorta mucho
const float MOTION_FULL_PX    = 6.0;   // píxeles de movimiento para BLEND_MOVING
const float REJECT_UV         = 0.35;  // velocidad (UV) a partir de la que se descarta
const float VARIANCE_GAMMA    = 1.25;  // anchura de la caja de varianza
const float DEPTH_SHARPNESS   = 96.0;  // rechazo de vecinos a otra profundidad

bool isPortalMarker(float a) {
    return abs(a - 0.5) < 0.1;
}

// Tonemap reversible de rango ligero: comprime los HDR altos antes de
// promediar para que un solo pixel brillante no contamine el historial.
vec3 toTm(vec3 c) {
    return c / (1.0 + max(max(c.r, c.g), c.b));
}

vec3 fromTm(vec3 c) {
    float m = clamp(max(max(c.r, c.g), c.b), 0.0, 0.999);
    return c / (1.0 - m);
}

// Recorta p hacia el centro de la caja [bmin, bmax] (en lugar de clamp por
// canal, conserva la crominancia).
vec3 clipToAabb(vec3 bmin, vec3 bmax, vec3 p) {
    vec3 center = 0.5 * (bmax + bmin);
    vec3 extent = 0.5 * (bmax - bmin) + 1e-5;
    vec3 v = p - center;
    vec3 a = abs(v / extent);
    float m = max(a.x, max(a.y, a.z));
    return m > 1.0 ? center + v / m : p;
}

// Catmull-Rom de 5 taps bilineales (Jimenez, "Filmic SMAA").
vec4 sampleCatmullRom(sampler2D tex, vec2 uv, vec2 texSize) {
    vec2 samplePos = uv * texSize;
    vec2 texPos1 = floor(samplePos - 0.5) + 0.5;
    vec2 f = samplePos - texPos1;

    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);

    vec2 w12 = w1 + w2;
    vec2 offset12 = w2 / max(w12, vec2(1e-5));

    vec2 invSize = 1.0 / texSize;
    vec2 texPos0 = (texPos1 - 1.0) * invSize;
    vec2 texPos3 = (texPos1 + 2.0) * invSize;
    vec2 texPos12 = (texPos1 + offset12) * invSize;

    vec4 result = vec4(0.0);
    result += texture(tex, vec2(texPos12.x, texPos0.y)) * (w12.x * w0.y);
    result += texture(tex, vec2(texPos0.x, texPos12.y)) * (w0.x * w12.y);
    result += texture(tex, vec2(texPos12.x, texPos12.y)) * (w12.x * w12.y);
    result += texture(tex, vec2(texPos3.x, texPos12.y)) * (w3.x * w12.y);
    result += texture(tex, vec2(texPos12.x, texPos3.y)) * (w12.x * w3.y);
    float total = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y +
                  w3.x * w12.y + w12.x * w3.y;
    return max(result / max(total, 1e-5), vec4(0.0));
}

void main() {
    // History is stored at the final output extent. Do not crop it again here:
    // the low-resolution source is already padded and cropped by lowUv.
    vec2 uv2K = outUV;

    vec2 marginLow = vec2(2.0) / pc.lowResSize;
    vec2 lowUv = marginLow + outUV * (vec2(1.0) - 2.0 * marginLow);

    ivec2 lowSize = ivec2(pc.lowResSize);
    vec2 sourcePosition = lowUv * pc.lowResSize - 0.5 + pc.jitterLowRes;
    ivec2 centerCoord = clamp(
        ivec2(floor(sourcePosition + 0.5)), ivec2(0), lowSize - 1);

    // --- Pasada única sobre la vecindad 3x3 de baja resolución -----------
    vec3 tmSamples[9];
    float alphas[9];
    float depths[9];
    ivec2 coords[9];
    vec3 m1 = vec3(0.0);
    vec3 m2 = vec3(0.0);
    vec3 boxMin = vec3(1e9);
    vec3 boxMax = vec3(-1e9);
    float closestDepth = 2.0;
    int closestIndex = 4;

    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            int i = (y + 1) * 3 + (x + 1);
            ivec2 texel = clamp(centerCoord + ivec2(x, y), ivec2(0), lowSize - 1);
            vec4 sourceSample = texelFetch(lowResColor, texel, 0);
            vec3 c = toTm(max(sourceSample.rgb, vec3(0.0)));
            alphas[i] = sourceSample.a;
            float d = texelFetch(lowResDepth, texel, 0).r;
            tmSamples[i] = c;
            depths[i] = d;
            coords[i] = texel;
            m1 += c;
            m2 += c * c;
            boxMin = min(boxMin, c);
            boxMax = max(boxMax, c);
            if (d < closestDepth) {
                closestDepth = d;
                closestIndex = i;
            }
        }
    }

    // --- Color actual: gaussiana 3x3 ponderada por profundidad -----------
    float centerDepth = depths[4];
    vec3 currentSum = vec3(0.0);
    float currentWeightSum = 0.0;
    for (int i = 0; i < 9; ++i) {
        vec2 delta = vec2(coords[i]) - sourcePosition;
        // Preserve the original Gaussian reconstruction and depth rejection.
        // The performance win in this revision comes from removing redundant
        // texture fetches, not weakening the reconstruction kernel.
        float spatialWeight = exp(-2.29 * dot(delta, delta));
        float depthWeight = exp(-abs(depths[i] - centerDepth) * DEPTH_SHARPNESS);
        float weight = spatialWeight * depthWeight;
        currentSum += tmSamples[i] * weight;
        currentWeightSum += weight;
    }
    vec3 colorCurrTm = currentWeightSum > 1e-5
        ? currentSum / currentWeightSum
        : tmSamples[4];

    // --- Velocidad: vecino más cercano (dilatación) -----------------------
    vec2 velocity = texelFetch(velocityBuffer, coords[closestIndex], 0).rg;
    velocity -=
        (pc.jitterLowRes - pc.previousJitterLowRes) / pc.lowResSize;

    // --- Historial reproyectado -------------------------------------------
    vec2 prevUv2K = uv2K - velocity;
    bool inside =
        all(greaterThanEqual(prevUv2K, vec2(0.0))) &&
        all(lessThanEqual(prevUv2K, vec2(1.0)));
    bool badVelocity =
        any(isnan(velocity)) || any(isinf(velocity)) ||
        any(greaterThan(abs(velocity), vec2(REJECT_UV)));
    bool validHist = pc.historyValid != 0u && inside && !badVelocity;

    vec3 histRgb = vec3(0.0);
    float histAlpha = alphas[4];
    if (validHist) {
        vec4 historySample = sampleCatmullRom(highResHistory, prevUv2K, pc.highResSize);
        histRgb = historySample.rgb;
        histAlpha = historySample.a;
    }
    vec3 histTm = toTm(histRgb);

    // --- Rectificación: recorte por varianza -------------------------------
    vec3 mean = m1 / 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3(0.0)));
    float motionPixels = length(velocity * pc.highResSize);
    // Con movimiento la caja se estrecha: menos ghosting.
    float gamma = mix(VARIANCE_GAMMA, 0.9, clamp(motionPixels / MOTION_FULL_PX, 0.0, 1.0));
    vec3 clipMin = max(mean - gamma * sigma, boxMin);
    vec3 clipMax = min(mean + gamma * sigma, boxMax);
    vec3 histClipped = clipToAabb(clipMin, clipMax, histTm);

    // --- Mezcla adaptativa -------------------------------------------------
    bool portalMismatch = validHist &&
        isPortalMarker(alphas[4]) != isPortalMarker(histAlpha);
    float blend = BLEND_STATIC;
    blend = mix(blend, BLEND_MOVING, clamp(motionPixels / MOTION_FULL_PX, 0.0, 1.0));
    // Cuanto más se ha tenido que recortar el historial, menos se confía en él.
    float clipDistance = length(histTm - histClipped);
    blend = clamp(blend + clipDistance * 1.5, blend, BLEND_MAX);
    if (!validHist || portalMismatch) {
        blend = 1.0;
    }

    vec3 mixedTm = mix(histClipped, colorCurrTm, blend);
    vec3 mixedRgb = fromTm(mixedTm);
    if (any(isnan(mixedRgb)) || any(isinf(mixedRgb))) {
        mixedRgb = max(fromTm(colorCurrTm), vec3(0.0));
    }

    if (pc.debugMode == 1u) {
        vec2 splitUv = vec2(
            outUV.x < 0.5 ? outUV.x * 2.0 : (outUV.x - 0.5) * 2.0,
            outUV.y);
        ivec2 rawCoord = clamp(
            ivec2(splitUv * pc.lowResSize), ivec2(0), lowSize - 1);
        vec3 rawInput = texelFetch(lowResColor, rawCoord, 0).rgb;
        vec3 shownColor = outUV.x < 0.5 ? rawInput : mixedRgb;
        if (abs(outUV.x - 0.5) <= 0.5 / pc.highResSize.x) {
            shownColor = vec3(0.9);
        }
        fragColor = vec4(shownColor, histAlpha);
        return;
    }

    if (pc.debugMode == 2u) {
        vec3 motionColor;
        if (badVelocity) {
            motionColor = vec3(1.0, 0.0, 1.0);
        } else {
            vec2 motionInPixels = velocity * pc.highResSize;
            float magnitude = length(motionInPixels);
            float intensity = clamp(magnitude * 2.0, 0.0, 1.0);
            vec2 direction = magnitude > 1e-5
                ? motionInPixels / magnitude
                : vec2(0.0);
            motionColor = vec3(
                0.5 + 0.5 * direction, intensity) * intensity;
        }
        fragColor = vec4(motionColor, 1.0);
        return;
    }

    fragColor = vec4(mixedRgb, histAlpha);
}
