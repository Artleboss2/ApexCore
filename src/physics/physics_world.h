#pragma once

// Deterministic fixed-step rigid body world: box, sphere, capsule, static
// mesh and compound colliders, GJK/EPA contacts, sequential impulse solver,
// distance/hinge/slider/fixed constraints, grid/BVH broadphase, raycasts,
// triggers, a character controller and precomputed fracture (breakable bodies
// replaced by cooked dynamic pieces). Bodies, compound parts and constraints
// are visited in deterministic id/part order, so a run is reproducible for a
// fixed thread count.

#include <vector>

#include "physics/broadphase.h"
#include "physics/gjk.h"
#include "physics/physics_math.h"
#include "physics/shape.h"

namespace apex::physics {

using BodyId = u32;
inline constexpr BodyId kInvalidBody = 0xFFFFFFFFu;
// Common weights in kilograms: a wooden crate is 10 kg, a car is one tonne.
inline constexpr f32 kMassCrateKg = 10.0f;
inline constexpr f32 kMassCarKg = 1000.0f;
inline constexpr f32 kMassCharacterKg = 75.0f;
using ConstraintId = u32;
inline constexpr ConstraintId kInvalidConstraint = 0xFFFFFFFFu;

enum class BodyType : u32 {
    Static = 0,
    Dynamic = 1,
    Kinematic = 2,
};

struct BodyDesc {
    BodyType type = BodyType::Dynamic;
    Shape shape = Shape::box(Vec3(0.5f, 0.5f, 0.5f));
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    f32 mass = 0.0f; // weight in kg; 0 = derive from density and shape volume
    f32 density = 1.0f;
    f32 hardness = 1.0f; // surface hardness for deformation (1 = steel reference)
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
    f32 linearDamping = 0.0f;
    f32 angularDamping = 0.0f;
    f32 gravityScale = 1.0f;
    u32 layer = 1u;
    u32 mask = 0xFFFFFFFFu;
    bool trigger = false;
};

struct Body {
    BodyId id = kInvalidBody;
    BodyType type = BodyType::Dynamic;
    Shape shape;
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation{0.0f, 0.0f, 0.0f, 1.0f};
    Vec3 linearVelocity{0.0f, 0.0f, 0.0f};
    Vec3 angularVelocity{0.0f, 0.0f, 0.0f};
    Vec3 force{0.0f, 0.0f, 0.0f};
    f32 invMass = 0.0f;
    f32 hardness = 1.0f;
    Vec3 invInertiaLocal{0.0f, 0.0f, 0.0f};
    Mat3 invInertiaWorld{};
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
    f32 linearDamping = 0.0f;
    f32 angularDamping = 0.0f;
    f32 gravityScale = 1.0f;
    u32 layer = 1u;
    u32 mask = 0xFFFFFFFFu;
    bool trigger = false;
    bool alive = false;
    Aabb aabb{};

    // Weight in kg (0 for a static or kinematic body).
    [[nodiscard]] f32 mass() const noexcept { return invMass > 0.0f ? 1.0f / invMass : 0.0f; }
};

struct Contact {
    BodyId a = kInvalidBody;
    BodyId b = kInvalidBody;
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f}; // from a to b
    f32 penetration = 0.0f;
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
    f32 normalImpulse = 0.0f;
    f32 tangentImpulse = 0.0f;
};

enum class ConstraintType : u32 {
    Distance = 0,
    Hinge = 1,
    Slider = 2,
    Fixed = 3,
};

struct ConstraintDesc {
    ConstraintType type = ConstraintType::Distance;
    BodyId bodyA = kInvalidBody;
    BodyId bodyB = kInvalidBody;
    Vec3 localAnchorA{0.0f, 0.0f, 0.0f};
    Vec3 localAnchorB{0.0f, 0.0f, 0.0f};
    Vec3 localAxisA{0.0f, 1.0f, 0.0f};
    Vec3 localAxisB{0.0f, 1.0f, 0.0f};
    f32 restLength = 1.0f;
    f32 minLimit = -1.0e30f;
    f32 maxLimit = 1.0e30f;
};

struct Constraint {
    ConstraintDesc desc;
    Quat restRelativeRotation{0.0f, 0.0f, 0.0f, 1.0f};
    bool alive = false;
};

struct TriggerEvent {
    enum class Type : u32 {
        Enter = 0,
        Stay = 1,
        Exit = 2,
    };
    BodyId trigger = kInvalidBody;
    BodyId other = kInvalidBody;
    Type type = Type::Enter;
};

struct RaycastHit {
    BodyId body = kInvalidBody;
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 distance = 0.0f;
    f32 fraction = 0.0f;
};

using FractureTemplateId = u32;
inline constexpr FractureTemplateId kInvalidFractureTemplate = 0xFFFFFFFFu;

struct BreakableDesc {
    BodyDesc body;
    FractureTemplateId fractureTemplate = kInvalidFractureTemplate;
    f32 impulseThreshold = 1.0f; // breaks only when impulse magnitude is strictly greater
    f32 scatterScale = 0.25f;
    f32 spinScale = 0.5f;
    f32 inheritedVelocityScale = 1.0f;
};

struct BreakableInfo {
    BodyId body = kInvalidBody;
    FractureTemplateId fractureTemplate = kInvalidFractureTemplate;
    f32 impulseThreshold = 0.0f;
    bool broken = false;
    u32 pieceCount = 0;
};

struct PhysicsConfig {
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    u32 solverIterations = 8;
    u32 positionIterations = 2;
    u32 threadCount = 1;
    BroadphaseMode broadphase = BroadphaseMode::BVH;
    f32 cellSize = 2.0f;
    f32 contactSlop = 0.005f;
    f32 baumgarte = 0.2f;
    f32 restitutionThreshold = 1.0f;
    bool enableTriggers = true;
};

struct CharacterController;
class DeformationSystem;

class PhysicsWorld {
public:
    PhysicsWorld() = default;

    bool init(const PhysicsConfig &config = PhysicsConfig{}) noexcept;
    void clear() noexcept;
    // Preallocates bodies, contacts, triggers and broadphase scratch. Call at
    // setup (after init) so add/remove/step stay allocation-free up to capacity.
    void reserve(u32 bodyCapacity) noexcept;
    void setConfig(const PhysicsConfig &config) noexcept;
    [[nodiscard]] const PhysicsConfig &config() const noexcept { return config_; }
    void setGravity(Vec3 gravity) noexcept { config_.gravity = gravity; }
    [[nodiscard]] Vec3 gravity() const noexcept { return config_.gravity; }
    void setThreadCount(u32 count) noexcept;
    [[nodiscard]] u32 threadCount() const noexcept { return config_.threadCount; }
    void setBroadphaseMode(BroadphaseMode mode) noexcept;
    [[nodiscard]] BroadphaseMode broadphaseMode() const noexcept { return config_.broadphase; }

    BodyId addBody(const BodyDesc &desc) noexcept;
    void removeBody(BodyId id) noexcept;
    [[nodiscard]] Body *body(BodyId id) noexcept;
    [[nodiscard]] const Body *body(BodyId id) const noexcept;
    [[nodiscard]] u32 bodyCount() const noexcept { return aliveCount_; }
    [[nodiscard]] f32 bodyMass(BodyId id) const noexcept;
    bool setBodyMass(BodyId id, f32 massKg) noexcept;

    // Optional deformation sink: every solved step feeds its contacts to the
    // system, which records scratches, bumps and dents per body.
    void setDeformation(DeformationSystem *system) noexcept { deformation_ = system; }
    [[nodiscard]] DeformationSystem *deformation() const noexcept { return deformation_; }

    bool setBodyPosition(BodyId id, Vec3 position) noexcept;
    bool setBodyRotation(BodyId id, Quat rotation) noexcept;
    bool setBodyTransform(BodyId id, Vec3 position, Quat rotation) noexcept;
    bool setLinearVelocity(BodyId id, Vec3 velocity) noexcept;
    bool setAngularVelocity(BodyId id, Vec3 velocity) noexcept;
    void applyImpulse(BodyId id, Vec3 impulse, Vec3 worldPoint) noexcept;
    void applyForce(BodyId id, Vec3 force) noexcept;

    void step(f32 dt) noexcept;
    [[nodiscard]] const std::vector<Contact> &contacts() const noexcept { return contacts_; }
    [[nodiscard]] const std::vector<TriggerEvent> &triggerEvents() const noexcept
    {
        return triggerEvents_;
    }

    ConstraintId addConstraint(const ConstraintDesc &desc) noexcept;
    void removeConstraint(ConstraintId id) noexcept;
    [[nodiscard]] const Constraint *constraint(ConstraintId id) const noexcept;

    bool raycast(Vec3 origin, Vec3 direction, f32 maxDistance, RaycastHit &hit,
                 u32 layerMask = 0xFFFFFFFFu, BodyId ignore = kInvalidBody,
                 bool includeTriggers = false) noexcept;
    bool overlapSphere(Vec3 center, f32 radius, std::vector<BodyId> &out,
                       u32 layerMask = 0xFFFFFFFFu, bool includeTriggers = false) noexcept;
    bool overlapBox(Vec3 center, Vec3 halfExtents, Quat rotation, std::vector<BodyId> &out,
                    u32 layerMask = 0xFFFFFFFFu, bool includeTriggers = false) noexcept;

    // Read-only queries over alive static, non-trigger colliders only. They do
    // not allocate and visit bodies in id order; navigation uses them to build
    // its walkable grid without depending on dynamic bodies.
    bool raycastStatic(Vec3 origin, Vec3 direction, f32 maxDistance, RaycastHit &hit,
                       u32 layerMask = 0xFFFFFFFFu) const noexcept;
    bool overlapStatic(const Shape &shape, Vec3 position, Quat rotation,
                       u32 layerMask = 0xFFFFFFFFu) const noexcept;
    // Height queries over alive static heightfield colliders, in body id order.
    // Returns the highest surface height at (x, z).
    bool heightAt(f32 x, f32 z, f32 &height, Vec3 *normal = nullptr,
                  BodyId *body = nullptr) const noexcept;

    void moveCharacter(CharacterController &controller, Vec3 displacement) noexcept;

    // Precomputed fracture: templates hold cooked local pieces; a breakable
    // body references one template. An impulse above the threshold removes the
    // original body and spawns dynamic pieces inheriting its motion.
    FractureTemplateId addFractureTemplate(const FractureTemplate &tmpl) noexcept;
    [[nodiscard]] const FractureTemplate *fractureTemplate(FractureTemplateId id) const noexcept;
    BodyId addBreakable(const BreakableDesc &desc) noexcept;
    bool applyBreakableImpulse(BodyId id, Vec3 impulse, Vec3 worldPoint) noexcept;
    bool breakBreakable(BodyId id, Vec3 impulse, Vec3 worldPoint) noexcept;
    [[nodiscard]] bool isBreakable(BodyId id) const noexcept;
    [[nodiscard]] const BreakableInfo *breakableInfo(BodyId id) const noexcept;
    [[nodiscard]] u32 brokenPieceCount(BodyId id) const noexcept;
    [[nodiscard]] BodyId brokenPieceBody(BodyId id, u32 index) const noexcept;
    [[nodiscard]] u32 breakableCount() const noexcept;

private:
    void rebuildBroadphase() noexcept;
    void updateBodyDerived(Body &body) noexcept;
    void integrate(f32 dt) noexcept;
    void detectContacts() noexcept;
    void solveContacts() noexcept;
    void solveConstraintsVelocity() noexcept;
    void solveConstraintsPosition() noexcept;
    void updateTriggers() noexcept;
    bool shapeOverlap(const Body &a, const Body &b) noexcept;
    bool contactBetween(const Body &a, const Body &b, Contact &out) noexcept;
    void collectContacts(const Body &a, const Shape &shapeA, Vec3 posA, Quat rotA,
                         const Body &b, const Shape &shapeB, Vec3 posB, Quat rotB,
                         std::vector<Contact> &out) noexcept;
    bool contactWithMesh(const Body &meshBody, const Body &other, bool meshIsA,
                         std::vector<Contact> &out) noexcept;
    bool raycastBody(const Body &body, Vec3 origin, Vec3 direction, f32 maxDistance,
                     RaycastHit &hit) const noexcept;
    bool resolveCharacter(CharacterController &controller, Vec3 displacement) noexcept;
    bool overlapsStatic(const Shape &shape, Vec3 position, Quat rotation,
                        const Body *ignore = nullptr) noexcept;

    PhysicsConfig config_{};
    std::vector<Body> bodies_;
    std::vector<u32> freeIds_;
    std::vector<Constraint> constraints_;
    std::vector<u32> freeConstraintIds_;
    std::vector<Contact> contacts_;
    std::vector<TriggerEvent> triggerEvents_;
    std::vector<u64> activeTriggers_; // packed trigger/other pairs
    std::vector<BroadphaseProxy> proxiesScratch_;
    std::vector<BroadphasePair> pairsScratch_;
    std::vector<u64> triggerScratch_;
    std::vector<Contact> meshFoundScratch_;
    std::vector<FractureTemplate> fractureTemplates_;
    struct BreakableState {
        BreakableInfo info;
        f32 scatterScale = 0.25f;
        f32 spinScale = 0.5f;
        f32 inheritedVelocityScale = 1.0f;
        std::vector<BodyId> pieces;
    };
    std::vector<BreakableState> breakables_;
    Broadphase broadphase_;
    DeformationSystem *deformation_ = nullptr;
    bool broadphaseValid_ = false;
    u32 aliveCount_ = 0;
};

} // namespace apex::physics
