// ApexCore entry point.
//
// The executable is a thin shell: build a Config, create the Engine, hand it a
// Game. All the engine code lives in the apexcore library, so a game project of
// its own only needs these lines.

#include "apex/ApexCore.h"
#include "demo/DemoGame.h"

int main()
{
    apex::Config config;
    config.title = "ApexCore | Demo";
    config.width = 1280;
    config.height = 720;
    config.entityCapacity = 1024;

    apex::Engine engine;
    if (!engine.init(config)) {
        return 1;
    }

    apex::demo::DemoGame game;
    const bool ran = engine.run(game);

    engine.shutdown();
    return ran ? 0 : 1;
}
