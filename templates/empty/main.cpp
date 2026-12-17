// {{PROJECT_NAME}} - template vide: la boucle, la fenetre et un texte.
// Echap pour quitter.

#include <cstdio>

#include "apex/Renderbud.h"

namespace {

class TemplateEmpty final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override
    {
        engine.setClearColor(apex::Vec3(0.07f, 0.09f, 0.13f));
        engine.camera().setPerspective(50.0f);
        engine.camera().lookFrom(apex::Vec3(0.0f, 8.0f, 16.0f), apex::Vec3(0.0f, 1.0f, 0.0f));
        apex::scene::SceneInfo info;
        apex::scene::SceneError error;
        if (!apex::scene::loadScene(engine.world(), "scene.apex", &info, &error)) {
            std::fprintf(stderr, "scene.apex: ligne %u: %s\n", error.line, error.message);
        }
        // One small block so the window has a reference point.
        const apex::u32 cube = engine.world().spawn(apex::Mesh::Box, apex::Vec3(0.0f, 1.0f, 0.0f),
                                                    apex::Vec3(2.0f, 2.0f, 2.0f));
        engine.world().setTexture(cube, apex::Texture::Checker);
        engine.world().setColor(cube, apex::Vec3(0.75f, 0.80f, 0.90f));
        engine.setStatus("{{PROJECT_NAME}}");
    }

    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override
    {
        time_ += dt;
        if (engine.world().count() > 0u) {
            const apex::u32 cube = engine.world().count() - 1u;
            engine.world().setRotationY(cube, time_ * 0.6f);
            engine.world().setRotationX(cube, time_ * 0.25f);
        }
        if (engine.isKeyDown(apex::Key::Escape)) {
            engine.quit();
        }
    }

    void onOverlay(apex::Engine &engine) noexcept override
    {
        engine.drawText(24, 24, apex::Vec3(0.88f, 0.91f, 0.97f), "{{PROJECT_NAME}}", 20, true);
        engine.drawText(24, 54, apex::Vec3(0.58f, 0.64f, 0.75f), "Echap pour quitter", 12);
    }

private:
    apex::f32 time_ = 0.0f;
};

} // namespace

int main()
{
    apex::Config config;
    config.title = "{{PROJECT_NAME}}";
    config.width = 960;
    config.height = 540;
    config.renderWidth = 640;
    config.renderHeight = 360;
    config.entityCapacity = 128;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }
    TemplateEmpty game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
