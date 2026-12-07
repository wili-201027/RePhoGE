#include "modules/physicsx/Constraints.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace physicsx {
using namespace qmath;

namespace {
const double kInf = std::numeric_limits<double>::infinity();
Vec3 perpendicular(const Vec3& n) {
    const Vec3 a = std::abs(n.x) < 0.9 ? Vec3(1, 0, 0) : Vec3(0, 1, 0);
    return normalize(cross(n, a));
}
}  // namespace

Vec3 Constraint::offset(const RigidBody* b, const Vec3& local) const {
    return b ? b->orientation.rotate(local) : Vec3();
}
Vec3 Constraint::localToWorld(const RigidBody* b, const Vec3& local) const {
    return b ? add(b->pos, b->orientation.rotate(local)) : local;
}
Vec3 Constraint::velocityAt(const RigidBody* b, const Vec3& r) {
    return b ? add(b->vel, cross(b->angularVelocity, r)) : Vec3();
}
void Constraint::applyLinear(RigidBody* b, const Vec3& p, const Vec3& r, double s) {
    if (!b || b->mass <= 0.0) return;
    const double im = invMassOf(b), ii = invInertiaOf(b);
    b->vel = add(b->vel, scale(p, s * im));
    b->angularVelocity = add(b->angularVelocity, scale(cross(r, p), s * ii));
}
void Constraint::applyAngular(RigidBody* b, const Vec3& l, double s) {
    if (!b || b->mass <= 0.0) return;
    b->angularVelocity = add(b->angularVelocity, scale(l, s * invInertiaOf(b)));
}

double Constraint::solveLinearRow(const Vec3& n, const Vec3& ra, const Vec3& rb, double bias,
                                  double gamma, double& acc, double lo, double hi) {
    const double cdot = dot(n, sub(velocityAt(bodyB, rb), velocityAt(bodyA, ra)));
    const Vec3 rxa = cross(ra, n), rxb = cross(rb, n);
    const double k = invMassOf(bodyA) + invMassOf(bodyB) +
        invInertiaOf(bodyA) * dot(rxa, rxa) + invInertiaOf(bodyB) * dot(rxb, rxb);
    const double denom = k + gamma;
    if (denom < 1e-12) return 0.0;
    double lambda = -(cdot + bias + gamma * acc) / denom;
    const double old = acc;
    acc = std::min(hi, std::max(lo, old + lambda));
    lambda = acc - old;
    const Vec3 p = scale(n, lambda);
    applyLinear(bodyB, p, rb, +1.0);
    applyLinear(bodyA, p, ra, -1.0);
    return lambda;
}

double Constraint::solveAngularRow(const Vec3& axis, double target, double& acc, double lo,
                                   double hi) {
    const double wa = bodyA ? dot(bodyA->angularVelocity, axis) : 0.0;
    const double wb = bodyB ? dot(bodyB->angularVelocity, axis) : 0.0;
    const double k = invInertiaOf(bodyA) + invInertiaOf(bodyB);
    if (k < 1e-12) return 0.0;
    double lambda = (target - (wb - wa)) / k;
    const double old = acc;
    acc = std::min(hi, std::max(lo, old + lambda));
    lambda = acc - old;
    applyAngular(bodyB, scale(axis, lambda), +1.0);
    applyAngular(bodyA, scale(axis, lambda), -1.0);
    return lambda;
}

// ---------------------------------------------------------------- Distance
DistanceJoint::DistanceJoint(RigidBody* a, RigidBody* b, const Vec3& wa, const Vec3& wb,
                             double rest) {
    bodyA = a; bodyB = b;
    la_ = a ? a->orientation.conjugate().rotate(sub(wa, a->pos)) : wa;
    lb_ = b ? b->orientation.conjugate().rotate(sub(wb, b->pos)) : wb;
    restLength = rest >= 0.0 ? rest : length(sub(wb, wa));
}
double DistanceJoint::currentLength() const {
    return length(sub(localToWorld(bodyB, lb_), localToWorld(bodyA, la_)));
}
void DistanceJoint::prepare(double dt) {
    dt_ = dt;
    ra_ = offset(bodyA, la_); rb_ = offset(bodyB, lb_);
    const Vec3 d = sub(localToWorld(bodyB, lb_), localToWorld(bodyA, la_));
    const double len = length(d);
    n_ = len > 1e-9 ? scale(d, 1.0 / len) : Vec3(0, 1, 0);
    error_ = len - restLength;
    if (stiffness > 0.0) {
        gamma_ = 1.0 / (dt * (damping + dt * stiffness));
        bias_ = error_ * dt * stiffness * gamma_;
    } else {
        gamma_ = 0.0;
        bias_ = baumgarte / dt * error_;
    }
    impulse_ *= warmStarting;
    const Vec3 p = scale(n_, impulse_);
    applyLinear(bodyB, p, rb_, +1.0);
    applyLinear(bodyA, p, ra_, -1.0);
}
void DistanceJoint::solve() { solveLinearRow(n_, ra_, rb_, bias_, gamma_, impulse_, -kInf, kInf); }

// -------------------------------------------------------------- BallSocket
BallSocketJoint::BallSocketJoint(RigidBody* a, RigidBody* b, const Vec3& w) {
    bodyA = a; bodyB = b;
    la_ = a ? a->orientation.conjugate().rotate(sub(w, a->pos)) : w;
    lb_ = b ? b->orientation.conjugate().rotate(sub(w, b->pos)) : w;
}
double BallSocketJoint::separation() const {
    return length(sub(localToWorld(bodyB, lb_), localToWorld(bodyA, la_)));
}
void BallSocketJoint::prepare(double dt) {
    dt_ = dt;
    ra_ = offset(bodyA, la_); rb_ = offset(bodyB, lb_);
    err_ = sub(localToWorld(bodyB, lb_), localToWorld(bodyA, la_));
    const Vec3 axes[3] = {Vec3(1, 0, 0), Vec3(0, 1, 0), Vec3(0, 0, 1)};
    for (int i = 0; i < 3; ++i) {
        acc_[i] *= warmStarting;
        const Vec3 p = scale(axes[i], acc_[i]);
        applyLinear(bodyB, p, rb_, +1.0);
        applyLinear(bodyA, p, ra_, -1.0);
    }
}
void BallSocketJoint::solve() {
    const double e[3] = {err_.x, err_.y, err_.z};
    const Vec3 axes[3] = {Vec3(1, 0, 0), Vec3(0, 1, 0), Vec3(0, 0, 1)};
    for (int i = 0; i < 3; ++i)
        solveLinearRow(axes[i], ra_, rb_, baumgarte / dt_ * e[i], 0.0, acc_[i], -kInf, kInf);
}

// ------------------------------------------------------------------- Hinge
HingeJoint::HingeJoint(RigidBody* a, RigidBody* b, const Vec3& w, const Vec3& axis) {
    bodyA = a; bodyB = b;
    const Vec3 ax = normalize(axis);
    const Vec3 ref = perpendicular(ax);
    const Quat ia = a ? a->orientation.conjugate() : Quat();
    const Quat ib = b ? b->orientation.conjugate() : Quat();
    la_ = a ? ia.rotate(sub(w, a->pos)) : w;
    lb_ = b ? ib.rotate(sub(w, b->pos)) : w;
    axisLa_ = ia.rotate(ax); axisLb_ = ib.rotate(ax);
    refLa_ = ia.rotate(ref); refLb_ = ib.rotate(ref);
}
double HingeJoint::angle() const {
    const Quat qa = bodyA ? bodyA->orientation : Quat();
    const Quat qb = bodyB ? bodyB->orientation : Quat();
    const Vec3 ax = qa.rotate(axisLa_);
    const Vec3 ra = qa.rotate(refLa_), rb = qb.rotate(refLb_);
    return std::atan2(dot(ax, cross(ra, rb)), dot(ra, rb));
}
void HingeJoint::prepare(double dt) {
    dt_ = dt;
    const Quat qa = bodyA ? bodyA->orientation : Quat();
    const Quat qb = bodyB ? bodyB->orientation : Quat();
    ra_ = offset(bodyA, la_); rb_ = offset(bodyB, lb_);
    err_ = sub(localToWorld(bodyB, lb_), localToWorld(bodyA, la_));
    axisW_ = qa.rotate(axisLa_);
    const Vec3 axisB = qb.rotate(axisLb_);
    t1_ = perpendicular(axisW_);
    t2_ = cross(axisW_, t1_);
    angErr_ = cross(axisB, axisW_);  // giro que B necesita para alinear su eje con el de A

    limitState_ = 0;
    if (useLimits) {
        const double a = angle();
        if (a < lowerAngle) { limitState_ = -1; limitC_ = a - lowerAngle; }
        else if (a > upperAngle) { limitState_ = +1; limitC_ = a - upperAngle; }
    }
    if (limitState_ == 0) accLimit_ = 0.0;

    const Vec3 axes[3] = {Vec3(1, 0, 0), Vec3(0, 1, 0), Vec3(0, 0, 1)};
    for (int i = 0; i < 3; ++i) {
        acc_[i] *= warmStarting;
        const Vec3 p = scale(axes[i], acc_[i]);
        applyLinear(bodyB, p, rb_, +1.0);
        applyLinear(bodyA, p, ra_, -1.0);
    }
    const Vec3 ts[2] = {t1_, t2_};
    for (int i = 0; i < 2; ++i) {
        accAng_[i] *= warmStarting;
        applyAngular(bodyB, scale(ts[i], accAng_[i]), +1.0);
        applyAngular(bodyA, scale(ts[i], accAng_[i]), -1.0);
    }
    accLimit_ *= warmStarting;
    if (limitState_ != 0) {
        applyAngular(bodyB, scale(axisW_, accLimit_), +1.0);
        applyAngular(bodyA, scale(axisW_, accLimit_), -1.0);
    }
}
void HingeJoint::solve() {
    const double e[3] = {err_.x, err_.y, err_.z};
    const Vec3 axes[3] = {Vec3(1, 0, 0), Vec3(0, 1, 0), Vec3(0, 0, 1)};
    for (int i = 0; i < 3; ++i)
        solveLinearRow(axes[i], ra_, rb_, baumgarte / dt_ * e[i], 0.0, acc_[i], -kInf, kInf);
    const Vec3 ts[2] = {t1_, t2_};
    for (int i = 0; i < 2; ++i)
        solveAngularRow(ts[i], baumgarte / dt_ * dot(angErr_, ts[i]), accAng_[i], -kInf, kInf);
    if (limitState_ != 0) {
        const double target = -baumgarte / dt_ * limitC_;
        if (limitState_ < 0) solveAngularRow(axisW_, target, accLimit_, 0.0, kInf);
        else solveAngularRow(axisW_, target, accLimit_, -kInf, 0.0);
    }
}

void ConstraintSolver::solve(double dt, int iterations) {
    for (auto& c : constraints_) if (c->enabled) c->prepare(dt);
    for (int it = 0; it < iterations; ++it)
        for (auto& c : constraints_) if (c->enabled) c->solve();
}

}  // namespace physicsx
