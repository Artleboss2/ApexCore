// RenderbudShow: playable vertical slice assembling the systems built in
// prompts 31-43: streamed cells, a cooked glTF character with skeleton, clips
// and a state machine, colliders + skeleton ragdoll physics, procedural music
// and 3D effects, navigation agents and a loopback network demo.
//
// Controls: WASD move, Shift run, Ctrl+Maj+Space ragdoll impulse, Ctrl+Maj+R
// reset crates. The HUD hides after 5 s to leave the scene clear and skip the
// overlay work.
// Without input the hero follows a patrol circle so benchmarks and captures
// keep loading and unloading cells.
//
// Environment:
//   APEX_SHOWCASE_NET=0   disables the loopback server/client demo
//   APEX_SHOWCASE_SMOKE=1 headless self-checks; exit code 1 on a failure
//   APEX_SHOWCASE_REGEN=1 regenerates scene, rig sidecar and cells
//   APEX_BENCH=180        frames then exit (used by CTest offscreen smoke)

#include "apex/Renderbud.h"
#include "animation/ragdoll.h"
#include "platform/auto_update.h"
#include "core/arena.h"
#include "nav/navigation.h"
#include "physics/physics_math.h"
#include "net/connection.h"
#include "net/server.h"
#include "net/transport.h"
#include "scene/streaming.h"
#include "showcase/ShowcaseContent.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace apex;

constexpr u32 kCrateCount = 6u;
constexpr u32 kMaxDecals = 96u;
constexpr u32 kMaxSeenDeformations = 64u;
constexpr u32 kNavAgentCount = 4u;
constexpr u32 kMaxMirrored = 256u;
constexpr u32 kMaxRagdollJoints = 16u;
constexpr u32 kMaxStreamCells = 32u;
constexpr f32 kHeroRadius = 0.35f;
constexpr f32 kHeroHalfHeight = 0.55f;
constexpr f32 kHeroCapsuleCenter = kHeroRadius + kHeroHalfHeight;
constexpr f32 kHudSeconds = 5.0f;

bool envFlag(const char *name, bool defaultValue) noexcept
{
    const char *value = std::getenv(name);
    if (value == nullptr || value[0] == '\0') {
        return defaultValue;
    }
    return !(std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0);
}

void fillMusic(std::vector<f32> &pcm, u32 sampleRate) noexcept
{
    const u32 frames = sampleRate * 4u;
    pcm.resize(frames);
    const f32 notes[8] = {220.0f, 277.18f, 329.63f, 440.0f,
                          196.0f, 246.94f, 293.66f, 392.0f};
    const f32 kTwoPi = 6.28318530718f;
    for (u32 i = 0u; i < frames; ++i) {
        const f32 t = static_cast<f32>(i) / static_cast<f32>(sampleRate);
        const u32 bar = static_cast<u32>(t / 1.0f) % 4u;
        const f32 local = t - std::floor(t);
        const f32 envelope = 0.65f + 0.35f * std::sin(local * kPi);
        const f32 a = std::sin(kTwoPi * notes[bar * 2u] * t);
        const f32 b = std::sin(kTwoPi * notes[bar * 2u + 1u] * t) * 0.65f;
        const f32 pad = std::sin(kTwoPi * (notes[bar * 2u] * 0.5f) * t) * 0.35f;
        pcm[i] = (a + b + pad) * 0.19f * envelope;
    }
}

f32 headingFromDirection(Vec3 dir) noexcept
{
    return std::atan2(dir.x, dir.z);
}

Vec3 safeNormalize(Vec3 v, Vec3 fallback) noexcept
{
    const f32 lenSq = dot(v, v);
    if (lenSq <= 1.0e-10f) {
        return fallback;
    }
    return v * (1.0f / std::sqrt(lenSq));
}

// One visible mark in the 3D scene: a thin coloured box planted on the impact
// surface. Marks on a crate follow the crate body; marks on the terrain stay
// where they were made.
struct ImpactDecal {
    Entity entity;
    physics::BodyId body = physics::kInvalidBody;
    bool followsBody = false; // true on a crate, false on the terrain
    Vec3 localPoint{};
    Vec3 localNormal{0.0f, 1.0f, 0.0f};
    f32 longAxis = 0.2f;
    f32 shortAxis = 0.1f;
    f32 thickness = 0.02f;
};

struct SeenDeformation {
    physics::BodyId body = physics::kInvalidBody;
    u32 marks = 0u;
};

class ShowcaseGame final : public Game {
public:
    ShowcaseGame() : streamArena_(8u * 1024u * 1024u) {}

    void onStart(Engine &engine) noexcept override
    {
        smoke_ = envFlag("APEX_SHOWCASE_SMOKE", false);
        netEnabled_ = envFlag("APEX_SHOWCASE_NET", true);

        if (!showcase::ensureShowcaseContent(".")) {
            std::fprintf(stderr, "[showcase] cannot ensure scene content\n");
        }

        engine.setClearColor(Vec3(0.045f, 0.060f, 0.085f));
        engine.setExposure(1.05f);
        engine.camera().setPerspective(52.0f);
        engine.setStatus("Renderbud Show | streamed cells + glTF hero + physics + audio + nav + net");

        terrain_ = showcase::buildShowcaseTerrain();
        if (!terrain_.valid()) {
            std::fprintf(stderr, "[showcase] terrain build failed\n");
            return;
        }
        engine.world().setTerrain(terrain_);

        physicsOk_ = engine.enablePhysics(physics::PhysicsConfig{});
        if (physicsOk_) {
            deformation_.init();
            engine.physics()->setDeformation(&deformation_);
        }
        if (!physicsOk_) {
            std::fprintf(stderr, "[showcase] physics enable failed\n");
        } else {
            heroController_.setCapsule(kHeroRadius, kHeroHalfHeight);
            heroController_.stepHeight = 0.35f;
            heroController_.slopeLimitDegrees = 50.0f;
            heroController_.gravity = 18.0f;
        }

        // Sun and warm lamps. Cell props are streamed; these lights stay.
        World &world = engine.world();
        world.addDirectionalLight(Vec3(-0.35f, -0.82f, -0.45f), Vec3(1.0f, 0.94f, 0.82f), 2.6f);
        world.addPointLight(Vec3(-8.0f, 3.0f, -5.0f), Vec3(1.0f, 0.58f, 0.26f), 48.0f, 13.0f);
        world.addPointLight(Vec3(8.0f, 3.4f, 5.0f), Vec3(0.32f, 0.62f, 1.0f), 42.0f, 13.0f);

        // Cooked glTF hero with skeleton, Idle/Walk clips and state machine.
        heroPos_ = Vec3(0.0f, terrain_.heightAt(0.0f, 0.0f) + 0.02f, 0.0f);
        hero_ = engine.spawnAnimatedModel(showcase::kHeroAsset, heroPos_, Vec3(1.0f));
        if (physicsOk_) {
            heroController_.setPosition(heroPos_ + Vec3(0.0f, kHeroCapsuleCenter + 0.03f, 0.0f));
        }
        if (hero_.valid()) {
            const scene::SkinnedAnimationComponent *skinned = world.skinnedAnimationAt(hero_);
            if (skinned != nullptr && skinned->animatorToken != 0u) {
                heroAnim_ = animation::RuntimeAnimHandle::fromToken(skinned->animatorToken);
            }
            if (heroAnim_.valid()) {
                std::vector<animation::StateDef> states;
                std::vector<animation::TransitionDef> transitions;
                showcase::buildShowcaseStates(states, transitions);
                animOk_ = engine.animations().configureStateMachine(heroAnim_, states, transitions,
                                                                    0u);
                (void)engine.animations().setRootMotionEnabled(heroAnim_, false);
                (void)engine.animations().addClipEvent(heroAnim_, 1u, 0.35f, "step");
            }
        } else {
            std::fprintf(stderr, "[showcase] hero load failed (%s)\n", showcase::kHeroAsset);
        }
        if (!animOk_) {
            std::fprintf(stderr, "[showcase] hero animation state machine failed\n");
        }

        // Dynamic crate colliders around the spawn arena.
        const Vec3 crateOffsets[kCrateCount] = {
            Vec3(3.2f, 0.0f, 2.2f), Vec3(-3.1f, 0.0f, 2.4f),
            Vec3(2.4f, 0.0f, -3.0f), Vec3(-2.2f, 0.0f, -3.2f),
            Vec3(5.2f, 0.0f, -1.2f), Vec3(-5.0f, 0.0f, -1.0f),
        };
        for (u32 i = 0u; i < kCrateCount; ++i) {
            const Vec3 base = crateOffsets[i];
            crateHome_[i] = Vec3(base.x, terrain_.heightAt(base.x, base.z) + 0.45f, base.z);
            const Vec3 start(crateHome_[i].x, crateHome_[i].y + 2.6f + 0.2f * static_cast<f32>(i),
                             crateHome_[i].z);
            const Entity crate = engine.spawnModel(showcase::kCrateAsset, start, Vec3(0.8f));
            if (!crate.valid()) {
                continue;
            }
            world.setRotationY(crate, 0.35f * static_cast<f32>(i));
            scene::ColliderComponent collider;
            collider.shape = scene::ColliderComponent::Shape::Box;
            collider.halfExtents = Vec3(0.4f, 0.4f, 0.4f);
            collider.motion = scene::ColliderMotion::Dynamic;
            collider.mass = physics::kMassCrateKg;
            collider.friction = 0.65f;
            collider.restitution = 0.15f;
            collider.layer = 1u;
            collider.mask = 0xFFFFFFFFu;
            world.setCollider(crate, collider);
            crates_[crateCount_++] = crate;
        }

        // Streamed cells: nine files under scenes/showcase_cells.
        scene::StreamingConfig streamConfig;
        streamConfig.cellRoot = showcase::kCellDir;
        streamConfig.assetRoot = "assets";
        streamConfig.cellSize = showcase::kCellSize;
        streamConfig.loadRadius = 16.0f;
        streamConfig.unloadRadius = 0.0f; // loadRadius + cellSize * 0.5 = 28 m
        streamConfig.budgetEntitiesPerFrame = 64u;
        streamConfig.maxCellEntities = 64u;
        streamConfig.maxResidentEntities = 512u;
        streamConfig.maxTrackedCells = 32u;
        streamConfig.maxRequests = 64u;
        streamConfig.maxCompletions = 32u;
        streamOk_ = streaming_.init(streamArena_, streamConfig);
        if (streamOk_) {
            streaming_.update(heroPos_);
            (void)streaming_.waitUntilIdle(heroPos_, 5000u);
            refreshMirrorIfNeeded(engine);
            const scene::StreamingStats &stats = streaming_.stats();
            std::printf("[showcase] streaming: %u cells loaded, %u entities, %u asset handles\n",
                        static_cast<unsigned>(stats.loadedCells),
                        static_cast<unsigned>(stats.residentEntities),
                        static_cast<unsigned>(stats.assetHandles));
        } else {
            std::fprintf(stderr, "[showcase] streaming init failed\n");
        }

        // Navigation agents on a flat walkable grid with a few obstacles.
        buildNavigation(engine);

        // Audio: looping procedural music plus 3D effects and two beacons.
        audio::Audio &audio = engine.audio();
        if (!audio.isInitialized()) {
            audio.init();
        }
        std::vector<f32> pcm;
        fillMusic(pcm, audio::kSampleRate);
        if (music_.setMono(pcm.data(), static_cast<u32>(pcm.size()), audio::kSampleRate)) {
            musicVoice_ = audio.play2D(music_, 0.85f, 1.0f, audio::Bus::Music, true);
        }
        footstep_.createTone(145.0f, 0.085f, 0.55f);
        impact_.createTone(68.0f, 0.18f, 0.75f);
        beaconA_.createTone(261.63f, 1.4f, 0.20f);
        beaconB_.createTone(392.0f, 1.1f, 0.16f);
        audio.play3D(beaconA_, Vec3(-10.0f, 1.6f, 9.0f), 0.55f, 1.0f, audio::Bus::Sfx, true);
        audio.play3D(beaconB_, Vec3(11.0f, 1.8f, -8.0f), 0.50f, 1.0f, audio::Bus::Sfx, true);

        startNetwork();

        engine.camera().lookFrom(Vec3(0.0f, 5.0f, 8.0f), Vec3(0.0f, 1.2f, 0.0f));
    }

    void onFixedUpdate(Engine &engine, f32 dt) noexcept override
    {
        if (!terrain_.valid()) {
            return;
        }
        fixedTime_ += dt;
        ++stepCount_;

        updateHero(engine, dt);
        if (streamOk_) {
            streaming_.update(heroPos_);
            refreshMirrorIfNeeded(engine);
        }
        updateNavigation(engine, dt);
        if (stepCount_ == 8u) {
            triggerRagdoll(engine);
        }
        const bool modifier = engine.isKeyDown(Key::Control) && engine.isKeyDown(Key::Shift);
        const bool ragdollDown = modifier && engine.isKeyDown(Key::Space);
        if (ragdollDown && !spaceWasDown_) {
            if (ragdoll_.valid() && engine.physics() != nullptr) {
                const Vec3 point = heroPos_ + Vec3(0.0f, 1.2f, 0.0f);
                (void)animation::applyRagdollImpulse(*engine.physics(), ragdoll_, 2u,
                                                     Vec3(5.5f, 3.2f, -1.5f), point);
                playImpact(engine, point);
                std::printf("[showcase] ragdoll impulse (Ctrl+Maj+Espace)\n");
            } else {
                triggerRagdoll(engine);
            }
        }
        spaceWasDown_ = ragdollDown;
        const bool resetDown = modifier && engine.isKeyDown(Key::R);
        if (resetDown && !resetWasDown_) {
            resetCrates(engine);
        }
        resetWasDown_ = resetDown;
        updateNetwork(engine, dt);
        if (stepCount_ == 2u) {
            seedDeformationDemo(engine);
        }
        updateDeformationVisuals(engine);
        updateDecalTransforms(engine);
    }

    void onFrame(Engine &engine, f32 frameSeconds, f32) noexcept override
    {
        const f32 dt = frameSeconds > 0.0f && frameSeconds < 0.1f ? frameSeconds : 0.016f;
        hudRemaining_ = frameSeconds < hudRemaining_ ? hudRemaining_ - frameSeconds : 0.0f;
        orbitAngle_ += dt * 0.14f;
        const Vec3 focus(heroPos_.x, heroPos_.y + 1.15f, heroPos_.z);
        const Vec3 eye(focus.x + std::sin(orbitAngle_) * 7.2f, focus.y + 3.1f,
                       focus.z + std::cos(orbitAngle_) * 7.2f);
        engine.camera().lookFrom(eye, focus);
        updateRagdollMarkers(engine);
    }

    void onOverlay(Engine &engine) noexcept override
    {
        // Compact HUD: title, FPS and the four controls only, then gone after
        // a few seconds so the overlay no longer costs frames.
        if (hudRemaining_ > 0.0f) {
            engine.fillRect(8, 8, 326, 66, Vec3(0.035f, 0.045f, 0.065f));
            engine.drawText(14, 12, Vec3(1.0f, 0.82f, 0.42f), "Renderbud Show", 14, true);
            char line[80];
            std::snprintf(line, sizeof(line), "FPS %u", static_cast<unsigned>(engine.fps()));
            engine.drawText(14, 32, Vec3(0.78f, 0.86f, 0.96f), line, 10);
            engine.drawText(68, 32, Vec3(0.78f, 0.86f, 0.96f),
                            "ZQSD/WASD : bouger   Maj : courir", 9);
            engine.drawText(14, 48, Vec3(0.58f, 0.66f, 0.74f),
                            "Ctrl+Maj+Espace : ragdoll   Ctrl+Maj+R : caisses", 9);
        }
    }

    void onShutdown(Engine &engine) noexcept override
    {
        if (smoke_) {
            evaluateSmoke(engine);
        }
        if (engine.physics() != nullptr) {
            engine.physics()->setDeformation(nullptr);
        }
        if (musicVoice_ != audio::kInvalidVoice) {
            engine.audio().stopVoice(musicVoice_);
        }
        engine.audio().stopAll();
        server_.stop();
        netClientTransport_.close();
        if (streamOk_) {
            streaming_.shutdown();
            streamOk_ = false;
        }
    }

    [[nodiscard]] bool smokeEnabled() const noexcept { return smoke_; }
    [[nodiscard]] bool smokePassed() const noexcept { return smokeOk_; }

private:
    const char *netLabel() const noexcept
    {
        if (!netEnabled_) {
            return "off";
        }
        if (!netStarted_) {
            return "unavailable";
        }
        if (netClient_.isConnected()) {
            return "loopback connected";
        }
        return "connecting";
    }

    void buildNavigation(Engine &engine) noexcept
    {
        physics::PhysicsConfig navPhysicsConfig;
        navPhysicsConfig.gravity = Vec3(0.0f, 0.0f, 0.0f);
        if (!navPhysics_.init(navPhysicsConfig)) {
            return;
        }
        physics::BodyDesc ground;
        ground.type = physics::BodyType::Static;
        ground.shape = physics::Shape::box(Vec3(20.0f, 0.5f, 20.0f));
        ground.position = Vec3(0.0f, -0.5f, 0.0f);
        ground.friction = 0.7f;
        (void)navPhysics_.addBody(ground);
        const Vec3 obstacles[4] = {Vec3(4.0f, 0.6f, 4.0f), Vec3(-4.5f, 0.6f, 5.0f),
                                   Vec3(7.5f, 0.6f, -5.0f), Vec3(-7.0f, 0.6f, -6.0f)};
        for (const Vec3 &pos : obstacles) {
            physics::BodyDesc body;
            body.type = physics::BodyType::Static;
            body.shape = physics::Shape::box(Vec3(0.8f, 0.6f, 0.8f));
            body.position = pos;
            body.friction = 0.7f;
            (void)navPhysics_.addBody(body);
        }
        nav::NavConfig config;
        config.grid.origin = Vec3(-20.0f, -1.0f, -20.0f);
        config.grid.topY = 4.0f;
        config.grid.maxSurfaceY = 2.0f;
        config.grid.width = 80u;
        config.grid.depth = 80u;
        config.grid.cellSize = 0.5f;
        config.grid.agentRadius = 0.30f;
        config.grid.agentHeight = 1.7f;
        config.grid.stepHeight = 0.25f;
        config.grid.maxSlopeDegrees = 45.0f;
        config.maxAgents = 8u;
        config.maxPathPoints = 32u;
        config.maxPendingRequests = 16u;
        config.maxRequestsPerStep = 4u;
        config.separationIterations = 2u;
        config.waypointTolerance = 0.25f;
        navOk_ = nav_.build(navPhysics_, config);
        if (!navOk_) {
            std::fprintf(stderr, "[showcase] navigation build failed\n");
            return;
        }
        const Vec3 starts[kNavAgentCount] = {Vec3(-6.0f, 0.0f, -6.0f), Vec3(6.0f, 0.0f, -6.0f),
                                             Vec3(6.0f, 0.0f, 6.0f), Vec3(-6.0f, 0.0f, 6.0f)};
        const Vec3 palette[kNavAgentCount] = {Vec3(0.92f, 0.36f, 0.30f), Vec3(0.30f, 0.78f, 0.92f),
                                              Vec3(0.94f, 0.78f, 0.30f), Vec3(0.48f, 0.88f, 0.48f)};
        for (u32 i = 0u; i < kNavAgentCount; ++i) {
            nav::NavAgentDesc desc;
            desc.position = starts[i];
            desc.radius = 0.28f;
            desc.maxSpeed = 1.9f + 0.15f * static_cast<f32>(i);
            agentIds_[i] = nav_.addAgent(desc);
            navGoalIndex_[i] = i;
            if (agentIds_[i] != nav::kInvalidNavAgent) {
                (void)nav_.requestPath(agentIds_[i], navTargets(i, navGoalIndex_[i]));
            }
            const Vec3 visualPos(starts[i].x, terrain_.heightAt(starts[i].x, starts[i].z) + 0.32f,
                                 starts[i].z);
            const Entity visual = engine.world().spawnEntity(renderer::MeshId::Sphere, visualPos,
                                                             Vec3(0.34f));
            if (visual.valid()) {
                engine.world().setColor(visual, palette[i]);
                engine.world().setMaterial(visual, 0.45f, 0.25f, Vec3(0.0f));
                agentVisuals_[i] = visual;
            }
        }
    }

    Vec3 navTargets(u32 agent, i32 index) const noexcept
    {
        const Vec3 goals[4] = {Vec3(9.0f, 0.0f, 9.0f), Vec3(-9.0f, 0.0f, 8.0f),
                               Vec3(8.5f, 0.0f, -9.0f), Vec3(-9.0f, 0.0f, -8.0f)};
        return goals[static_cast<u32>(index + static_cast<i32>(agent)) % 4u];
    }

    void updateNavigation(Engine &engine, f32 dt) noexcept
    {
        if (!navOk_) {
            return;
        }
        for (u32 i = 0u; i < kNavAgentCount; ++i) {
            const nav::NavAgent *agent = nav_.agent(agentIds_[i]);
            if (agent == nullptr) {
                continue;
            }
            if (agent->pathCount > 0u) {
                navPathOk_ = true;
            }
            if (!agent->requestPending &&
                (!agent->lastRequestSucceeded || agent->pathIndex >= agent->pathCount)) {
                ++navGoalIndex_[i];
                (void)nav_.requestPath(agentIds_[i], navTargets(i, navGoalIndex_[i]));
            }
        }
        nav_.step(dt);
        for (u32 i = 0u; i < kNavAgentCount; ++i) {
            const nav::NavAgent *agent = nav_.agent(agentIds_[i]);
            if (agent == nullptr || !agentVisuals_[i].valid()) {
                continue;
            }
            const f32 y = terrain_.heightAt(agent->position.x, agent->position.z) + 0.32f;
            engine.world().setPosition(agentVisuals_[i],
                                       Vec3(agent->position.x, y, agent->position.z));
        }
    }

    void updateHero(Engine &engine, f32 dt) noexcept
    {
        if (!hero_.valid()) {
            return;
        }
        const f32 forwardX = -std::sin(orbitAngle_);
        const f32 forwardZ = -std::cos(orbitAngle_);
        const f32 rightX = std::cos(orbitAngle_);
        const f32 rightZ = -std::sin(orbitAngle_);
        f32 inputX = 0.0f;
        f32 inputZ = 0.0f;
        if (engine.isKeyDown(Key::W)) {
            inputX += forwardX;
            inputZ += forwardZ;
        }
        if (engine.isKeyDown(Key::S)) {
            inputX -= forwardX;
            inputZ -= forwardZ;
        }
        if (engine.isKeyDown(Key::D)) {
            inputX += rightX;
            inputZ += rightZ;
        }
        if (engine.isKeyDown(Key::A)) {
            inputX -= rightX;
            inputZ -= rightZ;
        }
        Vec3 dir(0.0f, 0.0f, 0.0f);
        f32 speed = 0.0f;
        const f32 inputLength = std::sqrt(inputX * inputX + inputZ * inputZ);
        if (inputLength > 0.001f) {
            dir = Vec3(inputX / inputLength, 0.0f, inputZ / inputLength);
            speed = engine.isKeyDown(Key::Shift) ? 4.8f : 2.8f;
        } else {
            // Deterministic patrol circle so streaming, animation, footsteps
            // and networking exercise without keyboard input.
            const f32 angle = fixedTime_ * 0.24f;
            const Vec3 target(std::sin(angle) * 12.0f, 0.0f, std::cos(angle) * 12.0f);
            Vec3 delta(target.x - heroPos_.x, 0.0f, target.z - heroPos_.z);
            const f32 length = std::sqrt(delta.x * delta.x + delta.z * delta.z);
            if (length > 0.05f) {
                dir = Vec3(delta.x / length, 0.0f, delta.z / length);
                speed = 2.25f;
            }
        }
        moving_ = speed > 0.0f;
        physics::PhysicsWorld *physics = engine.physics();
        if (physicsOk_ && physics != nullptr) {
            // Capsule controller: terrain heightfield, streamed props, mirrored
            // static colliders and dynamic crates all block the hero.
            heroController_.step(*physics, Vec3(dir.x * speed, 0.0f, dir.z * speed), false, dt);
            heroController_.position.x = clampf(heroController_.position.x, -34.0f, 34.0f);
            heroController_.position.z = clampf(heroController_.position.z, -34.0f, 34.0f);
            if (heroController_.onGround) {
                collisionOk_ = true;
            }
            heroPos_ = Vec3(heroController_.position.x,
                            heroController_.position.y - kHeroCapsuleCenter,
                            heroController_.position.z);
        } else if (moving_) {
            Vec3 next(heroPos_.x + dir.x * speed * dt, heroPos_.y,
                      heroPos_.z + dir.z * speed * dt);
            next.x = clampf(next.x, -32.0f, 32.0f);
            next.z = clampf(next.z, -32.0f, 32.0f);
            next.y = terrain_.heightAt(next.x, next.z) + 0.02f;
            heroPos_ = next;
        }
        engine.world().setPosition(hero_, heroPos_);
        if (moving_) {
            heading_ = headingFromDirection(dir);
            engine.world().setRotationY(hero_, heading_);
            if (animOk_ && !lastMoving_) {
                (void)engine.animations().setTrigger(heroAnim_, "walk");
            }
        } else if (animOk_ && lastMoving_) {
            (void)engine.animations().setTrigger(heroAnim_, "stop");
        }
        lastMoving_ = moving_;

        if (moving_) {
            footstepTimer_ -= dt;
            if (footstepTimer_ <= 0.0f) {
                footstepTimer_ = 0.34f;
                const f32 pitch = 0.88f + 0.24f * hash01(stepCount_, 17u);
                (void)engine.audio().play3D(footstep_, heroPos_, 0.85f, pitch, audio::Bus::Sfx,
                                            false);
            }
        } else {
            footstepTimer_ = 0.0f;
        }
    }

    void playImpact(Engine &engine, Vec3 position) noexcept
    {
        (void)engine.audio().play3D(impact_, position, 1.0f, 1.0f, audio::Bus::Sfx, false);
    }

    void triggerRagdoll(Engine &engine) noexcept
    {
        if (ragdoll_.valid() || engine.physics() == nullptr || !animOk_) {
            return;
        }
        const animation::Skeleton *skeleton = engine.animations().skeleton(heroAnim_);
        if (skeleton == nullptr || skeleton->joints.empty()) {
            return;
        }
        animation::RagdollConfig config;
        config.density = 2.0f;
        config.friction = 0.65f;
        config.restitution = 0.05f;
        config.linearDamping = 0.08f;
        config.angularDamping = 0.15f;
        config.radiusFactor = 0.32f;
        config.minRadius = 0.08f;
        config.maxRadius = 0.20f;
        config.layer = 1u;
        config.mask = 0xFFFFFFFFu;
        const Vec3 spawn(heroPos_.x + 2.4f, heroPos_.y + 0.35f, heroPos_.z + 1.0f);
        const Mat4 model = Mat4::translation(spawn);
        ragdoll_ = animation::buildRagdoll(*engine.physics(), *skeleton, model, config);
        if (!ragdoll_.valid()) {
            std::fprintf(stderr, "[showcase] ragdoll build failed\n");
            return;
        }
        ragdollJointCount_ = static_cast<u32>(ragdoll_.boneBodies.size());
        if (ragdollJointCount_ > kMaxRagdollJoints) {
            ragdollJointCount_ = kMaxRagdollJoints;
        }
        for (u32 i = 0u; i < ragdollJointCount_; ++i) {
            const physics::Body *body = engine.physics()->body(ragdoll_.boneBodies[i]);
            const Vec3 position = body != nullptr ? body->position : spawn;
            const Entity marker = engine.world().spawnEntity(renderer::MeshId::Sphere, position,
                                                             Vec3(0.24f));
            if (marker.valid()) {
                engine.world().setColor(marker, Vec3(1.0f, 0.34f, 0.18f));
                engine.world().setMaterial(marker, 0.35f, 0.15f, Vec3(0.55f, 0.12f, 0.04f));
                ragdollMarkers_[i] = marker;
            }
        }
        const physics::Body *chest = engine.physics()->body(ragdoll_.bodyForBone(2u));
        const Vec3 point = chest != nullptr ? chest->position : spawn + Vec3(0, 1, 0);
        (void)animation::applyRagdollImpulse(*engine.physics(), ragdoll_, 2u,
                                             Vec3(4.5f, 3.0f, -1.2f), point);
        ragdollOk_ = true;
        playImpact(engine, point);
        std::printf("[showcase] ragdoll: %u joints, %u bodies\n",
                    static_cast<unsigned>(ragdoll_.boneBodies.size()),
                    static_cast<unsigned>(engine.physics()->bodyCount()));
    }

    void updateRagdollMarkers(Engine &engine) noexcept
    {
        if (!ragdoll_.valid() || engine.physics() == nullptr) {
            return;
        }
        for (u32 i = 0u; i < ragdollJointCount_; ++i) {
            const physics::Body *body = engine.physics()->body(ragdoll_.boneBodies[i]);
            if (body == nullptr || !ragdollMarkers_[i].valid()) {
                continue;
            }
            engine.world().setPosition(ragdollMarkers_[i], body->position);
        }
    }

    // ---- Visible deformation ---------------------------------------------
    // DeformationSystem stores marks as data; the showcase also plants a thin
    // coloured plate on the crate or the terrain for each mark so scratches,
    // bumps and dents are visible in the 3D view. Crates carry their marks with
    // them when they move or tumble.
    void placeDecal(World &world, Entity entity, Vec3 point, Vec3 normal, f32 longAxis,
                    f32 shortAxis, f32 thickness) noexcept
    {
        const Vec3 n = safeNormalize(normal, Vec3(0.0f, 1.0f, 0.0f));
        const Vec3 p = point + n * (thickness * 0.55f + 0.006f);
        world.setPosition(entity, p);
        world.setRotationX(entity, 0.0f);
        world.setRotationZ(entity, 0.0f);
        if (std::fabs(n.y) >= 0.55f) {
            world.setScale(entity, Vec3(longAxis, thickness, shortAxis));
            world.setRotationY(entity, 0.0f);
        } else {
            world.setScale(entity, Vec3(longAxis, shortAxis, thickness));
            world.setRotationY(entity, std::atan2(n.x, n.z));
        }
    }

    bool isCrateBody(Engine &engine, physics::BodyId bodyId) const noexcept
    {
        for (u32 i = 0u; i < crateCount_; ++i) {
            const scene::ColliderComponent *collider = engine.world().colliderAt(crates_[i]);
            if (collider != nullptr && collider->physicsBody == bodyId) {
                return true;
            }
        }
        return false;
    }

    void spawnDecal(Engine &engine, physics::BodyId bodyId, const physics::DeformationMark &mark) noexcept
    {
        if (decalCount_ >= kMaxDecals || engine.physics() == nullptr) {
            return;
        }
        const physics::Body *body = engine.physics()->body(bodyId);
        if (body == nullptr) {
            return;
        }
        const bool onCrate = isCrateBody(engine, bodyId);
        const f32 base = (mark.radius < 0.09f ? 0.09f : mark.radius) * (onCrate ? 1.35f : 1.85f);
        f32 longAxis = base;
        f32 shortAxis = base * 0.8f;
        f32 thickness = 0.022f;
        Vec3 color;
        switch (mark.type) {
        case physics::DeformationType::Scratch:
            thickness = 0.024f;
            longAxis = base * 2.1f;
            shortAxis = base * 0.50f;
            color = onCrate ? Vec3(0.10f, 0.06f, 0.035f) : Vec3(0.09f, 0.075f, 0.045f);
            break;
        case physics::DeformationType::Bump:
            thickness = 0.036f;
            color = onCrate ? Vec3(0.96f, 0.78f, 0.46f) : Vec3(0.74f, 0.62f, 0.34f);
            break;
        case physics::DeformationType::Dent:
        default:
            thickness = 0.030f;
            longAxis = base * 1.15f;
            shortAxis = base * 1.15f;
            color = onCrate ? Vec3(0.055f, 0.035f, 0.02f) : Vec3(0.065f, 0.045f, 0.025f);
            break;
        }
        const Vec3 worldPoint = mark.point;
        const Vec3 worldNormal = safeNormalize(mark.normal, Vec3(0.0f, 1.0f, 0.0f));
        Vec3 localPoint = worldPoint;
        Vec3 localNormal = worldNormal;
        if (onCrate) {
            localPoint = physics::rotateInverse(body->rotation, worldPoint - body->position);
            localNormal = physics::rotateInverse(body->rotation, worldNormal);
        }
        const Entity entity = engine.world().spawnEntity(renderer::MeshId::Box, worldPoint,
                                                         Vec3(1.0f));
        if (!entity.valid()) {
            return;
        }
        engine.world().setColor(entity, color);
        engine.world().setMaterial(entity, 0.9f,
                                   mark.type == physics::DeformationType::Bump ? 0.15f : 0.0f,
                                   Vec3(0.0f));
        ImpactDecal &decal = decals_[decalCount_++];
        decal.entity = entity;
        decal.body = bodyId;
        decal.followsBody = onCrate;
        decal.localPoint = localPoint;
        decal.localNormal = localNormal;
        decal.longAxis = longAxis;
        decal.shortAxis = shortAxis;
        decal.thickness = thickness;
        placeDecal(engine.world(), entity, worldPoint, worldNormal, longAxis, shortAxis, thickness);
    }

    void updateDeformationVisuals(Engine &engine) noexcept
    {
        if (!physicsOk_ || engine.physics() == nullptr) {
            return;
        }
        for (u32 b = 0u; b < deformation_.bodyCount(); ++b) {
            const physics::BodyId bodyId = deformation_.bodyAt(b);
            const std::vector<physics::DeformationMark> *marks = deformation_.marks(bodyId);
            if (marks == nullptr) {
                continue;
            }
            SeenDeformation *seen = nullptr;
            for (u32 i = 0u; i < seenCount_; ++i) {
                if (seen_[i].body == bodyId) {
                    seen = &seen_[i];
                    break;
                }
            }
            if (seen == nullptr) {
                if (seenCount_ >= kMaxSeenDeformations) {
                    continue;
                }
                seen = &seen_[seenCount_++];
                seen->body = bodyId;
                seen->marks = 0u;
            }
            for (u32 m = seen->marks; m < static_cast<u32>(marks->size()); ++m) {
                if (decalCount_ >= kMaxDecals) {
                    break;
                }
                spawnDecal(engine, bodyId, (*marks)[m]);
            }
            seen->marks = static_cast<u32>(marks->size());
        }
    }

    void updateDecalTransforms(Engine &engine) noexcept
    {
        if (engine.physics() == nullptr) {
            return;
        }
        for (u32 i = 0u; i < decalCount_; ++i) {
            ImpactDecal &decal = decals_[i];
            if (!decal.followsBody || !engine.world().isValid(decal.entity)) {
                continue;
            }
            const physics::Body *body = engine.physics()->body(decal.body);
            if (body == nullptr) {
                continue;
            }
            const Vec3 worldPoint = body->position + physics::rotate(body->rotation, decal.localPoint);
            const Vec3 worldNormal = physics::rotate(body->rotation, decal.localNormal);
            placeDecal(engine.world(), decal.entity, worldPoint, worldNormal, decal.longAxis,
                       decal.shortAxis, decal.thickness);
        }
    }

    void seedDeformationDemo(Engine &engine) noexcept
    {
        physics::PhysicsWorld *physics = engine.physics();
        if (!physicsOk_ || physics == nullptr || !terrain_.valid()) {
            return;
        }
        auto crateBody = [&](u32 index) noexcept -> physics::BodyId {
            if (index >= crateCount_) {
                return physics::kInvalidBody;
            }
            const scene::ColliderComponent *collider = engine.world().colliderAt(crates_[index]);
            if (collider == nullptr || collider->physicsBody == physics::kInvalidBody) {
                return physics::kInvalidBody;
            }
            return static_cast<physics::BodyId>(collider->physicsBody);
        };
        auto hitCrate = [&](u32 index, Vec3 localPoint, Vec3 localNormal, f32 mass, f32 speed,
                            f32 radius) noexcept {
            const physics::BodyId id = crateBody(index);
            const physics::Body *body = id != physics::kInvalidBody ? physics->body(id) : nullptr;
            if (body == nullptr) {
                return;
            }
            physics::DeformationImpact impact;
            impact.point = body->position + physics::rotate(body->rotation, localPoint);
            impact.normal = safeNormalize(physics::rotate(body->rotation, localNormal),
                                          Vec3(0.0f, 1.0f, 0.0f));
            impact.direction = Vec3(0.0f, 0.0f, 1.0f);
            impact.speed = speed;
            impact.mass = mass;
            impact.radius = radius;
            (void)deformation_.apply(id, impact, physics::SurfaceMaterial{1.0f});
        };
        auto hitGround = [&](Vec3 xz, f32 mass, f32 speed, f32 radius, f32 hardness) noexcept {
            const physics::BodyId id = engine.terrainPhysicsBody();
            if (id == physics::kInvalidBody) {
                return;
            }
            physics::DeformationImpact impact;
            impact.point = Vec3(xz.x, terrain_.heightAt(xz.x, xz.z) + 0.012f, xz.z);
            impact.normal = Vec3(0.0f, 1.0f, 0.0f);
            impact.direction = Vec3(1.0f, 0.0f, 0.0f);
            impact.speed = speed;
            impact.mass = mass;
            impact.radius = radius;
            (void)deformation_.apply(id, impact, physics::SurfaceMaterial{hardness});
        };

        // One of each mark on the visible crate faces (front +Z, top, sides).
        hitCrate(0u, Vec3(0.10f, 0.06f, 0.405f), Vec3(0.0f, 0.0f, 1.0f), 1000.0f, 1.5f, 0.10f);
        hitCrate(0u, Vec3(-0.10f, -0.12f, 0.405f), Vec3(0.0f, 0.0f, 1.0f), 10.0f, 1.25f, 0.10f);
        hitCrate(1u, Vec3(0.02f, 0.02f, 0.405f), Vec3(0.0f, 0.0f, 1.0f), 10.0f, 2.15f, 0.12f);
        hitCrate(1u, Vec3(0.06f, 0.405f, 0.05f), Vec3(0.0f, 1.0f, 0.0f), 10.0f, 1.15f, 0.10f);
        hitCrate(2u, Vec3(0.405f, 0.06f, 0.02f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, 2.10f, 0.12f);
        hitCrate(2u, Vec3(0.02f, 0.405f, 0.0f), Vec3(0.0f, 1.0f, 0.0f), 1000.0f, 1.35f, 0.10f);
        hitCrate(4u, Vec3(0.0f, 0.04f, 0.405f), Vec3(0.0f, 0.0f, 1.0f), 1000.0f, 1.40f, 0.10f);
        hitCrate(5u, Vec3(0.405f, 0.0f, 0.04f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, 2.20f, 0.12f);

        // Ground in front of the hero, between the camera and the crates.
        hitGround(Vec3(1.30f, 0.0f, 3.40f), 1000.0f, 1.50f, 0.12f, 0.7f);
        hitGround(Vec3(-0.90f, 0.0f, 3.20f), 10.0f, 2.20f, 0.12f, 0.6f);
        hitGround(Vec3(2.70f, 0.0f, 2.60f), 10.0f, 1.05f, 0.12f, 0.5f);
        hitGround(Vec3(-2.50f, 0.0f, 2.00f), 10.0f, 1.05f, 0.12f, 0.5f);
        hitGround(Vec3(0.35f, 0.0f, 2.75f), 10.0f, 2.20f, 0.13f, 0.6f);
        hitGround(Vec3(2.10f, 0.0f, 3.30f), 10.0f, 1.05f, 0.12f, 0.5f);

        u32 total = 0u;
        for (u32 b = 0u; b < deformation_.bodyCount(); ++b) {
            total += deformation_.markCount(deformation_.bodyAt(b));
        }
        std::printf("[showcase] deformation demo: %u marques visibles (caisses + sol)\n",
                    static_cast<unsigned>(total));
    }

    void resetCrates(Engine &engine) noexcept
    {
        physics::PhysicsWorld *physics = engine.physics();
        if (physics == nullptr) {
            return;
        }
        for (u32 i = 0u; i < crateCount_; ++i) {
            const scene::ColliderComponent *collider = engine.world().colliderAt(crates_[i]);
            if (collider == nullptr || collider->physicsBody == physics::kInvalidBody) {
                continue;
            }
            const physics::BodyId id = static_cast<physics::BodyId>(collider->physicsBody);
            const Vec3 start(crateHome_[i].x, crateHome_[i].y + 2.4f, crateHome_[i].z);
            (void)physics->setBodyPosition(id, start);
            (void)physics->setBodyRotation(id, Quat(0.0f, 0.0f, 0.0f, 1.0f));
            (void)physics->setLinearVelocity(id, Vec3(0.0f, 0.0f, 0.0f));
            (void)physics->setAngularVelocity(id, Vec3(0.0f, 0.0f, 0.0f));
        }
        std::printf("[showcase] crates reset\n");
    }

    void refreshMirrorIfNeeded(Engine &engine) noexcept
    {
        scene::StreamingCellInfo cells[kMaxStreamCells];
        const u32 count = streaming_.residentCells(cells, kMaxStreamCells);
        u32 signature = 2166136261u;
        auto mix = [&signature](u32 value) noexcept {
            signature ^= value;
            signature *= 16777619u;
        };
        mix(count);
        mix(streaming_.residentEntities());
        for (u32 i = 0u; i < count; ++i) {
            mix(static_cast<u32>(cells[i].coord.x));
            mix(static_cast<u32>(cells[i].coord.z));
            mix(cells[i].entities);
        }
        if (mirrorValid_ && signature == mirrorSignature_) {
            return;
        }
        mirrorValid_ = true;
        mirrorSignature_ = signature;
        for (u32 i = 0u; i < mirroredCount_; ++i) {
            engine.world().destroyEntity(mirrored_[i]);
        }
        mirroredCount_ = 0u;

        const World &source = streaming_.world();
        for (u32 slot = 0u; slot < source.count() && mirroredCount_ < kMaxMirrored; ++slot) {
            if (!source.isAlive(slot) || !source.hasRenderAt(slot)) {
                continue;
            }
            const Entity src = source.entityAt(slot);
            const scene::RenderComponent *render = source.getComponent<scene::RenderComponent>(src);
            if (render == nullptr) {
                continue;
            }
            const Entity dst = engine.world().spawnEntity(render->mesh, source.localPosition(src),
                                                          source.localScale(src));
            if (!dst.valid()) {
                break;
            }
            scene::RenderComponent copy = *render;
            copy.assetToken = 0u;
            engine.world().setLocalTransformRaw(dst, source.localTransform(src));
            engine.world().setRenderRaw(dst, copy);
            if (const scene::ColliderComponent *collider = source.colliderAt(src)) {
                scene::ColliderComponent move = *collider;
                move.motion = scene::ColliderMotion::Static;
                move.physicsBody = physics::kInvalidBody;
                engine.world().setCollider(dst, move);
            }
            if (const scene::LightComponent *light = source.lightComponentAt(src)) {
                engine.world().setLightComponent(dst, *light);
            }
            mirrored_[mirroredCount_++] = dst;
        }
    }

    void startNetwork() noexcept
    {
        if (!netEnabled_) {
            std::printf("[showcase] net loopback disabled (APEX_SHOWCASE_NET=0)\n");
            return;
        }
        net::NetServerConfig config;
        config.bindAddress = net::NetAddress{0x7F000001u, 0u};
        config.maxConnections = 2u;
        config.snapshotInterval = 0.05f;
        if (!server_.start(config) ||
            !netClientTransport_.bind(net::NetAddress{0x7F000001u, 0u})) {
            std::fprintf(stderr, "[showcase] net loopback unavailable (port bind failed)\n");
            server_.stop();
            netClientTransport_.close();
            return;
        }
        const net::NetAddress remote = server_.address();
        netClient_.configure(&netClientTransport_, remote, net::ConnectionRole::Client,
                             net::NetConfig{}, 0u, 0.0f);
        netStarted_ = true;
        std::printf("[showcase] net loopback started on 127.0.0.1:%u\n",
                    static_cast<unsigned>(remote.port));
    }

    void updateNetwork(Engine &engine, f32 dt) noexcept
    {
        if (!netStarted_) {
            return;
        }
        netClient_.update(dt);
        netClient_.pollTransport();
        server_.update(dt, engine.world());
        if (netClient_.isConnected() && !netWasConnected_) {
            netWasConnected_ = true;
            static const u8 hello[] = {'h', 'e', 'l', 'l', 'o'};
            (void)netClient_.sendReliable(hello, 5u);
            std::printf("[showcase] net loopback connected\n");
        }
        u8 snapshot[net::kMaxPacketPayload];
        u32 size = 0u;
        while (netClient_.pollUnreliable(snapshot, sizeof(snapshot), size)) {
            ++netSnapshots_;
        }
    }

    void evaluateSmoke(Engine &engine) noexcept
    {
        const bool anatomyOk = terrain_.valid() && physicsOk_ && engine.physics() != nullptr;
        const bool collisionOk = collisionOk_;
        const bool heroOk = hero_.valid() && animOk_ && heroAnim_.valid() &&
                            engine.animations().activeCount() >= 1u;
        const bool physicsOk = physicsOk_ && engine.physics() != nullptr &&
                               engine.physics()->bodyCount() >= 1u;
        const bool streamOk = streamOk_ && streaming_.stats().loadedCells >= 1u &&
                              streaming_.stats().residentEntities >= 1u && mirroredCount_ >= 1u;
        const bool navOk = navOk_ && nav_.agentCount() >= kNavAgentCount && navPathOk_;
        const bool ragdollOk = ragdollOk_ && ragdoll_.valid() && engine.physics() != nullptr &&
                               engine.physics()->bodyCount() >= ragdollJointCount_;
        const bool audioOk = engine.audio().isInitialized();
        const bool netOk = !netEnabled_ || (netStarted_ && netWasConnected_ && netSnapshots_ > 0u);
        smokeOk_ = anatomyOk && collisionOk && heroOk && physicsOk && streamOk && navOk &&
                   ragdollOk && audioOk && netOk;
        if (smokeOk_) {
            std::printf("[showcase-smoke] ok: cells=%u props=%u hero=animating collision=%d "
                        "bodies=%u ragdoll=%u nav=%u/%u audio=%s net=%s/%u snapshots steps=%u\n",
                        static_cast<unsigned>(streaming_.stats().loadedCells),
                        static_cast<unsigned>(mirroredCount_), collisionOk ? 1 : 0,
                        static_cast<unsigned>(engine.physics()->bodyCount()),
                        static_cast<unsigned>(ragdollJointCount_),
                        static_cast<unsigned>(nav_.agentCount()),
                        static_cast<unsigned>(kNavAgentCount), engine.audio().backendName(),
                        netStarted_ ? "connected" : "off", static_cast<unsigned>(netSnapshots_),
                        static_cast<unsigned>(stepCount_));
        } else {
            std::fprintf(stderr,
                         "[showcase-smoke] FAIL: terrain=%d collision=%d hero=%d anim=%d "
                         "physics=%d stream=%d nav=%d ragdoll=%d audio=%d net=%d\n",
                         anatomyOk ? 1 : 0, collisionOk ? 1 : 0, heroOk ? 1 : 0,
                         animOk_ ? 1 : 0, physicsOk ? 1 : 0,
                         streamOk ? 1 : 0, navOk ? 1 : 0, ragdollOk ? 1 : 0, audioOk ? 1 : 0,
                         netOk ? 1 : 0);
        }
        std::fflush(stdout);
        std::fflush(stderr);
    }

    terrain::Terrain terrain_{};
    physics::DeformationSystem deformation_;
    bool physicsOk_ = false;
    physics::CharacterController heroController_{};
    bool collisionOk_ = false;

    Entity hero_{};
    Vec3 heroPos_{};
    f32 heading_ = 0.0f;
    animation::RuntimeAnimHandle heroAnim_{};
    bool animOk_ = false;
    bool moving_ = false;
    bool lastMoving_ = false;
    u32 stepCount_ = 0u;
    f32 fixedTime_ = 0.0f;
    f32 orbitAngle_ = 0.35f;
    f32 footstepTimer_ = 0.0f;
    bool spaceWasDown_ = false;
    bool resetWasDown_ = false;
    f32 hudRemaining_ = kHudSeconds;

    Entity crates_[kCrateCount]{};
    Vec3 crateHome_[kCrateCount]{};
    u32 crateCount_ = 0u;

    ImpactDecal decals_[kMaxDecals]{};
    u32 decalCount_ = 0u;
    SeenDeformation seen_[kMaxSeenDeformations]{};
    u32 seenCount_ = 0u;

    memory::ArenaAllocator streamArena_;
    scene::StreamingWorld streaming_;
    bool streamOk_ = false;
    bool mirrorValid_ = false;
    u32 mirrorSignature_ = 0u;
    Entity mirrored_[kMaxMirrored]{};
    u32 mirroredCount_ = 0u;

    physics::PhysicsWorld navPhysics_;
    nav::NavWorld nav_;
    bool navOk_ = false;
    bool navPathOk_ = false;
    nav::NavAgentId agentIds_[kNavAgentCount]{};
    i32 navGoalIndex_[kNavAgentCount]{};
    Entity agentVisuals_[kNavAgentCount]{};

    animation::Ragdoll ragdoll_{};
    Entity ragdollMarkers_[kMaxRagdollJoints]{};
    u32 ragdollJointCount_ = 0u;
    bool ragdollOk_ = false;

    audio::Sound music_;
    audio::Sound footstep_;
    audio::Sound impact_;
    audio::Sound beaconA_;
    audio::Sound beaconB_;
    audio::VoiceId musicVoice_ = audio::kInvalidVoice;

    net::NetServer server_;
    net::UdpTransport netClientTransport_;
    net::Connection netClient_;
    bool netEnabled_ = true;
    bool netStarted_ = false;
    bool netWasConnected_ = false;
    u32 netSnapshots_ = 0u;

    bool smoke_ = false;
    bool smokeOk_ = false;
};

} // namespace

int main()
{
    if (apex::update::checkAndRelaunch()) {
        return 0;
    }
    Config config;
    config.title = "Renderbud | Show";
    config.width = 1280;
    config.height = 720;
    config.renderWidth = 640;
    config.renderHeight = 360;
    config.entityCapacity = 2048;
    config.antiAliasing = 0xFFFFFFFFu;
    // Shadows are off by default for the best frame rate in the CPU path;
    // APEX_SHADOW_QUALITY=low|medium|high turns them back on for captures.
    config.shadowQuality = 0u;
    config.shadowResolution = 256u;
    config.arenaBytes = 64u * 1024u * 1024u;

    ShowcaseGame game;
    Engine engine;
    if (!engine.init(config)) {
        return 1;
    }
    const bool ran = engine.run(game);
    engine.shutdown();
    if (!ran) {
        return 1;
    }
    if (game.smokeEnabled() && !game.smokePassed()) {
        return 1;
    }
    return 0;
}
