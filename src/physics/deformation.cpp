#include "physics/deformation.h"

#include <cmath>
#include <cstddef>

namespace apex::physics {

namespace {

Vec3 normalizeOr(Vec3 v, Vec3 fallback) noexcept
{
    const f32 lenSq = dot(v, v);
    if (lenSq <= 1.0e-12f) {
        return fallback;
    }
    return v * (1.0f / std::sqrt(lenSq));
}

} // namespace

f32 impactEnergy(f32 mass, f32 speed) noexcept
{
    if (mass <= 0.0f || speed <= 0.0f) {
        return 0.0f;
    }
    return 0.5f * mass * speed * speed;
}

DeformationResult evaluateImpact(const DeformationImpact &impact,
                                 const SurfaceMaterial &surface,
                                 const DeformationConfig &config) noexcept
{
    DeformationResult result;
    if (impact.speed <= 0.0f || impact.mass <= 0.0f) {
        return result;
    }
    result.energy = impactEnergy(impact.mass, impact.speed);
    if (impact.speed < config.scratchSpeed || result.energy <= 0.0f) {
        return result;
    }
    const f32 hardness = clampf(surface.hardness, 0.05f, 100.0f);
    const f32 effective = result.energy / hardness;
    const f32 contactRadius = impact.radius > 0.0f ? impact.radius : 0.10f;

    if (effective >= config.dentEnergy) {
        // Deep plastic dent: severity grows with the excess energy and saturates.
        const f32 excess = (effective - config.dentEnergy) / config.dentEnergy;
        result.type = DeformationType::Dent;
        result.severity = clampf(0.30f + 0.35f * excess, 0.30f, 1.0f);
        result.depth = config.maxDepth * result.severity;
        result.radius = contactRadius * (0.75f + 0.55f * result.severity);
        result.deformed = true;
        return result;
    }
    if (effective >= config.bumpEnergy) {
        // Raised bump around the impact: shallower than a dent, wider lip.
        const f32 span = config.dentEnergy - config.bumpEnergy;
        const f32 t = span > 1.0e-6f ? (effective - config.bumpEnergy) / span : 1.0f;
        result.type = DeformationType::Bump;
        result.severity = clampf(0.15f + 0.75f * t, 0.15f, 0.90f);
        result.depth = config.maxDepth * 0.45f * result.severity;
        result.radius = contactRadius * (0.55f + 0.55f * result.severity);
        result.deformed = true;
        return result;
    }
    // Light grazing hit: thin scratch whose depth follows the energy ratio.
    const f32 t = config.bumpEnergy > 1.0e-6f ? effective / config.bumpEnergy : 1.0f;
    result.type = DeformationType::Scratch;
    result.severity = clampf(t, 0.05f, 1.0f);
    result.depth = config.scratchDepth * result.severity;
    result.radius = contactRadius * (0.18f + 0.20f * result.severity);
    result.deformed = true;
    return result;
}

void DeformationSystem::init(const DeformationConfig &config) noexcept
{
    config_ = config;
    bodies_.clear();
}

void DeformationSystem::clear() noexcept
{
    bodies_.clear();
}

DeformationSystem::BodyDeformations *DeformationSystem::find(BodyId body) noexcept
{
    for (BodyDeformations &entry : bodies_) {
        if (entry.body == body) {
            return &entry;
        }
    }
    return nullptr;
}

const DeformationSystem::BodyDeformations *DeformationSystem::find(BodyId body) const noexcept
{
    for (const BodyDeformations &entry : bodies_) {
        if (entry.body == body) {
            return &entry;
        }
    }
    return nullptr;
}

DeformationResult DeformationSystem::apply(BodyId body, const DeformationImpact &impact,
                                           const SurfaceMaterial &surface)
{
    DeformationResult result = evaluateImpact(impact, surface, config_);
    if (!result.deformed || body == kInvalidBody) {
        return result;
    }
    BodyDeformations *entry = find(body);
    if (entry == nullptr) {
        bodies_.push_back(BodyDeformations{});
        entry = &bodies_.back();
        entry->body = body;
    }
    DeformationMark mark;
    mark.type = result.type;
    mark.point = impact.point;
    mark.normal = normalizeOr(impact.normal, Vec3(0.0f, 1.0f, 0.0f));
    mark.direction = normalizeOr(impact.direction, Vec3(1.0f, 0.0f, 0.0f));
    mark.depth = result.depth;
    mark.radius = result.radius;
    mark.severity = result.severity;
    if (entry->marks.size() < config_.maxMarksPerBody) {
        entry->marks.push_back(mark);
    } else if (config_.maxMarksPerBody > 0u) {
        // Full list: keep the strongest marks and replace the weakest one.
        usize weakest = 0u;
        for (usize i = 1u; i < entry->marks.size(); ++i) {
            if (entry->marks[i].severity < entry->marks[weakest].severity) {
                weakest = i;
            }
        }
        if (mark.severity > entry->marks[weakest].severity) {
            entry->marks[weakest] = mark;
        }
    }
    // Damage accumulates from the permanent mark volume (depth x area).
    entry->damage += result.depth * kPi * result.radius * result.radius;
    return result;
}

void DeformationSystem::processContacts(const PhysicsWorld &world,
                                        const std::vector<Contact> &contacts)
{
    for (const Contact &contact : contacts) {
        if (contact.normalImpulse <= 0.0f) {
            continue;
        }
        const Body *a = world.body(contact.a);
        const Body *b = world.body(contact.b);
        if (a == nullptr || b == nullptr) {
            continue;
        }
        const f32 invMassSum = a->invMass + b->invMass;
        if (invMassSum <= 0.0f) {
            continue;
        }
        const f32 relativeSpeed = contact.normalImpulse * invMassSum;
        if (relativeSpeed < config_.scratchSpeed) {
            continue;
        }
        Vec3 normal = normalizeOr(contact.normal, Vec3(0.0f, 1.0f, 0.0f));
        // Scratch direction runs along the surface, deterministic from normal.
        const Vec3 axis = std::fabs(normal.y) < 0.9f ? Vec3(0.0f, 1.0f, 0.0f)
                                                     : Vec3(1.0f, 0.0f, 0.0f);
        const Vec3 tangent = normalizeOr(cross(normal, axis), Vec3(1.0f, 0.0f, 0.0f));
        auto deformBody = [&](const Body &target, const Body &other, Vec3 sideNormal) {
            const f32 mass = target.invMass > 0.0f
                                 ? 1.0f / target.invMass
                                 : (other.invMass > 0.0f ? 1.0f / other.invMass : 1.0f);
            DeformationImpact impact;
            impact.point = contact.point;
            impact.normal = sideNormal;
            impact.direction = tangent;
            impact.speed = relativeSpeed;
            impact.mass = mass;
            impact.radius = 0.10f;
            SurfaceMaterial surface;
            surface.hardness = target.hardness;
            (void)apply(target.id, impact, surface);
        };
        deformBody(*a, *b, normal);
        deformBody(*b, *a, normal * -1.0f);
    }
}

const std::vector<DeformationMark> *DeformationSystem::marks(BodyId body) const noexcept
{
    const BodyDeformations *entry = find(body);
    return entry != nullptr ? &entry->marks : nullptr;
}

u32 DeformationSystem::markCount(BodyId body) const noexcept
{
    const BodyDeformations *entry = find(body);
    return entry != nullptr ? static_cast<u32>(entry->marks.size()) : 0u;
}

f32 DeformationSystem::damage(BodyId body) const noexcept
{
    const BodyDeformations *entry = find(body);
    return entry != nullptr ? entry->damage : 0.0f;
}

void DeformationSystem::removeBody(BodyId body) noexcept
{
    for (usize i = 0u; i < bodies_.size(); ++i) {
        if (bodies_[i].body == body) {
            bodies_.erase(bodies_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

} // namespace apex::physics
