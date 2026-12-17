#pragma once

// Imported model data: meshes, materials, textures, nodes and animation clips.
// The glTF importer fills this structure; the cooker adds tangents and mipmaps
// before writing the cooked .apxb product.

#include <string>
#include <vector>

#include "assets/image.h"
#include "core/math.h"
#include "core/types.h"
#include "scene/components.h"

namespace apex::assets {

struct MeshVertex {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec2 uv{0.0f, 0.0f};
    Vec3 tangent{1.0f, 0.0f, 0.0f};
    f32 tangentSign = 1.0f;
    // Skinning influences from JOINTS_0 / WEIGHTS_0 (up to four joints).
    u32 joints[4]{0u, 0u, 0u, 0u};
    f32 weights[4]{0.0f, 0.0f, 0.0f, 0.0f};
};

// One additional cooked level of detail of a primitive (cooked model v4).
struct MeshLod {
    std::vector<MeshVertex> vertices;
    std::vector<u32> indices;
};

struct MeshPrimitive {
    std::vector<MeshVertex> vertices;
    std::vector<u32> indices;
    i32 material = -1;
    // Levels after the base mesh: lods[0] is LOD 1, lods[1] is LOD 2, ...
    std::vector<MeshLod> lods;
};

struct Mesh {
    char name[64]{};
    std::vector<MeshPrimitive> primitives;
};

struct Material {
    char name[64]{};
    Vec3 baseColor{1.0f, 1.0f, 1.0f};
    f32 metallic = 1.0f;
    f32 roughness = 1.0f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    i32 baseColorTexture = -1;
    bool doubleSided = false;
    // Extended material parameters (cooked model v3).
    u32 alphaMode = 0;  // renderer::AlphaMode
    f32 alphaCutoff = 0.5f;
    f32 opacity = 1.0f;
    f32 emissiveIntensity = 1.0f;
    f32 uvScaleX = 1.0f;
    f32 uvScaleY = 1.0f;
    u32 preset = 0;  // renderer::MaterialPreset
};

struct AnimationChannel {
    enum class Path : u32 {
        Translation = 0,
        Rotation = 1,
        Scale = 2,
        Weights = 3,
    };
    enum class Interpolation : u32 {
        Linear = 0,
        Step = 1,
        CubicSpline = 2,
    };

    u32 node = 0;
    Path path = Path::Translation;
    Interpolation interpolation = Interpolation::Linear;
    u32 components = 0;
    std::vector<f32> times;
    std::vector<f32> values;
};

struct Animation {
    char name[64]{};
    std::vector<AnimationChannel> channels;
};

struct Node {
    char name[64]{};
    i32 parent = -1;
    i32 mesh = -1;
    i32 skin = -1;
    scene::TransformComponent local;
    std::vector<i32> children;
};

struct Skin {
    char name[64]{};
    std::vector<u32> joints;
    std::vector<Mat4> inverseBindMatrices;
    i32 skeletonRoot = -1;
};

struct ModelData {
    std::vector<Mesh> meshes;
    std::vector<Material> materials;
    std::vector<Image> images;
    std::vector<TextureData> textures;
    std::vector<Node> nodes;
    std::vector<Skin> skins;
    std::vector<Animation> animations;
    std::vector<u32> sceneRoots;
    std::vector<std::string> dependencies;
};

// Fills missing normals and rebuilds tangent frames from positions and UVs.
void computeNormalsAndTangents(MeshPrimitive &primitive) noexcept;

} // namespace apex::assets
