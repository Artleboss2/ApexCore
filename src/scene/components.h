#pragma once

// Typed scene components.
//
// Transform and Name are always present on an entity. Render, Collider, Light
// and Script are optional and tracked by a bit mask, so a query only visits
// the entities that own every requested component.

#include "core/math.h"
#include "core/types.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

namespace apex::scene {

enum class ComponentType : u32 {
    Transform = 0,
    Render,
    Collider,
    Light,
    Script,
    Name,
    Animation,
    Count,
};

inline constexpr u32 kComponentTransform = 1u << 0;
inline constexpr u32 kComponentRender = 1u << 1;
inline constexpr u32 kComponentCollider = 1u << 2;
inline constexpr u32 kComponentLight = 1u << 3;
inline constexpr u32 kComponentScript = 1u << 4;
inline constexpr u32 kComponentName = 1u << 5;
inline constexpr u32 kComponentAnimation = 1u << 6;
inline constexpr u32 kComponentSkinnedAnimation = 1u << 7;

struct TransformComponent {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 rotation{0.0f, 0.0f, 0.0f}; // Euler YXZ, radians
    Vec3 scale{1.0f, 1.0f, 1.0f};
};

inline constexpr u32 kMaxAssetPath = 96u;

struct RenderComponent {
    renderer::MeshId mesh = renderer::MeshId::Box;
    renderer::TextureId texture = renderer::TextureId::White;
    u32 color = 0xCCCCCCu;
    f32 roughness = 0.65f;
    f32 metallic = 0.0f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    // Extended material parameters (scene text tokens alpha/cutoff/opacity/
    // doubleSided/emissiveIntensity/uvScale/preset).
    renderer::AlphaMode alphaMode = renderer::AlphaMode::Opaque;
    f32 alphaCutoff = 0.5f;
    f32 opacity = 1.0f;
    bool doubleSided = false;
    f32 emissiveIntensity = 1.0f;
    Vec2 uvScale{1.0f, 1.0f};
    renderer::MaterialPreset preset = renderer::MaterialPreset::DefaultPbr;
    // Cooked model reference. assetToken is the runtime registry handle token
    // (0 until the engine resolves assetPath; 0 with an empty path is a
    // built-in mesh entity). assetPath persists in the scene text and binary.
    u32 assetToken = 0;
    char assetPath[kMaxAssetPath]{};
};

enum class ColliderMotion : u32 {
    Static = 0,
    Dynamic = 1,
    Kinematic = 2,
};

struct ColliderComponent {
    enum class Shape : u32 {
        Box = 0,
        Sphere = 1,
        Capsule = 2,
    };

    Shape shape = Shape::Box;
    Vec3 halfExtents{0.5f, 0.5f, 0.5f};
    f32 radius = 0.5f;
    f32 height = 1.0f;
    bool trigger = false;

    // Runtime physics-bridge settings. A Static collider follows the entity
    // transform; Dynamic and Kinematic colliders are driven by PhysicsWorld.
    // physicsBody is filled by the bridge (invalid until the body exists).
    ColliderMotion motion = ColliderMotion::Static;
    f32 mass = 0.0f; // 0 derives the mass from the shape volume
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
    u32 layer = 1u;
    u32 mask = 0xFFFFFFFFu;
    u32 physicsBody = 0xFFFFFFFFu;
};

struct LightComponent {
    renderer::LightType type = renderer::LightType::Directional;
    Vec3 color{1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 range = 10.0f;
    f32 innerAngle = 0.5f;
    f32 outerAngle = 0.8f;
};

struct ScriptComponent {
    char name[32]{};
};

struct NameComponent {
    char name[48]{};
};

// Node transform animation: a small fixed number of clips per node, each with
// a fixed number of position/rotation/scale keys. The editor timeline edits
// these clips; skeletal glTF editing stays in the standalone animation module.
inline constexpr u32 kMaxAnimationClips = 2;
inline constexpr u32 kMaxAnimationKeys = 8;

struct AnimationKey {
    f32 time = 0.0f;
    TransformComponent transform{};
};

struct AnimationClip {
    char name[32]{};
    f32 duration = 1.0f;
    bool loop = true;
    u32 keyCount = 0;
    AnimationKey keys[kMaxAnimationKeys]{};
};

struct AnimationComponent {
    u32 clipCount = 0;
    AnimationClip clips[kMaxAnimationClips]{};
};

// Runtime skeletal animation link. The heavy state (skeleton, clips, pose,
// state machine, skinning buffers) lives in animation::RuntimeAnimator; this
// component stores the handle plus the per-entity playback settings.
struct SkinnedAnimationComponent {
    u32 animatorToken = 0u;
    bool loop = true;
    f32 speed = 1.0f;
    bool applyRootMotion = true;
};

// Prefab override bits. A setter on an instantiated entity marks the field it
// changes, so a later prefab refresh keeps the override and updates the rest.
enum PrefabOverrideBits : u32 {
    kOverridePosition = 1u << 0,
    kOverrideRotation = 1u << 1,
    kOverrideScale = 1u << 2,
    kOverrideColor = 1u << 3,
    kOverrideTexture = 1u << 4,
    kOverrideMaterial = 1u << 5,
    kOverrideName = 1u << 6,
};

inline constexpr u32 kInvalidPrefabId = 0xFFFFFFFFu;

} // namespace apex::scene
