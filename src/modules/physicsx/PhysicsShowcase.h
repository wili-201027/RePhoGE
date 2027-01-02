#pragma once
// Escena de demostración de physicsx lista para el motor: una tela colgada con
// una esfera como obstáculo, un coche raycast que conduce en círculos y una caja
// que se fractura cada pocos segundos. Produce `mesh()` (RenderVertex, bit-compatible
// con el Vertex del renderer) que el renderer añade al mesh dinámico de la sala.
// Sin GLFW/Vulkan: probado en PhysicsShowcaseTests.
#include "modules/physicsx/RenderBridge.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace physicsx {

class PhysicsShowcase {
public:
    explicit PhysicsShowcase(
        const Vec3& anchor = Vec3(86.0, 0.0, -8.0),
        double groundY = 0.0,
        int room = 8,
        double vehicleOrbitRadius = 7.0)
        : anchor_(anchor), groundY_(groundY), room_(room),
          vehicleOrbitRadius_(std::max(1.0, vehicleOrbitRadius)),
          cloth_(14, 10, 0.12, Vec3(anchor.x - 0.8, groundY + 2.6, anchor.z)),
          car_(RaycastVehicle::makeCar()) {
        for (int x = 0; x < cloth_.width(); ++x) cloth_.pin(cloth_.index(x, 0));
        cloth_.hasFloor = true; cloth_.floorY = groundY + 0.02;
        cloth_.windDrag = 0.4; cloth_.wind = Vec3(1.5, 0.0, 0.8);
        cloth_.spheres.push_back({Vec3(anchor.x - 0.2, groundY + 1.3, anchor.z + 0.55), 0.45});
        car_.position = Vec3(
            anchor.x + std::min(4.0, vehicleOrbitRadius_ * 0.75),
            groundY + 0.8, anchor.z);
        car_.orientation = Quat();
        previousCloth_ = cloth_.positions();
        previousCar_ = {car_.position, car_.orientation};
        shatter();
        rebuild();
    }

    void step(double dt) {
        dt = std::min(std::max(dt, 0.0), 0.05);
        time_ += dt;
        previousCloth_ = cloth_.positions();
        cloth_.wind.x = 1.5 + std::sin(time_ * 0.7);
        cloth_.step(dt, 3, 4);

        previousCar_ = {car_.position, car_.orientation};
        VehicleInput in;
        in.throttle = car_.forwardSpeed() < 3.5 ? 0.6 : 0.0;
        {   // Piloto automático: orbita el ancla a ~7 m (positivo = giro a la izquierda).
            const Vec3 fwd = car_.orientation.forward();
            double rx = car_.position.x - anchor_.x, rz = car_.position.z - anchor_.z;
            const double dist = std::max(std::hypot(rx, rz), 1e-3);
            rx /= dist; rz /= dist;
            const double pull = std::max(
                -1.0, std::min(1.0,
                    (dist - vehicleOrbitRadius_) * 0.35));
            double dx = rz - pull * rx, dz = -rx - pull * rz;       // tangente (sentido -z desde +x) menos atracción radial
            const double dl = std::max(std::hypot(dx, dz), 1e-6);
            dx /= dl; dz /= dl;
            const double fl = std::max(std::hypot(fwd.x, fwd.z), 1e-6);
            const double sinErr = (dx * fwd.z - dz * fwd.x) / fl;     // componente sobre la izquierda del coche
            in.steer = std::max(-1.0, std::min(1.0, 2.0 * sinErr));
        }
        const double g = groundY_;
        car_.step(dt, in, [g](const Vec3& o, const Vec3& d, double maxDist, double& dist, Vec3& n) {
            if (d.y >= -1e-6) return false;
            const double t = (g - o.y) / d.y;
            if (t < 0.0 || t > maxDist) return false;
            dist = t; n = Vec3(0, 1, 0); return true;
        });

        previousShards_ = shards_;
        for (Shard& s : shards_) {
            s.velocity.y -= 9.81 * dt;
            s.offset = qmath::add(s.offset, qmath::scale(s.velocity, dt));
            const double bottom = s.lowest + s.offset.y;
            if (bottom < groundY_) {
                s.offset.y += groundY_ - bottom;
                s.velocity.y = -s.velocity.y * 0.25;
                s.velocity.x *= 0.85; s.velocity.z *= 0.85;
            }
        }
        shardTimer_ += dt;
        if (shardTimer_ > 6.0) { shardTimer_ = 0.0; shatter(); }
        rebuild();
    }

    const std::vector<RenderVertex>& mesh() const { return mesh_; }
    const Vec3& anchor() const { return anchor_; }
    int room() const { return room_; }
    const Cloth& cloth() const { return cloth_; }
    const RaycastVehicle& car() const { return car_; }
    std::size_t shardCount() const { return shards_.size(); }

private:
    struct Shard {
        std::vector<Vec3> vertices; Vec3 offset, velocity; double lowest = 0.0;
    };

    void shatter() {
        FractureParams fp;
        fp.pieces = 10; fp.seed = 1u + static_cast<std::uint32_t>(time_ * 100.0); fp.impactImpulse = 160.0;
        const Vec3 center(anchor_.x + 2.0, groundY_ + 1.6, anchor_.z - 1.5), half(0.45, 0.45, 0.45);
        fp.impactPoint = Vec3(center.x + 0.4, center.y + 0.3, center.z);
        shards_.clear();
        for (const Fragment& f : fractureBox(center, half, fp)) {
            Shard s; s.vertices = f.vertices; s.velocity = f.velocity; s.offset = Vec3(0, 0, 0);
            s.lowest = 1e30;
            for (const Vec3& v : s.vertices) s.lowest = std::min(s.lowest, v.y);
            shards_.push_back(std::move(s));
        }
        previousShards_ = shards_;
    }

    void rebuild() {
        mesh_.clear();
        RenderMaterial cloth; cloth.color = {0.75f, 0.15f, 0.2f}; cloth.roughness = 0.85f; cloth.room = room_;
        RenderMaterial body; body.color = {0.15f, 0.35f, 0.8f}; body.roughness = 0.35f; body.metallic = 0.6f; body.room = room_;
        RenderMaterial wheel; wheel.color = {0.05f, 0.05f, 0.05f}; wheel.roughness = 0.9f; wheel.room = room_;
        RenderMaterial rock; rock.color = {0.55f, 0.5f, 0.45f}; rock.roughness = 0.8f; rock.room = room_;
        appendCloth(mesh_, cloth_, previousCloth_, cloth);
        appendVehicle(mesh_, car_, previousCar_, body, wheel);
        for (std::size_t i = 0; i < shards_.size(); ++i)
            appendConvexHull(mesh_, shards_[i].vertices, shards_[i].offset,
                             i < previousShards_.size() ? previousShards_[i].offset : shards_[i].offset, rock);
    }

    Vec3 anchor_;
    double groundY_;
    int room_;
    double vehicleOrbitRadius_ = 7.0;
    double time_ = 0.0, shardTimer_ = 0.0;
    Cloth cloth_;
    RaycastVehicle car_;
    std::vector<Vec3> previousCloth_;
    VehicleSnapshot previousCar_;
    std::vector<Shard> shards_, previousShards_;
    std::vector<RenderVertex> mesh_;
};

}  // namespace physicsx