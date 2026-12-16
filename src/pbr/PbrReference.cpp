// ApexPbr: reference scene for the PBR renderer.
//
// Two rows of eleven spheres sweep perceptual roughness from 0.05 to 1.0:
// the back row is metallic (metallic = 1), the front row is dielectric
// (metallic = 0). A directional key light, a warm point light and a cool spot
// light exercise the sorted light buffer; the asphalt floor and two small
// emissive posts show the normal map and the emissive term.
//
// Capture:  APEX_OFFSCREEN=1 APEX_SHOT=out.bmp ./ApexPbr.exe
// Bench:    APEX_OFFSCREEN=1 APEX_BENCH=200 ./ApexPbr.exe

#include "apex/Renderbud.h"

#include <cmath>

namespace {

constexpr apex::f32 kDegToRad = apex::kPi / 180.0f;

constexpr apex::f32 kRoughness[] = {
    0.05f, 0.10f, 0.20f, 0.30f, 0.40f, 0.50f, 0.60f, 0.70f, 0.80f, 0.90f, 1.00f,
};

class PbrReferenceGame final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.035f, 0.045f, 0.065f));
        engine.camera().lookFrom(apex::Vec3(0.0f, 6.0f, 12.5f),
                                 apex::Vec3(0.0f, 0.8f, 1.6f));

        apex::World &world = engine.world();

        // Ground: asphalt with a tangent-space normal map.
        const apex::u32 floor =
            world.spawn(apex::Mesh::Quad, apex::Vec3(0.0f, 0.0f, 1.0f),
                        apex::Vec3(40.0f, 1.0f, 28.0f));
        world.setTexture(floor, apex::Texture::Asphalt);
        world.setColor(floor, apex::Vec3(0.55f, 0.55f, 0.58f));
        world.setMaterial(floor, 0.80f, 0.0f, apex::Vec3(0.0f));

        constexpr apex::u32 kCount =
            static_cast<apex::u32>(sizeof(kRoughness) / sizeof(kRoughness[0]));
        for (apex::u32 i = 0; i < kCount; ++i) {
            const apex::f32 x = -6.5f + static_cast<apex::f32>(i) * 1.3f;

            // Back row: metal.
            const apex::u32 metal = world.spawn(apex::Mesh::Sphere,
                                                apex::Vec3(x, 0.75f, 0.0f),
                                                apex::Vec3(1.1f));
            world.setTexture(metal, apex::Texture::White);
            world.setColor(metal, apex::Vec3(0.85f, 0.85f, 0.88f));
            world.setMaterial(metal, kRoughness[i], 1.0f, apex::Vec3(0.0f));

            // Front row: dielectric.
            const apex::u32 dielectric = world.spawn(apex::Mesh::Sphere,
                                                     apex::Vec3(x, 0.75f, 3.6f),
                                                     apex::Vec3(1.1f));
            world.setTexture(dielectric, apex::Texture::White);
            world.setColor(dielectric, apex::Vec3(0.75f, 0.75f, 0.75f));
            world.setMaterial(dielectric, kRoughness[i], 0.0f, apex::Vec3(0.0f));
        }

        // Emissive posts on both sides.
        const apex::u32 warmPost =
            world.spawn(apex::Mesh::Box, apex::Vec3(-8.2f, 0.45f, 1.8f),
                        apex::Vec3(0.35f, 0.9f, 0.35f));
        world.setTexture(warmPost, apex::Texture::White);
        world.setColor(warmPost, apex::Vec3(0.25f, 0.12f, 0.05f));
        world.setMaterial(warmPost, 0.45f, 0.0f, apex::Vec3(1.4f, 0.35f, 0.08f));

        const apex::u32 coolPost =
            world.spawn(apex::Mesh::Box, apex::Vec3(8.2f, 0.45f, 1.8f),
                        apex::Vec3(0.35f, 0.9f, 0.35f));
        world.setTexture(coolPost, apex::Texture::White);
        world.setColor(coolPost, apex::Vec3(0.06f, 0.14f, 0.25f));
        world.setMaterial(coolPost, 0.45f, 0.0f, apex::Vec3(0.08f, 0.55f, 1.6f));

        // Sorted light buffer: key directional, warm point fill, cool spot rim.
        world.addDirectionalLight(apex::Vec3(-0.45f, -0.85f, -0.55f),
                                  apex::Vec3(1.0f, 0.96f, 0.90f), 2.8f);
        world.addPointLight(apex::Vec3(4.8f, 3.2f, 5.5f),
                            apex::Vec3(1.0f, 0.62f, 0.32f), 14.0f, 11.0f);
        world.addSpotLight(apex::Vec3(-5.5f, 5.5f, 0.5f),
                           apex::Vec3(5.5f, -4.7f, 0.7f),
                           apex::Vec3(0.45f, 0.68f, 1.0f), 26.0f, 15.0f,
                           14.0f * kDegToRad, 24.0f * kDegToRad);

        engine.setStatus("PBR reference | metal / dielectric");
    }

    void onFixedUpdate(apex::Engine &, apex::f32) noexcept override {}
};

} // namespace

int main()
{
    apex::Config config;
    config.title = "Renderbud | PBR Reference";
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
    PbrReferenceGame game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
