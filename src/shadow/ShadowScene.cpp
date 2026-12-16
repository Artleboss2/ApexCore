// ApexShadow: reference scene for the cascaded directional shadow maps.
//
// A red car sits on the asphalt start line of the oval track, and a smooth
// grass mound rises inside the oval. The low warm directional light casts both
// shadows onto the ground: the car shadow lands on the asphalt, the mound
// shadow lands on the grass. The camera is fixed, so APEX_SHADOW_BAKE=1 can
// bake the depth pass once.
//
// Capture:  APEX_OFFSCREEN=1 APEX_SHOT=bmp ./ApexShadow.exe
// Bench:    APEX_OFFSCREEN=1 APEX_BENCH=200 ./ApexShadow.exe

#include "apex/Renderbud.h"

#include <cmath>

namespace {

// Same oval track baked into Mesh::Track: 46 m by 31 m, 8 m wide.
constexpr apex::f32 kTrackHeight = 0.06f;

void addMound(apex::Engine &engine, apex::Vec3 centre, apex::f32 width, apex::f32 depth,
              apex::f32 height, apex::u32 salt) noexcept
{
    apex::renderer::BezierPatch patch;
    const apex::f32 shape[4] = {0.0f, 0.78f, 0.78f, 0.0f};
    for (apex::u32 a = 0; a < 4; ++a) {
        for (apex::u32 b = 0; b < 4; ++b) {
            const apex::f32 across = static_cast<apex::f32>(b) / 3.0f - 0.5f;
            const apex::f32 along = static_cast<apex::f32>(a) / 3.0f - 0.5f;
            const apex::f32 wobble = 0.85f + apex::hash01(a * 4u + b, salt) * 0.30f;
            patch.control[a * 4u + b] =
                apex::Vec3(centre.x + across * width,
                           centre.y + 0.03f + height * shape[a] * shape[b] * wobble,
                           centre.z + along * depth);
        }
    }
    patch.uSegments = 12;
    patch.vSegments = 12;
    patch.texture = apex::Texture::Grass;
    patch.color = apex::packColor(apex::Vec3(0.38f, 0.56f, 0.32f));
    patch.uvScale = apex::Vec3(4.0f, 4.0f, 4.0f);
    (void)engine.patches().add(patch);
}

class ShadowScene final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.50f, 0.66f, 0.85f));
        engine.camera().setPerspective(55.0f);
        engine.camera().lookFrom(apex::Vec3(43.0f, 4.2f, -10.0f),
                                 apex::Vec3(41.5f, 1.0f, 1.5f));

        apex::World &world = engine.world();
        auto part = [&](apex::Mesh mesh, apex::Vec3 position, apex::Vec3 size,
                        apex::Vec3 color, apex::Texture texture) -> apex::u32 {
            const apex::u32 index = world.spawn(mesh, position, size);
            world.setColor(index, color);
            world.setTexture(index, texture);
            return index;
        };

        // Grass ground.
        part(apex::Mesh::Quad, apex::Vec3(0.0f), apex::Vec3(400.0f, 1.0f, 400.0f),
             apex::Vec3(0.80f, 0.88f, 0.78f), apex::Texture::Grass);

        // Oval asphalt track.
        part(apex::Mesh::Track, apex::Vec3(0.0f), apex::Vec3(1.0f),
             apex::Vec3(0.95f, 0.95f, 0.95f), apex::Texture::Asphalt);

        // Mound inside the oval: its shadow falls on the grass and the track.
        addMound(engine, apex::Vec3(30.0f, 0.0f, 10.0f), 6.0f, 5.0f, 10.0f, 7u);

        // Car at the start line, heading +Z (same assembly as ApexDrive).
        const apex::f32 cx = 46.0f;
        const apex::f32 cz = 0.0f;
        const apex::f32 cy = kTrackHeight;
        const apex::u32 body =
            part(apex::Mesh::CarBody, apex::Vec3(cx, cy, cz), apex::Vec3(1.0f),
                 apex::Vec3(0.82f, 0.10f, 0.07f), apex::Texture::White);
        world.setMaterial(body, 0.32f, 0.25f, apex::Vec3(0.0f));
        const apex::u32 canopy =
            part(apex::Mesh::CarCanopy, apex::Vec3(cx, cy, cz), apex::Vec3(1.0f),
                 apex::Vec3(0.20f, 0.24f, 0.30f), apex::Texture::White);
        world.setMaterial(canopy, 0.18f, 0.05f, apex::Vec3(0.0f));
        part(apex::Mesh::Box, apex::Vec3(cx, 0.86f + cy, cz - 1.98f),
             apex::Vec3(1.44f, 0.05f, 0.26f), apex::Vec3(0.14f, 0.14f, 0.16f),
             apex::Texture::Metal);
        for (int i = 0; i < 2; ++i) {
            const apex::f32 side = i == 0 ? -0.42f : 0.42f;
            part(apex::Mesh::Box, apex::Vec3(cx + side, 0.58f + cy, cz + 2.04f),
                 apex::Vec3(0.30f, 0.09f, 0.05f), apex::Vec3(1.0f, 0.97f, 0.82f),
                 apex::Texture::White);
            part(apex::Mesh::Box, apex::Vec3(cx + side, 0.62f + cy, cz - 2.07f),
                 apex::Vec3(0.28f, 0.08f, 0.04f), apex::Vec3(0.85f, 0.12f, 0.10f),
                 apex::Texture::White);
        }
        const apex::f32 wheelSide[4] = {-0.94f, 0.94f, -0.94f, 0.94f};
        const apex::f32 wheelForward[4] = {1.36f, 1.36f, -1.36f, -1.36f};
        for (apex::u32 i = 0; i < 4u; ++i) {
            const apex::Vec3 p(cx + wheelSide[i], 0.36f + cy, cz + wheelForward[i]);
            const apex::u32 wheel =
                part(apex::Mesh::Cylinder, p, apex::Vec3(0.72f, 0.26f, 0.72f),
                     apex::Vec3(0.11f, 0.11f, 0.12f), apex::Texture::White);
            world.setRotationZ(wheel, apex::kPi * 0.5f);
            const apex::u32 rim =
                part(apex::Mesh::Cylinder, p, apex::Vec3(0.44f, 0.28f, 0.44f),
                     apex::Vec3(0.80f, 0.82f, 0.85f), apex::Texture::Metal);
            world.setRotationZ(rim, apex::kPi * 0.5f);
        }

        // Low warm key from the inside of the oval, so shadows fall toward the
        // camera and across the asphalt and grass.
        world.addDirectionalLight(apex::Vec3(0.50f, -0.24f, -0.32f),
                                  apex::Vec3(1.0f, 0.96f, 0.90f), 2.6f);
        engine.setStatus("Shadows | car on track, hill on grass");
    }

    void onFixedUpdate(apex::Engine &, apex::f32) noexcept override {}
};

} // namespace

int main()
{
    apex::Config config;
    config.title = "Renderbud | Shadow Reference";
    config.width = 1280;
    config.height = 720;
    config.renderWidth = 1280;
    config.renderHeight = 720;
    config.entityCapacity = 128;
    config.arenaBytes = 48u * 1024u * 1024u;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }
    ShadowScene scene;
    const bool ran = engine.run(scene);
    engine.shutdown();
    return ran ? 0 : 1;
}
