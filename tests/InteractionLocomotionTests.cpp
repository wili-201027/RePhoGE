#include "animation/ProceduralFootPlacement.h"
#include "physics/InteractionSystem.h"

#include <cassert>
#include <cmath>

int main() {
    ProceduralFootPlacement foot;
    foot.response = 100.0;
    const Vec3 hip(0.0, 1.6, 0.0);
    const Vec3 planned(0.2, 0.0, 0.4);
    const auto floorRay = [](const Vec3& origin, const Vec3& direction,
                             double distance, GroundHit& hit) {
        assert(direction.y == -1.0 && distance > 0.0);
        hit.position = Vec3(origin.x, -0.25, origin.z);
        hit.normal = Vec3(0.0, 1.0, 0.0);
        return true;
    };
    FootPlacement planted = foot.update(hip, planned, 0.1, floorRay);
    assert(planted.hasGround);
    assert(std::abs(planted.position.y - (-0.225)) < 1e-4);

    const auto noGround = [](const Vec3&, const Vec3&, double, GroundHit&) {
        return false;
    };
    FootPlacement unsupported = foot.update(hip, planned, 0.1, noGround);
    assert(!unsupported.hasGround);
    assert(std::abs(unsupported.position.y - planned.y) < 1e-4);

    InteractionTarget window;
    window.type = InteractableType::Window;
    window.state = InteractableState::Intact;
    window.breakImpulse = 500.0;
    const ActorImpact runJump{6.0, 75.0, 100.0};
    const InteractionResult broken = InteractionSystem::resolve(window, runJump);
    assert(broken.action == InteractionAction::Broken);
    assert(window.state == InteractableState::Broken);
    assert(broken.impactImpulse == 550.0);
    assert(broken.stability < 1.0 && broken.stability >= 0.5);

    InteractionTarget door;
    door.type = InteractableType::Door;
    door.locked = true;
    const InteractionResult blocked = InteractionSystem::resolve(door, runJump);
    assert(blocked.action == InteractionAction::Blocked);
    assert(door.state == InteractableState::Closed);
    assert(blocked.stability < 1.0);

    InteractionTarget weapon;
    weapon.type = InteractableType::Weapon;
    const InteractionResult equipped = InteractionSystem::resolve(weapon, ActorImpact{});
    assert(equipped.action == InteractionAction::Equipped);
    assert(weapon.state == InteractableState::Equipped);
}
