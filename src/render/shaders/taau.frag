//taau.frag --> Temporal Anti-Aliasing Upsampling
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

bool isPortalMarker(float a) {
    return abs(a - 0.5) < 0.1;
}

void main() {
    vec2 margin2K = vec2(4.0) / pc.highResSize;
    vec2 uv2K = margin2K + outUV * (vec2(1.0) - 2.0 * margin2K);

    vec2 marginLow = vec2(2.0) / pc.lowResSize;
    vec2 lowUv = marginLow + outUV * (vec2(1.0) - 2.0 * marginLow);

    vec4 currSample = texture(lowResColor, lowUv);

    ivec2 lowSize = ivec2(pc.lowResSize);
    vec2 sourcePosition = lowUv * pc.lowResSize - 0.5 + pc.jitterLowRes;
    ivec2 baseCoord = ivec2(floor(sourcePosition));
    vec2 sourceFraction = fract(sourcePosition);
    ivec2 centerCoord = clamp(
        ivec2(floor(sourcePosition + 0.5)), ivec2(0), lowSize - 1);
    vec2 velocity = texelFetch(velocityBuffer, centerCoord, 0).rg;
    velocity -=
        (pc.jitterLowRes - pc.previousJitterLowRes) / pc.lowResSize;
    float centerDepth = texelFetch(lowResDepth, centerCoord, 0).r;
    vec3 currentColorSum = vec3(0.0);
    float currentWeightSum = 0.0;
    for (int y = 0; y <= 1; ++y) {
        for (int x = 0; x <= 1; ++x) {
            ivec2 texel = clamp(
                baseCoord + ivec2(x, y), ivec2(0), lowSize - 1);
            float spatialWeight =
                (x == 0 ? 1.0 - sourceFraction.x : sourceFraction.x) *
                (y == 0 ? 1.0 - sourceFraction.y : sourceFraction.y);
            float sampleDepth = texelFetch(lowResDepth, texel, 0).r;
            float depthWeight = exp(-abs(sampleDepth - centerDepth) * 96.0);
            float weight = spatialWeight * depthWeight;
            currentColorSum += texelFetch(lowResColor, texel, 0).rgb * weight;
            currentWeightSum += weight;
        }
    }
    vec3 colorCurr = currentWeightSum > 1e-5
        ? currentColorSum / currentWeightSum
        : currSample.rgb;

    vec2 prevUv2K = uv2K - velocity;
    bool validHist = pc.historyValid != 0u &&
        all(greaterThanEqual(prevUv2K, vec2(0.0))) &&
        all(lessThanEqual(prevUv2K, vec2(1.0)));
    vec4 histSample = currSample;
    if (validHist) {
        histSample = texture(highResHistory, prevUv2K);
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
    bool portalMismatch = validHist &&
        isPortalMarker(currSample.a) != isPortalMarker(histSample.a);
    float blend = (validHist && !portalMismatch) ? 0.65 : 1.0;
    vec3 mixedRgb = mix(colorHist, colorCurr, blend);
    if (any(isnan(mixedRgb)) || any(isinf(mixedRgb))) {
        mixedRgb = max(currSample.rgb, vec3(0.0));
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
        fragColor = vec4(shownColor, currSample.a);
        return;
    }

    if (pc.debugMode == 2u) {
        vec3 motionColor;
        if (any(isnan(velocity)) || any(isinf(velocity)) ||
            any(greaterThan(abs(velocity), vec2(1.5)))) {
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

    fragColor = vec4(mixedRgb, currSample.a);
}
