//taau.frag --> Temporal Anti-Aliasing Upsampling
#version 450

layout(binding = 0) uniform sampler2D lowResColor;   // 1284x724 (720p + 2px overscan)
layout(binding = 1) uniform sampler2D lowResDepth;   // 1284x724
layout(binding = 2) uniform sampler2D highResHistory;// 2568x1448 (2K + 4px overscan)
layout(binding = 3) uniform sampler2D velocityBuffer; // 1284x724 (RG16F)

layout(push_constant) uniform PushConstants {
    mat4 invViewProj;
    mat4 prevViewProj;
    vec2 jitterLowRes;     // Jitter R2 en píxeles de 720p [-0.5 .. +0.5]
    vec2 lowResSize;       // vec2(1284.0, 724.0)
    vec2 highResSize;      // vec2(2568.0, 1448.0)
} pc;

layout(location = 0) in vec2 outUV; // UV de salida [0..1] para 2560x1440
layout(location = 0) out vec4 fragColor;

vec2 velocity = texture(velocityBuffer, uv2K).rg;
vec2 prevUV = uv2K - velocity;

bool isPortalMarker(float a) {
    return abs(a - 0.5) < 0.1;
}

void main() {
    vec2 margin2K = vec2(4.0) / pc.highResSize;
    vec2 uv2K = margin2K + outUV * (vec2(1.0) - 2.0 * margin2K);

    vec2 marginLow = vec2(2.0) / pc.lowResSize;
    vec2 lowUv = marginLow + outUV * (vec2(1.0) - 2.0 * marginLow);

    vec4 currSample = texture(lowResColor, lowUv);
    vec2 velocity = texture(velocityBuffer, lowUv).rg;

    vec2 lowResCoord = lowUv * pc.lowResSize;
    vec2 nearestSampleCenter = floor(lowResCoord) + 0.5 + pc.jitterLowRes;
    vec2 distToSample = abs(lowResCoord - nearestSampleCenter);

    float sampleWeight = max(0.0, 1.0 - distToSample.x) * max(0.0, 1.0 - distToSample.y);
    vec2 nearestUv = clamp(nearestSampleCenter / pc.lowResSize, vec2(0.0), vec2(1.0));
    vec3 colorCurr = texture(lowResColor, nearestUv).rgb;

    vec2 prevUv2K = uv2K - velocity;
    vec4 histSample = texture(highResHistory, clamp(prevUv2K, vec2(0.0), vec2(1.0)));

    vec2 invLowRes = 1.0 / pc.lowResSize;
    vec3 minColor = vec3(1e9);
    vec3 maxColor = vec3(-1e9);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 sampleUv = clamp(lowUv + vec2(x, y) * invLowRes, vec2(0.0), vec2(1.0));
            vec3 c = texture(lowResColor, sampleUv).rgb;
            minColor = min(minColor, c);
            maxColor = max(maxColor, c);
        }
    }

    vec3 colorHist = clamp(histSample.rgb, minColor, maxColor);
    bool validHist = all(greaterThanEqual(prevUv2K, vec2(0.0))) && all(lessThanEqual(prevUv2K, vec2(1.0)));
    bool portalMismatch = isPortalMarker(currSample.a) != isPortalMarker(histSample.a);
    float blend = (validHist && !portalMismatch)
        ? clamp(sampleWeight * 0.45, 0.05, 0.5)
        : 1.0;
    vec3 mixedRgb = mix(colorHist, colorCurr, blend);
    if (any(isnan(mixedRgb)) || any(isinf(mixedRgb))) {
        mixedRgb = max(currSample.rgb, vec3(0.0));
    }

    fragColor = vec4(mixedRgb, currSample.a);
}
