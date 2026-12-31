#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace rpge::render {

struct AdaptiveRenderQualityConfig {
    double targetGpuMilliseconds = 16.6;
    double decreaseThreshold = 1.08;
    double increaseThreshold = 0.78;
    std::uint32_t framesToDecrease = 8;
    std::uint32_t framesToIncrease = 120;
    std::uint32_t cooldownFrames = 24;
    std::uint32_t minimumLevel = 0;
    std::uint32_t maximumLevel = 2;
    double smoothing = 0.15;
};

struct AdaptiveRenderQualityDecision {
    bool changed = false;
    std::uint32_t level = 1;
    double smoothedGpuMilliseconds = 0.0;
};

// Hysteretic controller for discrete renderer quality levels.
// Level indices are deliberately renderer-agnostic: the renderer maps them
// to its supported internal-resolution scale table.
class AdaptiveRenderQualityController {
public:
    explicit AdaptiveRenderQualityController(
        AdaptiveRenderQualityConfig config = {})
        : config_(sanitize(config)) {
        reset(std::min(std::max(1u, config_.minimumLevel),
                       config_.maximumLevel));
    }

    void reset(std::uint32_t level) noexcept {
        level_ = std::min(std::max(level, config_.minimumLevel),
                          config_.maximumLevel);
        overBudgetFrames_ = 0;
        underBudgetFrames_ = 0;
        cooldownRemaining_ = 0;
        hasAverage_ = false;
        averageGpuMilliseconds_ = 0.0;
    }

    void setConfig(AdaptiveRenderQualityConfig config) noexcept {
        config_ = sanitize(config);
        reset(level_);
    }

    AdaptiveRenderQualityDecision observe(double gpuMilliseconds) noexcept {
        AdaptiveRenderQualityDecision result;
        result.level = level_;

        // Timestamp queries can be unavailable or return invalid values.
        if (!std::isfinite(gpuMilliseconds) || gpuMilliseconds <= 0.0)
            return result;

        if (!hasAverage_) {
            averageGpuMilliseconds_ = gpuMilliseconds;
            hasAverage_ = true;
        } else {
            averageGpuMilliseconds_ += config_.smoothing *
                (gpuMilliseconds - averageGpuMilliseconds_);
        }
        result.smoothedGpuMilliseconds = averageGpuMilliseconds_;

        if (cooldownRemaining_ > 0) {
            --cooldownRemaining_;
            overBudgetFrames_ = 0;
            underBudgetFrames_ = 0;
            return result;
        }

        const bool overBudget =
            averageGpuMilliseconds_ >
            config_.targetGpuMilliseconds * config_.decreaseThreshold;
        const bool hasHeadroom =
            averageGpuMilliseconds_ <
            config_.targetGpuMilliseconds * config_.increaseThreshold;

        if (overBudget) {
            ++overBudgetFrames_;
            underBudgetFrames_ = 0;
            if (overBudgetFrames_ >= config_.framesToDecrease &&
                level_ > config_.minimumLevel) {
                --level_;
                cooldownRemaining_ = config_.cooldownFrames;
                overBudgetFrames_ = 0;
                result.changed = true;
            }
        } else if (hasHeadroom) {
            ++underBudgetFrames_;
            overBudgetFrames_ = 0;
            if (underBudgetFrames_ >= config_.framesToIncrease &&
                level_ < config_.maximumLevel) {
                ++level_;
                cooldownRemaining_ = config_.cooldownFrames;
                underBudgetFrames_ = 0;
                result.changed = true;
            }
        } else {
            overBudgetFrames_ = 0;
            underBudgetFrames_ = 0;
        }

        result.level = level_;
        return result;
    }

    std::uint32_t level() const noexcept { return level_; }
    double smoothedGpuMilliseconds() const noexcept {
        return averageGpuMilliseconds_;
    }
    std::uint32_t cooldownRemaining() const noexcept {
        return cooldownRemaining_;
    }

private:
    static AdaptiveRenderQualityConfig sanitize(
        AdaptiveRenderQualityConfig config) noexcept {
        if (!std::isfinite(config.targetGpuMilliseconds) ||
            config.targetGpuMilliseconds <= 0.0)
            config.targetGpuMilliseconds = 16.6;
        if (!std::isfinite(config.decreaseThreshold) ||
            config.decreaseThreshold <= 1.0)
            config.decreaseThreshold = 1.08;
        if (!std::isfinite(config.increaseThreshold) ||
            config.increaseThreshold <= 0.0 ||
            config.increaseThreshold >= 1.0)
            config.increaseThreshold = 0.78;
        config.framesToDecrease = std::max(1u, config.framesToDecrease);
        config.framesToIncrease = std::max(1u, config.framesToIncrease);
        config.smoothing = std::isfinite(config.smoothing)
            ? std::clamp(config.smoothing, 0.01, 1.0) : 0.15;
        if (config.maximumLevel < config.minimumLevel)
            config.maximumLevel = config.minimumLevel;
        return config;
    }

    AdaptiveRenderQualityConfig config_;
    std::uint32_t level_ = 1;
    std::uint32_t overBudgetFrames_ = 0;
    std::uint32_t underBudgetFrames_ = 0;
    std::uint32_t cooldownRemaining_ = 0;
    bool hasAverage_ = false;
    double averageGpuMilliseconds_ = 0.0;
};

} // namespace rpge::render
