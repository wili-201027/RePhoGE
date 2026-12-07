#version 450

layout(set = 0, binding = 0) uniform sampler2D sceneColor;
layout(location = 0) in vec2 textureCoordinates;
layout(location = 0) out vec4 outColor;

layout(push_constant) uniform PostProcessConstants {
    float exposure;
    uint diagnosticMode;
    uint fxaaEnabled;
    uint editorMode;
    vec4 viewportRect;
} postProcess;

vec3 toneMap(vec3 hdrColor) {
    vec3 exposed = max(hdrColor * max(postProcess.exposure, 0.01), vec3(0.0));
    return clamp(
        (exposed * (2.51 * exposed + 0.03)) /
        (exposed * (2.43 * exposed + 0.59) + 0.14),
        vec3(0.0),
        vec3(1.0));
}

vec3 sampleDisplayColor(vec2 uv) {
    bool displayInput = (postProcess.editorMode & 2u) != 0u;
    vec2 margin = displayInput
        ? vec2(0.0)
        : vec2(4.0) / vec2(textureSize(sceneColor, 0));
    uv = clamp(uv, margin, vec2(1.0) - margin);
    vec3 hdrColor = texture(sceneColor, uv).rgb;
    if (any(isnan(hdrColor)) || any(isinf(hdrColor))) {
        return vec3(1.0, 0.0, 1.0);
    }
    return displayInput
        ? clamp(hdrColor, vec3(0.0), vec3(1.0))
        : toneMap(hdrColor);
}

float luminance(vec3 color) {
    return dot(color, vec3(0.299, 0.587, 0.114));
}

void main() {
    vec2 texel = 1.0 / vec2(textureSize(sceneColor, 0));
    bool displayInput = (postProcess.editorMode & 2u) != 0u;
    vec2 margin = displayInput ? vec2(0.0) : vec2(4.0) * texel;
    vec2 sourceCoordinates = textureCoordinates;
    if ((postProcess.editorMode & 1u) != 0u) {
        vec2 viewportMinimum = postProcess.viewportRect.xy;
        vec2 viewportMaximum = viewportMinimum + postProcess.viewportRect.zw;
        if (any(lessThan(textureCoordinates, viewportMinimum)) ||
            any(greaterThanEqual(textureCoordinates, viewportMaximum))) {
            outColor = vec4(0.025, 0.034, 0.047, 1.0);
            return;
        }
        sourceCoordinates =
            (textureCoordinates - viewportMinimum) / postProcess.viewportRect.zw;
    }
    vec2 uv = margin + sourceCoordinates * (vec2(1.0) - 2.0 * margin);
    vec3 inputColor = texture(sceneColor, uv).rgb;
    if (postProcess.diagnosticMode == 2u) {
        outColor = vec4(inputColor, 1.0);
        return;
    }
    vec3 center = sampleDisplayColor(uv);
    if (postProcess.diagnosticMode != 0u ||
        postProcess.fxaaEnabled == 0u) {
        outColor = vec4(center, 1.0);
        return;
    }
    vec3 northwest = sampleDisplayColor(
        uv + texel * vec2(-1.0, -1.0));
    vec3 northeast = sampleDisplayColor(
        uv + texel * vec2(1.0, -1.0));
    vec3 southwest = sampleDisplayColor(
        uv + texel * vec2(-1.0, 1.0));
    vec3 southeast = sampleDisplayColor(
        uv + texel * vec2(1.0, 1.0));

    float centerLuma = luminance(center);
    float northwestLuma = luminance(northwest);
    float northeastLuma = luminance(northeast);
    float southwestLuma = luminance(southwest);
    float southeastLuma = luminance(southeast);
    float minimumLuma = min(
        centerLuma,
        min(min(northwestLuma, northeastLuma),
            min(southwestLuma, southeastLuma)));
    float maximumLuma = max(
        centerLuma,
        max(max(northwestLuma, northeastLuma),
            max(southwestLuma, southeastLuma)));
    if (maximumLuma - minimumLuma <
        max(0.05, maximumLuma * 0.15)) {
        outColor = vec4(center, 1.0);
        return;
    }

    vec2 edgeDirection = vec2(
        -((northwestLuma + northeastLuma) -
          (southwestLuma + southeastLuma)),
        (northwestLuma + southwestLuma) -
          (northeastLuma + southeastLuma));
    float directionReduction = max(
        (northwestLuma + northeastLuma +
         southwestLuma + southeastLuma) * 0.03125,
        1.0 / 128.0);
    float reciprocalMinimum = 1.0 /
        (min(abs(edgeDirection.x), abs(edgeDirection.y)) +
         directionReduction);
    edgeDirection = clamp(
        edgeDirection * reciprocalMinimum, vec2(-8.0), vec2(8.0)) * texel;

    vec3 blendA = 0.5 * (
        sampleDisplayColor(uv + edgeDirection * (1.0 / 3.0 - 0.5)) +
        sampleDisplayColor(uv + edgeDirection * (2.0 / 3.0 - 0.5)));
    vec3 blendB = blendA * 0.5 + 0.25 * (
        sampleDisplayColor(uv - edgeDirection * 0.5) +
        sampleDisplayColor(uv + edgeDirection * 0.5));
    float blendLuma = luminance(blendB);
    vec3 result = blendLuma < minimumLuma || blendLuma > maximumLuma
        ? blendA
        : blendB;
    outColor = vec4(result, 1.0);
}
