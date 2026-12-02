#pragma once

#include "math/Quat.h"
#include "physics/Vec3.h"

#include <cmath>
#include <utility>
#include <algorithm>

struct CameraFrame {
    Vec3 forward;
    Vec3 right;
    Vec3 up;
};

struct Jitter2D {
    float x;
    float y;
};

struct CameraBasis {
    double forwardX;
    double forwardZ;
    double rightX;
    double rightZ;
};

inline Vec3 cameraNormalize(const Vec3& value) {
    const double length = std::sqrt(
        value.x * value.x + value.y * value.y + value.z * value.z);
    if (length < 1e-8) return Vec3(0.0, 1.0, 0.0);
    return Vec3(value.x / length, value.y / length, value.z / length);
}

inline Vec3 cameraCross(const Vec3& a, const Vec3& b) {
    return Vec3(
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x);
}

inline double cameraDot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Jitter2D getR2Jitter(uint32_t frameIndex) {
    // Constantes derivadas del número plástico (phi_2)
    constexpr float a1 = 0.7548776662466927f;
    constexpr float a2 = 0.5698402909980532f;

    // Desplazamiento en rango [-0.5, +0.5] píxeles
    float jx = std::fmod(0.5f + a1 * static_cast<float>(frameIndex), 1.0f) - 0.5f;
    float jy = std::fmod(0.5f + a2 * static_cast<float>(frameIndex), 1.0f) - 0.5f;

    return { jx, jy };
}

// renderWidth = 2564, renderHeight = 1444
inline void applyJitterAndOverscan(float* projMatrix16, uint32_t frameIndex, int renderWidth, int renderHeight) {
    Jitter2D jitter = getR2Jitter(frameIndex);

    // En matrices column-major (Vulkan/OpenGL), [2][0] es el índice 8 y [2][1] es el índice 9
    projMatrix16[8] += (2.0f * jitter.x) / static_cast<float>(renderWidth);
    projMatrix16[9] += (2.0f * jitter.y) / static_cast<float>(renderHeight);
}

// Orientation of a camera looking along the reference forward direction of the
// given world-up axis (yaw = 0, pitch = 0).
inline Quat cameraReferenceRotation(const Vec3& upValue) {
    const Vec3 worldUp = cameraNormalize(upValue);
    Vec3 referenceForward(
        worldUp.x * worldUp.z,
        worldUp.y * worldUp.z,
        worldUp.z * worldUp.z - 1.0);
    if (cameraDot(referenceForward, referenceForward) < 1e-8) {
        referenceForward = Vec3(
            1.0 - worldUp.x * worldUp.x,
            -worldUp.x * worldUp.y,
            -worldUp.x * worldUp.z);
    }
    referenceForward = cameraNormalize(referenceForward);
    const Vec3 referenceRight = cameraNormalize(
        cameraCross(referenceForward, worldUp));
    return Quat::fromBasis(
        referenceRight, worldUp, qmath::scale(referenceForward, -1.0));
}

// Quaternion camera orientation: yaw about world-up, then pitch about the
// yawed right axis. No gimbal lock, no per-frame trigonometric basis rebuild.
inline Quat cameraOrientation(double yaw, double pitch, const Vec3& upValue) {
    const Vec3 worldUp = cameraNormalize(upValue);
    const Quat reference = cameraReferenceRotation(worldUp);
    const Quat yawRotation = Quat::fromAxisAngle(worldUp, yaw);
    const Vec3 yawedRight = yawRotation.rotate(reference.right());
    const Quat pitchRotation = Quat::fromAxisAngle(yawedRight, pitch);
    return (pitchRotation * yawRotation * reference).normalized();
}

inline CameraFrame cameraFrameFromRotation(const Quat& rotation) {
    return {
        cameraNormalize(rotation.forward()),
        cameraNormalize(rotation.right()),
        cameraNormalize(rotation.up())};
}

inline CameraFrame cameraFrame(double yaw, double pitch, const Vec3& upValue) {
    return cameraFrameFromRotation(cameraOrientation(yaw, pitch, upValue));
}

// Applies a mouse-look increment to a quaternion orientation. Yaw turns about
// world-up, pitch about the camera's own right axis; total pitch is clamped.
inline Quat cameraApplyLook(
    const Quat& rotation,
    const Vec3& upValue,
    double yawDelta,
    double pitchDelta,
    double maxPitch = 1.45) {
    const Vec3 worldUp = cameraNormalize(upValue);
    const Vec3 forward = rotation.forward();
    const double currentPitch = std::asin(std::max(
        -1.0, std::min(1.0, cameraDot(forward, worldUp))));
    const double targetPitch = std::max(
        -maxPitch, std::min(maxPitch, currentPitch + pitchDelta));
    const Quat yawed =
        (Quat::fromAxisAngle(worldUp, yawDelta) * rotation).normalized();
    return (Quat::fromAxisAngle(yawed.right(), targetPitch - currentPitch) *
            yawed).normalized();
}

inline std::pair<double, double> cameraAnglesFromForward(
    const Vec3& forwardValue,
    const Vec3& upValue) {
    const Vec3 up = cameraNormalize(upValue);
    const Vec3 forward = cameraNormalize(forwardValue);
    const CameraFrame reference = cameraFrame(0.0, 0.0, up);
    const Vec3 horizontal = cameraNormalize(Vec3(
        forward.x - up.x * cameraDot(forward, up),
        forward.y - up.y * cameraDot(forward, up),
        forward.z - up.z * cameraDot(forward, up)));
    const double yaw = std::atan2(
        -cameraDot(horizontal, reference.right),
        cameraDot(horizontal, reference.forward));
    const double pitch = std::asin(std::max(
        -1.0, std::min(1.0, cameraDot(forward, up))));
    return {yaw, pitch};
}

inline CameraBasis cameraBasis(double yaw) {
    return {
        -std::sin(yaw),
        -std::cos(yaw),
        std::cos(yaw),
        -std::sin(yaw)
    };
}

inline double applyMouseYawDelta(
    double yaw,
    double deltaX,
    double sensitivity = 0.0025) {
    return yaw - deltaX * sensitivity;
}
