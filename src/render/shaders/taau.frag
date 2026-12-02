//taau.frag --> Temporal Anti-Aliasing Upsampling
#version 450

layout(binding = 0) uniform sampler2D lowResColor;
layout(binding = 1) uniform sampler2D highResHistory;
layout(binding = 2) uniform sampler2D velocityBuffer;

layout(push_constant) uniform PushConstants {
    vec2 jitterLowRes;
    vec2 lowResSize;
    vec2 highResSize;
    uint historyValid;
} pc;

layout(location = 0) in vec2 outUV;
layout(location = 0) out vec4 fragColor;

bool isPortalMarker(float a) {
    return abs(a - 0.5) < 0.1;
}

void main() {
    vec2 uv2K = outUV;
    vec2 lowUv = outUV;

    vec4 currSample = texture(lowResColor, lowUv);
    vec2 velocity = texture(velocityBuffer, lowUv).rg;

    vec2 lowResCoord = lowUv * pc.lowResSize;
    vec2 nearestSampleCenter = floor(lowResCoord) + 0.5 + pc.jitterLowRes;
    vec2 distToSample = abs(lowResCoord - nearestSampleCenter);

    float sampleWeight = max(0.0, 1.0 - distToSample.x) * max(0.0, 1.0 - distToSample.y);
    vec2 nearestUv = clamp(nearestSampleCenter / pc.lowResSize, vec2(0.0), vec2(1.0));
    vec3 colorCurr = texture(lowResColor, nearestUv).rgb;

    vec2 prevUv2K = uv2K - velocity;
    bool validHistory = pc.historyValid != 0u &&
        all(greaterThanEqual(prevUv2K, vec2(0.0))) &&
        all(lessThanEqual(prevUv2K, vec2(1.0)));
    vec4 histSample = currSample;
    if (validHistory) {
        histSample = texture(
            highResHistory, clamp(prevUv2K, vec2(0.0), vec2(1.0)));
    }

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
    bool portalMismatch = isPortalMarker(currSample.a) != isPortalMarker(histSample.a);
    float blend = (validHistory && !portalMismatch)
        ? clamp(sampleWeight * 0.45, 0.05, 0.5)
        : 1.0;
    vec3 mixedRgb = mix(colorHist, colorCurr, blend);
    if (any(isnan(mixedRgb)) || any(isinf(mixedRgb))) {
        mixedRgb = max(currSample.rgb, vec3(0.0));
    }

    fragColor = vec4(mixedRgb, currSample.a);
}