// Renderbud demo: a ring of textured shapes on a lit ground plane.
// This is the smallest possible game: create an Engine, run a Game.

#include "demo/DemoGame.h"
#include "platform/auto_update.h"

int main()
{
    if (apex::update::checkAndRelaunch()) {
        return 0;
    }
    apex::Config config;
    config.title = "Renderbud | Demo";
    config.width = 960;
    config.height = 540;
    config.renderWidth = 640;
    config.renderHeight = 360;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    apex::demo::DemoGame game;
    const bool ran = engine.run(game);
    engine.shutdown();
    return ran ? 0 : 1;
}
