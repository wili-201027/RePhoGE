#pragma once

#include <algorithm>

enum class InteractableType { Generic, Weapon, Door, Window };
enum class InteractableState { Closed, Open, Intact, Broken, Equipped };
enum class InteractionAction { None, Opened, Broken, Equipped, Blocked };

struct InteractionTarget {
    InteractableType type = InteractableType::Generic;
    InteractableState state = InteractableState::Closed;
    bool locked = false;
    bool breakable = true;
    bool openable = true;
    double breakImpulse = 420.0;
};

struct ActorImpact {
    double speed = 0.0;
    double mass = 75.0;
    double jumpImpulse = 0.0;
};

struct InteractionResult {
    InteractionAction action = InteractionAction::None;
    double impactImpulse = 0.0;
    double stability = 1.0;
};

class InteractionSystem {
public:
    static InteractionResult resolve(InteractionTarget& target, const ActorImpact& actor) {
        if (target.type == InteractableType::Weapon) {
            if (target.state == InteractableState::Equipped)
                return {};
            target.state = InteractableState::Equipped;
            return {InteractionAction::Equipped, 0.0, 1.0};
        }

        if (target.type == InteractableType::Door) {
            if (target.state == InteractableState::Open) return {};
            if (target.locked || !target.openable) {
                return {InteractionAction::Blocked, impact(actor), stabilityAfterImpact(actor, 500.0)};
            }
            target.state = InteractableState::Open;
            return {InteractionAction::Opened, 0.0, 1.0};
        }

        if (target.type == InteractableType::Window) {
            if (target.state == InteractableState::Broken) return {};
            const double force = impact(actor);
            const double threshold = std::max(target.breakImpulse, 1.0);
            if (target.breakable && force >= threshold) {
                target.state = InteractableState::Broken;
                const double excess = std::min(1.0, (force - threshold) / threshold);
                return {InteractionAction::Broken, force, 1.0 - 0.5 * excess};
            }
            if (target.openable) {
                target.state = InteractableState::Open;
                return {InteractionAction::Opened, force, stabilityAfterImpact(actor, threshold)};
            }
            return {InteractionAction::Blocked, force, stabilityAfterImpact(actor, threshold)};
        }

        return {};
    }

private:
    static double impact(const ActorImpact& actor) {
        return std::max(0.0, actor.mass) * std::max(0.0, actor.speed) +
            std::max(0.0, actor.jumpImpulse);
    }

    static double stabilityAfterImpact(const ActorImpact& actor, double threshold) {
        const double ratio = impact(actor) / std::max(threshold, 1.0);
        return std::max(0.0, 1.0 - 0.5 * ratio);
    }
};
