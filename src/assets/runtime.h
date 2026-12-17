#pragma once

// Runtime asset registry for cooked models (.apxb) and textures (.apxt).
//
// Handles are stable across hot reloads: a slot index plus a generation. The
// registry caches both products by path and keeps a reference count, so two
// loads of the same file share one slot. Loaded models are converted into the
// shared Geometry arrays once at load time (no allocation during a frame) and
// their textures become linear-light runtime textures with mip chains for the
// CPU rasterizer.

#include <string>
#include <vector>

#include "assets/asset_error.h"
#include "assets/model.h"
#include "core/types.h"
#include "renderer/mesh.h"
#include "renderer/renderer.h"

namespace apex::assets {

struct RuntimeModelHandle {
    static constexpr u32 kInvalid = 0xFFFFFFFFu;
    u32 index = kInvalid;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return index != kInvalid && generation != 0;
    }
    [[nodiscard]] constexpr u32 token() const noexcept
    {
        if (!valid()) {
            return 0u;
        }
        return ((generation & 0xFFFFu) << 16) | ((index + 1u) & 0xFFFFu);
    }
    [[nodiscard]] static constexpr RuntimeModelHandle fromToken(u32 token) noexcept
    {
        if (token == 0u) {
            return RuntimeModelHandle{};
        }
        RuntimeModelHandle h;
        h.index = (token & 0xFFFFu) - 1u;
        h.generation = token >> 16;
        if (h.generation == 0u) {
            return RuntimeModelHandle{};
        }
        return h;
    }
    constexpr bool operator==(RuntimeModelHandle other) const noexcept
    {
        return index == other.index && generation == other.generation;
    }
    constexpr bool operator!=(RuntimeModelHandle other) const noexcept { return !(*this == other); }
};

struct RuntimeTextureHandle {
    static constexpr u32 kInvalid = 0xFFFFFFFFu;
    u32 index = kInvalid;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept
    {
        return index != kInvalid && generation != 0;
    }
};

// One drawable primitive of a cooked model, already resolved to the shared
// geometry arrays and to either a built-in atlas texture or a runtime texture.
struct RuntimeDrawPart {
    u32 firstVertex = 0;
    u32 firstIndex = 0;
    u32 indexCount = 0;
    u32 texture = 0;  // renderer texture id (builtin or kRuntimeTextureBase + slot)
    bool doubleSided = false;
    Vec3 baseColor{1.0f, 1.0f, 1.0f};
    f32 metallic = 0.0f;
    f32 roughness = 0.65f;
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    renderer::AlphaMode alphaMode = renderer::AlphaMode::Opaque;
    f32 alphaCutoff = 0.5f;
    f32 opacity = 1.0f;
    f32 emissiveIntensity = 1.0f;
    Vec2 uvScale{1.0f, 1.0f};
    renderer::MaterialPreset preset = renderer::MaterialPreset::DefaultPbr;
    u32 materialId = 0;
    // Cooked LOD chain (v4): parts of one primitive are stored consecutively,
    // lod 0 first, sharing lodGroup. lodCount is the number of parts in the
    // chain (1 when the model has no extra LOD).
    u32 lodGroup = 0;
    u32 lodLevel = 0;
    u32 lodCount = 1;
    Vec3 boundsMin{0.0f, 0.0f, 0.0f};
    Vec3 boundsMax{0.0f, 0.0f, 0.0f};
};

struct RuntimeModelInfo {
    u32 primitiveCount = 0;
    u32 materialCount = 0;
    u32 textureCount = 0;
    f32 radius = 0.0f;
};

inline constexpr u32 kMaxRuntimeModels = 64u;
inline constexpr u32 kMaxRuntimeTextures = 128u;

class RuntimeAssets {
public:
    RuntimeAssets();
    ~RuntimeAssets();
    RuntimeAssets(const RuntimeAssets &) = delete;
    RuntimeAssets &operator=(const RuntimeAssets &) = delete;

    // Attaches the shared Geometry arena region used for imported vertices and
    // indices. Call once after renderer::buildGeometry() and before loading
    // models. Models loaded without an attached geometry still load cooked data
    // and textures, but have no drawable ranges.
    void attachGeometry(renderer::Geometry &geometry) noexcept;
    void shutdown() noexcept;

    // ---- Cooked models (.apxb) -------------------------------------------
    [[nodiscard]] RuntimeModelHandle loadModel(const char *path,
                                               AssetError *error = nullptr) noexcept;
    [[nodiscard]] bool reloadModel(RuntimeModelHandle handle,
                                   AssetError *error = nullptr) noexcept;
    [[nodiscard]] bool reload(const char *path, AssetError *error = nullptr) noexcept;
    // Reloads every loaded model/texture whose path matches the cooked product
    // (exact path or same file name). Returns the number of reloaded assets.
    [[nodiscard]] u32 reloadProduct(const char *productPath,
                                    AssetError *error = nullptr) noexcept;
    [[nodiscard]] bool addRefModel(RuntimeModelHandle handle) noexcept;
    [[nodiscard]] bool releaseModel(RuntimeModelHandle handle) noexcept;
    [[nodiscard]] u32 modelRefCount(RuntimeModelHandle handle) const noexcept;
    [[nodiscard]] RuntimeModelHandle findModel(const char *path) const noexcept;
    [[nodiscard]] const char *modelPath(RuntimeModelHandle handle) const noexcept;
    [[nodiscard]] RuntimeModelInfo modelInfo(RuntimeModelHandle handle) const noexcept;
    [[nodiscard]] const RuntimeDrawPart *parts(RuntimeModelHandle handle,
                                               u32 &outCount) const noexcept;
    [[nodiscard]] u32 partCountForToken(u32 token) const noexcept;
    [[nodiscard]] const RuntimeDrawPart *partAt(u32 token, u32 index) const noexcept;
    [[nodiscard]] const ModelData *modelData(RuntimeModelHandle handle) const noexcept;
    [[nodiscard]] const ModelData *modelDataForToken(u32 token) const noexcept;

    // ---- Cooked textures (.apxt) -----------------------------------------
    [[nodiscard]] RuntimeTextureHandle loadTexture(const char *path,
                                                   AssetError *error = nullptr) noexcept;
    [[nodiscard]] bool reloadTexture(RuntimeTextureHandle handle,
                                     AssetError *error = nullptr) noexcept;
    [[nodiscard]] bool addRefTexture(RuntimeTextureHandle handle) noexcept;
    [[nodiscard]] bool releaseTexture(RuntimeTextureHandle handle) noexcept;
    [[nodiscard]] u32 textureRefCount(RuntimeTextureHandle handle) const noexcept;
    [[nodiscard]] RuntimeTextureHandle findTexture(const char *path) const noexcept;
    [[nodiscard]] const renderer::RuntimeTexture *runtimeTexture(
        RuntimeTextureHandle handle) const noexcept;

    [[nodiscard]] u32 modelCount() const noexcept;
    [[nodiscard]] u32 textureCount() const noexcept;
    [[nodiscard]] bool hasRenderableAssets() const noexcept;
    [[nodiscard]] const renderer::RuntimeTextureTable *textureTable() const noexcept;
    [[nodiscard]] const renderer::TexturePageRegistry &texturePages() const noexcept
    {
        return pages_;
    }
    [[nodiscard]] const renderer::TexturePage *texturePage(u32 id) const noexcept
    {
        return pages_.find(id);
    }

private:
    struct TextureSlot {
        bool alive = false;
        u32 generation = 0;
        u32 refCount = 0;
        bool modelOwned = false;
        std::string path;
        renderer::RuntimeTexture texture;
        f32 *pixels = nullptr;
        f32 *normalPixels = nullptr;
    };

    struct ModelSlot {
        bool alive = false;
        u32 generation = 0;
        u32 refCount = 0;
        std::string path;
        ModelData data;
        std::vector<RuntimeDrawPart> parts;
        std::vector<u32> embeddedTextures;
        u32 primitiveCount = 0;
        u32 materialCount = 0;
        f32 radius = 0.0f;
    };

    [[nodiscard]] bool validModelSlot(RuntimeModelHandle handle) const noexcept;
    [[nodiscard]] bool validTextureSlot(RuntimeTextureHandle handle) const noexcept;
    [[nodiscard]] bool prepareTexture(const TextureData &source,
                                      renderer::RuntimeTexture &outTexture,
                                      f32 *&outPixels, f32 *&outNormals, AssetError *error,
                                      const char *path) noexcept;
    [[nodiscard]] bool allocateModelSlot(const char *path, ModelData &&data,
                                         const std::vector<renderer::RuntimeTexture> &textures,
                                         std::vector<f32 *> &pixels,
                                         std::vector<f32 *> &normals, bool reloadExisting,
                                         u32 existingIndex, RuntimeModelHandle &outHandle,
                                         AssetError *error) noexcept;
    [[nodiscard]] bool convertModelTextures(const ModelData &data,
                                            std::vector<renderer::RuntimeTexture> &outTextures,
                                            std::vector<f32 *> &outPixels,
                                            std::vector<f32 *> &outNormals, AssetError *error,
                                            const char *path) noexcept;
    [[nodiscard]] bool capacityAllows(const ModelData &addition,
                                      u32 replaceIndex) const noexcept;
    void writeGeometry() noexcept;
    void releaseModelTextures(u32 modelIndex) noexcept;
    void releaseModelSlot(u32 modelIndex) noexcept;
    void releaseTextureSlot(u32 textureIndex) noexcept;
    [[nodiscard]] u32 findFreeTextureSlot() const noexcept;
    [[nodiscard]] u32 findFreeModelSlot() const noexcept;
    void clearModelData(u32 index) noexcept;
    void rebuildPages() noexcept;

    renderer::Geometry *geometry_ = nullptr;
    TextureSlot textures_[kMaxRuntimeTextures]{};
    renderer::RuntimeTexture tableTextures_[kMaxRuntimeTextures]{};
    ModelSlot models_[kMaxRuntimeModels]{};
    renderer::RuntimeTextureTable table_{};
    renderer::TexturePageRegistry pages_{};
    u32 nextGeneration_ = 1u;
};

} // namespace apex::assets
