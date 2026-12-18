#pragma once

// Realistic impact deformation: scratches, bumps and dents computed from the
// kinetic energy of a collision and the hardness of the surface. The system is
// deterministic, stores a bounded list of marks per body and can be attached to
// a PhysicsWorld so every solved contact feeds it. The same model is exposed to
// Python scripts as `from Renderbud import deformation`.

#include <vector>

#include "physics/physics_world.h"

namespace apex::physics {

enum class DeformationType : u32 {
    Scratch = 0,
    Bump = 1,
    Dent = 2,
};

struct SurfaceMaterial {
    f32 hardness = 1.0f; // 1 = steel reference, 0.5 = soft wood, 4 = hardened plate
};

struct DeformationImpact {
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 direction{1.0f, 0.0f, 0.0f};
    f32 speed = 0.0f; // impact speed along the normal, m/s
    f32 mass = 1.0f;  // mass of the striking body, kg
    f32 radius = 0.10f; // contact radius, m
};

struct DeformationMark {
    DeformationType type = DeformationType::Scratch;
    Vec3 point{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 direction{1.0f, 0.0f, 0.0f};
    f32 depth = 0.0f;    // metres
    f32 radius = 0.0f;   // metres
    f32 severity = 0.0f; // 0..1
};

struct DeformationResult {
    bool deformed = false;
    DeformationType type = DeformationType::Scratch;
    f32 depth = 0.0f;
    f32 radius = 0.0f;
    f32 severity = 0.0f;
    f32 energy = 0.0f; // joules
};

struct DeformationConfig {
    // Below this impact speed nothing is marked, even for a heavy body.
    f32 scratchSpeed = 0.8f;
    // Kinetic energy thresholds after dividing by surface hardness, in joules.
    f32 bumpEnergy = 8.0f;
    f32 dentEnergy = 80.0f;
    f32 maxDepth = 0.05f;
    f32 scratchDepth = 0.002f;
    u32 maxMarksPerBody = 64u;
};

[[nodiscard]] f32 impactEnergy(f32 mass, f32 speed) noexcept;

// Pure impact rule: speed picks whether the hit marks at all, then the energy
// divided by surface hardness picks a scratch, a bump or a dent. Heavy bodies
// and soft surfaces deform more; hardened plate resists.
[[nodiscard]] DeformationResult evaluateImpact(const DeformationImpact &impact,
                                              const SurfaceMaterial &surface,
                                              const DeformationConfig &config = DeformationConfig{}) noexcept;

class DeformationSystem {
public:
    void init(const DeformationConfig &config = DeformationConfig{}) noexcept;
    void clear() noexcept;
    [[nodiscard]] const DeformationConfig &config() const noexcept { return config_; }

    // Records one impact on a body and returns what was created.
    DeformationResult apply(BodyId body, const DeformationImpact &impact,
                            const SurfaceMaterial &surface = SurfaceMaterial{});

    // Feeds every solved contact of a step. The impact speed is derived from
    // the normal impulse and the inverse masses, so resting contacts (about
    // g*dt) stay below scratchSpeed and do not deform anything.
    void processContacts(const PhysicsWorld &world, const std::vector<Contact> &contacts);

    // Bodies that currently carry at least one mark, in creation order.
    [[nodiscard]] u32 bodyCount() const noexcept
    {
        return static_cast<u32>(bodies_.size());
    }
    [[nodiscard]] BodyId bodyAt(u32 index) const noexcept
    {
        return index < bodies_.size() ? bodies_[index].body : kInvalidBody;
    }
    [[nodiscard]] const std::vector<DeformationMark> *marks(BodyId body) const noexcept;
    [[nodiscard]] u32 markCount(BodyId body) const noexcept;
    [[nodiscard]] f32 damage(BodyId body) const noexcept;
    void removeBody(BodyId body) noexcept;

private:
    struct BodyDeformations {
        BodyId body = kInvalidBody;
        f32 damage = 0.0f;
        std::vector<DeformationMark> marks;
    };

    BodyDeformations *find(BodyId body) noexcept;
    const BodyDeformations *find(BodyId body) const noexcept;

    DeformationConfig config_{};
    std::vector<BodyDeformations> bodies_;
};

} // namespace apex::physics
