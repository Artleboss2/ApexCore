// Headless engine services check: fixed-step integration order, scene/physics
// bridge (create/remove, static follow, dynamic write-back), trigger delivery
// to scripts, script host, script and asset hot reload, clean shutdown,
// optional accessors and a zero-allocation fixed step.

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "apex/Renderbud.h"
#include "assets/cooker.h"
#include "assets/inflate.h"
#include "assets/io.h"
#include "core/arena.h"
#include "script/host.h"

// Custom global new/delete below pair malloc/free; GCC's inlined mismatch lint
// cannot see through the replacement allocator.
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"

namespace {

bool g_countAllocations = false;
unsigned long long g_allocations = 0;

} // namespace

void *operator new(std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    void *p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        std::abort();
    }
    return p;
}

void *operator new[](std::size_t size)
{
    if (g_countAllocations) {
        ++g_allocations;
    }
    void *p = std::malloc(size == 0 ? 1 : size);
    if (p == nullptr) {
        std::abort();
    }
    return p;
}

void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

namespace {

using apex::Entity;
using apex::Vec3;
using apex::f32;
using apex::f64;
using apex::u32;
using apex::u8;
using apex::usize;

int failures = 0;
int passes = 0;

void check(bool condition, const char *what) noexcept
{
    if (condition) {
        ++passes;
    } else {
        ++failures;
        std::printf("[services check] FAIL: %s\n", what);
    }
}

bool near(f32 a, f32 b, f32 eps = 1e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

void setEnv(const char *name, const char *value) noexcept
{
#ifdef _WIN32
    (void)_putenv_s(name, value != nullptr ? value : "");
#else
    if (value == nullptr || value[0] == '\0') {
        (void)unsetenv(name);
    } else {
        (void)setenv(name, value, 1);
    }
#endif
}

bool writeBytes(const std::string &path, const void *data, usize size) noexcept
{
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr) {
        return false;
    }
    const bool ok = size == 0u || std::fwrite(data, 1, size, file) == size;
    std::fclose(file);
    return ok;
}

bool writeText(const std::string &path, const char *text) noexcept
{
    return writeBytes(path, text, std::strlen(text));
}

void appendU32BE(std::vector<u8> &out, u32 value)
{
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>(value & 0xFFu));
}

void appendChunk(std::vector<u8> &png, const char type[4], const std::vector<u8> &data)
{
    appendU32BE(png, static_cast<u32>(data.size()));
    const std::size_t crcStart = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), data.begin(), data.end());
    appendU32BE(png, apex::assets::crc32(png.data() + crcStart, 4u + data.size()));
}

std::vector<u8> makeStoredPng(u32 width, u32 height, u8 r, u8 g, u8 b, u8 a)
{
    std::vector<u8> raw;
    raw.reserve(static_cast<std::size_t>(height) * (1u + width * 4u));
    for (u32 y = 0; y < height; ++y) {
        raw.push_back(0);
        for (u32 x = 0; x < width; ++x) {
            raw.push_back(r);
            raw.push_back(g);
            raw.push_back(b);
            raw.push_back(a);
        }
    }
    std::vector<u8> z;
    z.push_back(0x78);
    z.push_back(0x01);
    z.push_back(0x01);
    z.push_back(static_cast<u8>(raw.size() & 0xFFu));
    z.push_back(static_cast<u8>((raw.size() >> 8) & 0xFFu));
    const apex::u16 nlen = static_cast<apex::u16>(~raw.size());
    z.push_back(static_cast<u8>(nlen & 0xFFu));
    z.push_back(static_cast<u8>((nlen >> 8) & 0xFFu));
    z.insert(z.end(), raw.begin(), raw.end());
    const u32 adler = apex::assets::adler32(raw.data(), raw.size());
    z.push_back(static_cast<u8>((adler >> 24) & 0xFFu));
    z.push_back(static_cast<u8>((adler >> 16) & 0xFFu));
    z.push_back(static_cast<u8>((adler >> 8) & 0xFFu));
    z.push_back(static_cast<u8>(adler & 0xFFu));

    std::vector<u8> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<u8> ihdr;
    appendU32BE(ihdr, width);
    appendU32BE(ihdr, height);
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    appendChunk(png, "IHDR", ihdr);
    appendChunk(png, "IDAT", z);
    appendChunk(png, "IEND", {});
    return png;
}

const char *kScriptV1 = R"APEX(
let state = {
    updates: 0,
    v2_updates: 0,
    triggers: 0,
    last_type: -1,
    trigger_entity: 0,
    other_entity: 0,
    order_ok: 0,
};
let version = 1;
let game_steps = 0;

fn on_update(dt) {
    state.updates += 1;
    if (version == 2) {
        state.v2_updates += 1;
    }
    state.order_ok = game_steps;
}

fn on_trigger(trigger, other, event_type) {
    state.triggers += 1;
    state.last_type = event_type;
    state.trigger_entity = trigger;
    state.other_entity = other;
}
)APEX";

const char *kScriptV2 = R"APEX(
let state = {
    updates: 0,
    v2_updates: 0,
    triggers: 0,
    last_type: -1,
    trigger_entity: 0,
    other_entity: 0,
    order_ok: 0,
};
let v2_flag = 1;
let game_steps = 0;

fn on_update(dt) {
    state.updates += 1;
    if (v2_flag == 1) {
        state.v2_updates += 1;
    }
    state.order_ok = game_steps;
}

fn on_trigger(trigger, other, event_type) {
    state.triggers += 1;
    state.last_type = event_type;
    state.trigger_entity = trigger;
    state.other_entity = other;
}
)APEX";

void deliverSceneTrigger(void *user, const apex::physics::SceneTriggerEvent &event)
{
    auto *host = static_cast<apex::script::ScriptHost *>(user);
    host->dispatchTrigger(event.trigger, event.other, static_cast<u32>(event.type));
}

bool scriptNumber(apex::script::VM &vm, const char *key, f64 &out) noexcept
{
    apex::script::Value state;
    apex::script::Value value;
    if (!vm.getGlobal("state", state) || !vm.tableGet(state, key, value)) {
        return false;
    }
    out = value.number;
    return true;
}

void testBridgeAndHost(const std::string &scriptPath)
{
    apex::memory::ArenaAllocator arena(8u * 1024u * 1024u);
    apex::World world;
    check(world.init(arena, 64u), "bridge: world init");

    apex::physics::PhysicsWorld physics;
    check(physics.init(), "bridge: physics init");
    apex::physics::SceneBridge bridge;
    check(bridge.init(physics, 64u), "bridge: init reserves scene and physics");

    // Static collider creates a body and exposes the mapping both ways.
    apex::scene::ColliderComponent staticCollider;
    staticCollider.shape = apex::scene::ColliderComponent::Shape::Box;
    staticCollider.halfExtents = Vec3(0.5f, 0.5f, 0.5f);
    staticCollider.motion = apex::scene::ColliderMotion::Static;
    const Entity staticEntity =
        world.spawnEntity(apex::renderer::MeshId::Box, Vec3(0.0f, 0.0f, -6.0f),
                          Vec3(1.0f, 1.0f, 1.0f));
    check(staticEntity.valid(), "bridge: spawn static entity");
    world.setCollider(staticEntity, staticCollider);
    bridge.syncBodies(world, physics);
    check(physics.bodyCount() == 1u && bridge.activeLinks() == 1u,
          "bridge: Collider creates a physics body");
    check(bridge.bodyForEntity(staticEntity) != apex::physics::kInvalidBody,
          "bridge: bodyForEntity valid");
    check(bridge.entityForBody(bridge.bodyForEntity(staticEntity)) == staticEntity,
          "bridge: entityForBody maps back");
    apex::scene::ColliderComponent *storedCollider = world.colliderAt(staticEntity);
    check(storedCollider != nullptr &&
              storedCollider->physicsBody != apex::physics::kInvalidBody,
          "bridge: Collider.physicsBody filled");

    // Collider edit recreates the body; static transform edit follows the entity.
    storedCollider->halfExtents = Vec3(2.0f, 1.0f, 1.0f);
    bridge.syncBodies(world, physics);
    check(physics.bodyCount() == 1u && bridge.stats().created == 2u &&
              bridge.stats().removed == 1u,
          "bridge: collider edit rebuilds body");
    const apex::physics::BodyId staticBody = bridge.bodyForEntity(staticEntity);
    check(staticBody != apex::physics::kInvalidBody &&
              near(physics.body(staticBody)->shape.boxHalfExtents.x, 2.0f),
          "bridge: rebuilt body uses new shape");
    world.setPosition(staticEntity, Vec3(4.0f, 1.5f, 0.0f));
    bridge.syncBodies(world, physics);
    const apex::physics::Body *staticBodyPtr = physics.body(staticBody);
    check(staticBodyPtr != nullptr && near(staticBodyPtr->position.x, 4.0f) &&
              near(staticBodyPtr->position.y, 1.5f),
          "bridge: static entity transform syncs to body");

    // Dynamic body falls and writes its pose back to the entity local transform.
    apex::scene::ColliderComponent dynamicCollider;
    dynamicCollider.shape = apex::scene::ColliderComponent::Shape::Sphere;
    dynamicCollider.radius = 0.5f;
    dynamicCollider.motion = apex::scene::ColliderMotion::Dynamic;
    dynamicCollider.mass = 1.0f;
    const Entity dynamicEntity =
        world.spawnEntity(apex::renderer::MeshId::Sphere, Vec3(0.0f, 5.0f, 0.0f),
                          Vec3(1.0f, 1.0f, 1.0f));
    world.setCollider(dynamicEntity, dynamicCollider);
    bridge.syncBodies(world, physics);
    check(physics.bodyCount() == 2u, "bridge: dynamic collider creates its body");
    const apex::physics::BodyId dynamicBody = bridge.bodyForEntity(dynamicEntity);
    check(dynamicBody != apex::physics::kInvalidBody &&
              physics.body(dynamicBody)->type == apex::physics::BodyType::Dynamic,
          "bridge: dynamic body type");
    const f32 dt = 1.0f / 60.0f;
    for (int i = 0; i < 60; ++i) {
        bridge.syncBodies(world, physics);
        physics.step(dt);
        bridge.syncDynamicTransforms(world, physics);
        world.updateTransforms();
    }
    const Vec3 dynamicLocal = world.localPosition(dynamicEntity);
    const apex::physics::Body *dynamicBodyPtr = physics.body(dynamicBody);
    check(dynamicLocal.y < 4.9f, "bridge: dynamic body pose rewrites entity transform");
    check(dynamicBodyPtr != nullptr && near(dynamicLocal.y, dynamicBodyPtr->position.y),
          "bridge: entity transform matches body position");

    // Removing the component removes the body; the mapping is invalidated.
    const u32 bodiesBefore = physics.bodyCount();
    world.removeComponent<apex::scene::ColliderComponent>(staticEntity);
    bridge.syncBodies(world, physics);
    check(physics.bodyCount() == bodiesBefore - 1u,
          "bridge: removing Collider deletes the body");
    check(bridge.bodyForEntity(staticEntity) == apex::physics::kInvalidBody,
          "bridge: removed collider has no body");
    storedCollider = world.colliderAt(staticEntity);
    check(storedCollider == nullptr, "bridge: collider component removed");
    const Entity destroyed = dynamicEntity;
    world.destroyEntity(destroyed);
    bridge.syncBodies(world, physics);
    check(bridge.activeLinks() == 0u && physics.bodyCount() == 0u,
          "bridge: destroyed entity removes its body");

    // Trigger collider raises a physics event that reaches the script host.
    apex::script::ScriptBindings bindings;
    bindings.world = &world;
    apex::script::ScriptHost host;
    host.init(&bindings);
    apex::script::ScriptError error;
    if (!host.load(scriptPath.c_str(), &error)) {
        std::printf("[services check] script error line %u col %u: %s\n",
                    static_cast<unsigned>(error.line), static_cast<unsigned>(error.column),
                    error.message.c_str());
    }
    check(host.loaded(), "host: load script file");
    check(host.stats().loads == 1u && error.set == false, "host: load stats");
    apex::scene::ColliderComponent triggerCollider;
    triggerCollider.shape = apex::scene::ColliderComponent::Shape::Box;
    triggerCollider.halfExtents = Vec3(1.0f, 1.0f, 1.0f);
    triggerCollider.trigger = true;
    triggerCollider.motion = apex::scene::ColliderMotion::Static;
    apex::scene::ColliderComponent triggerOther;
    triggerOther.shape = apex::scene::ColliderComponent::Shape::Sphere;
    triggerOther.radius = 0.5f;
    triggerOther.motion = apex::scene::ColliderMotion::Dynamic;
    triggerOther.mass = 1.0f;
    const Entity triggerEntity =
        world.spawnEntity(apex::renderer::MeshId::Box, Vec3(0.0f, 0.0f, 0.0f),
                          Vec3(1.0f, 1.0f, 1.0f));
    const Entity triggerOtherEntity =
        world.spawnEntity(apex::renderer::MeshId::Sphere, Vec3(0.0f, 0.0f, 0.0f),
                          Vec3(1.0f, 1.0f, 1.0f));
    world.setCollider(triggerEntity, triggerCollider);
    world.setCollider(triggerOtherEntity, triggerOther);
    bridge.syncBodies(world, physics);
    physics.step(dt);
    const u32 delivered = bridge.dispatchTriggers(world, physics, deliverSceneTrigger, &host);
    f64 triggers = 0.0;
    f64 lastType = -1.0;
    f64 triggerArg = 0.0;
    check(delivered >= 1u && host.stats().triggers >= 1u,
          "trigger: physics event delivered to script host");
    check(scriptNumber(host.vm(), "triggers", triggers) && triggers >= 1.0,
          "trigger: script on_trigger incremented counter");
    check(scriptNumber(host.vm(), "last_type", lastType) && lastType >= 0.0 &&
              lastType <= 2.0,
          "trigger: script received event type");
    check(scriptNumber(host.vm(), "trigger_entity", triggerArg) && triggerArg > 0.0,
          "trigger: script received trigger entity handle");
    host.fixedUpdate(dt);
    f64 updates = 0.0;
    check(host.stats().updates == 1u && scriptNumber(host.vm(), "updates", updates) &&
              near(static_cast<f32>(updates), 1.0f),
          "host: fixedUpdate calls on_update(dt)");

    // Unchanged hot-reload poll allocates nothing; changed file reloads.
    apex::script::ScriptError pollError;
    check(host.pollHotReload(&pollError) == apex::script::ScriptHotReload::PollResult::Unchanged,
          "hot reload: unchanged poll result");
    g_allocations = 0;
    g_countAllocations = true;
    const apex::script::ScriptHotReload::PollResult unchanged = host.pollHotReload(&pollError);
    g_countAllocations = false;
    check(unchanged == apex::script::ScriptHotReload::PollResult::Unchanged &&
              g_allocations == 0u,
          "hot reload: unchanged script poll allocates nothing");
    check(writeText(scriptPath, kScriptV2), "hot reload: write script v2");
    check(host.pollHotReload(&pollError) == apex::script::ScriptHotReload::PollResult::Reloaded &&
              host.stats().reloads == 1u,
          "hot reload: changed script reloaded");
    f64 v2Flag = 0.0;
    check(host.vm().getNumber("v2_flag", v2Flag) && near(static_cast<f32>(v2Flag), 1.0f),
          "hot reload: new script version active");
    host.fixedUpdate(dt);
    f64 updatesAfter = 0.0;
    f64 v2Updates = 0.0;
    check(scriptNumber(host.vm(), "updates", updatesAfter) && updatesAfter >= 2.0 &&
              scriptNumber(host.vm(), "v2_updates", v2Updates) && v2Updates >= 1.0,
          "hot reload: new update logic runs with preserved table state");

    // Zero-allocation fixed step: bridge + physics contacts + transforms +
    // script on_update on a warmed-up scene.
    apex::memory::ArenaAllocator arena2(8u * 1024u * 1024u);
    apex::World scene;
    check(scene.init(arena2, 64u), "zero-alloc: world init");
    apex::physics::PhysicsWorld ph;
    check(ph.init(), "zero-alloc: physics init");
    apex::physics::SceneBridge sb;
    check(sb.init(ph, 64u), "zero-alloc: bridge init");
    apex::scene::ColliderComponent ground;
    ground.shape = apex::scene::ColliderComponent::Shape::Box;
    ground.halfExtents = Vec3(10.0f, 1.0f, 10.0f);
    ground.motion = apex::scene::ColliderMotion::Static;
    apex::scene::ColliderComponent box;
    box.shape = apex::scene::ColliderComponent::Shape::Box;
    box.halfExtents = Vec3(0.5f, 0.5f, 0.5f);
    box.motion = apex::scene::ColliderMotion::Dynamic;
    box.mass = 1.0f;
    const Entity groundEntity =
        scene.spawnEntity(apex::renderer::MeshId::Box, Vec3(0.0f, -1.0f, 0.0f),
                          Vec3(20.0f, 2.0f, 20.0f));
    const Entity boxEntity =
        scene.spawnEntity(apex::renderer::MeshId::Box, Vec3(0.0f, 1.0f, 0.0f),
                          Vec3(1.0f, 1.0f, 1.0f));
    scene.setCollider(groundEntity, ground);
    scene.setCollider(boxEntity, box);
    apex::script::ScriptBindings bindings2;
    bindings2.world = &scene;
    apex::script::ScriptHost host2;
    host2.init(&bindings2);
    check(host2.load(scriptPath.c_str(), &error), "zero-alloc: script load");
    for (int i = 0; i < 180; ++i) {
        sb.syncBodies(scene, ph);
        ph.step(dt);
        sb.syncDynamicTransforms(scene, ph);
        scene.updateTransforms();
        host2.fixedUpdate(dt);
    }
    g_allocations = 0;
    g_countAllocations = true;
    for (int i = 0; i < 30; ++i) {
        sb.syncBodies(scene, ph);
        ph.step(dt);
        sb.syncDynamicTransforms(scene, ph);
        scene.updateTransforms();
        (void)sb.dispatchTriggers(scene, ph, deliverSceneTrigger, &host2);
        host2.fixedUpdate(dt);
    }
    g_countAllocations = false;
    check(g_allocations == 0u, "zero-alloc: fixed step services allocate nothing");

    host.shutdown();
    check(!host.loaded() && host.stats().updates == 0u && host.stats().triggers == 0u,
          "shutdown: script host clean");
    host2.shutdown();
    sb.shutdown();
    check(sb.activeLinks() == 0u && sb.stats().bodies == 0u,
          "shutdown: scene bridge clean");
    ph.clear();
    check(ph.bodyCount() == 0u, "shutdown: physics world cleared");

    // Restore v1 for the Engine integration run.
    check(writeText(scriptPath, kScriptV1), "hot reload: restore script v1");
}

struct EngineRun {
    std::string scriptPath;
    std::string assetDir;
    std::string cacheDir;
    std::string assetSource;
    std::string assetProduct;

    u32 fixedSteps = 0;
    u32 frames = 0;
    bool accessorsOptional = false;
    bool orderMismatch = false;
    bool scriptWriteOk = false;
    bool assetWriteOk = false;
    f64 initialRed = 0.0;
    f64 initialGreen = 0.0;
    f64 finalRed = 0.0;
    f64 finalGreen = 0.0;
    u32 scriptReloads = 0;
    u32 scriptUpdates = 0;
    u32 scriptTriggers = 0;
    u32 scriptErrors = 0;
    u32 bridgeCreated = 0;
    u32 bridgeBodies = 0;
    bool bridgeActive = false;
    bool entityFell = false;
    bool audioCommandOk = false;
    f64 finalVersion = 0.0;
    f64 finalUpdates = 0.0;
    f64 finalV2Updates = 0.0;
    f64 finalOrderOk = 0.0;
    f64 finalTriggers = 0.0;
    f64 finalLastType = -1.0;
    f64 finalTriggerEntity = 0.0;
    f64 finalOtherEntity = 0.0;
    Entity dynamicEntity = Entity::invalid();
    apex::assets::RuntimeTextureHandle texture{};
};

class ServicesGame : public apex::Game {
public:
    explicit ServicesGame(EngineRun &run) noexcept : run_(run) {}

    void onStart(apex::Engine &engine) noexcept override
    {
        run_.accessorsOptional = engine.physics() == nullptr && engine.scripts() == nullptr &&
                                 engine.assets().modelCount() == 0u;
        check(engine.physics() == nullptr, "engine: physics() null before enable");
        check(engine.scripts() == nullptr, "engine: scripts() null before load");

        apex::physics::PhysicsConfig config;
        config.gravity = Vec3(0.0f, -9.81f, 0.0f);
        check(engine.enablePhysics(config), "engine: enablePhysics");
        check(engine.physics() != nullptr && engine.physics()->bodyCount() == 0u,
              "engine: physics() available and empty");

        apex::assets::CookOptions cookOptions;
        cookOptions.cacheDir = run_.cacheDir;
        check(engine.enableAssetHotReload(run_.assetDir.c_str(), cookOptions),
              "engine: enableAssetHotReload");

        apex::assets::AssetError assetError;
        run_.texture = engine.assets().loadTexture(run_.assetProduct.c_str(), &assetError);
        const apex::renderer::RuntimeTexture *rt = engine.assets().runtimeTexture(run_.texture);
        if (rt != nullptr && rt->pixels != nullptr) {
            run_.initialRed = static_cast<f64>(rt->pixels[0]);
            run_.initialGreen = static_cast<f64>(rt->pixels[1]);
        }
        check(run_.texture.valid() && run_.initialRed > 0.4 && run_.initialGreen < 0.1,
              "engine: initial cooked texture loaded");

        apex::script::ScriptError scriptError;
        check(engine.loadScript(run_.scriptPath.c_str(), &scriptError),
              "engine: loadScript");
        check(engine.scripts() != nullptr && engine.scripts()->loaded(),
              "engine: scripts() available after load");

        apex::World &world = engine.world();
        apex::scene::ColliderComponent ground;
        ground.shape = apex::scene::ColliderComponent::Shape::Box;
        ground.halfExtents = Vec3(10.0f, 1.0f, 10.0f);
        ground.motion = apex::scene::ColliderMotion::Static;
        const Entity groundEntity =
            world.spawnEntity(apex::renderer::MeshId::Box, Vec3(0.0f, -1.0f, 0.0f),
                              Vec3(20.0f, 2.0f, 20.0f));
        world.setCollider(groundEntity, ground);

        apex::scene::ColliderComponent dynamicBox;
        dynamicBox.shape = apex::scene::ColliderComponent::Shape::Box;
        dynamicBox.halfExtents = Vec3(0.5f, 0.5f, 0.5f);
        dynamicBox.motion = apex::scene::ColliderMotion::Dynamic;
        dynamicBox.mass = 1.0f;
        run_.dynamicEntity =
            world.spawnEntity(apex::renderer::MeshId::Box, Vec3(0.0f, 5.0f, 0.0f),
                              Vec3(1.0f, 1.0f, 1.0f));
        world.setCollider(run_.dynamicEntity, dynamicBox);

        apex::scene::ColliderComponent triggerBox;
        triggerBox.shape = apex::scene::ColliderComponent::Shape::Box;
        triggerBox.halfExtents = Vec3(1.0f, 1.0f, 1.0f);
        triggerBox.trigger = true;
        triggerBox.motion = apex::scene::ColliderMotion::Static;
        const Entity triggerEntity =
            world.spawnEntity(apex::renderer::MeshId::Box, Vec3(4.0f, 0.0f, 0.0f),
                              Vec3(1.0f, 1.0f, 1.0f));
        world.setCollider(triggerEntity, triggerBox);
        apex::scene::ColliderComponent triggerOther;
        triggerOther.shape = apex::scene::ColliderComponent::Shape::Sphere;
        triggerOther.radius = 0.5f;
        triggerOther.motion = apex::scene::ColliderMotion::Dynamic;
        triggerOther.mass = 1.0f;
        const Entity triggerOtherEntity =
            world.spawnEntity(apex::renderer::MeshId::Sphere, Vec3(4.0f, 0.0f, 0.0f),
                              Vec3(1.0f, 1.0f, 1.0f));
        world.setCollider(triggerOtherEntity, triggerOther);
    }

    void onFixedUpdate(apex::Engine &engine, f32 dt) noexcept override
    {
        (void)dt;
        ++run_.fixedSteps;
        apex::script::VM *vm = engine.scripts() != nullptr ? &engine.scripts()->vm() : nullptr;
        if (vm != nullptr) {
            f64 updates = 0.0;
            if (run_.fixedSteps > 1u) {
                if (!scriptNumber(*vm, "updates", updates) ||
                    updates != static_cast<f64>(run_.fixedSteps - 1u)) {
                    run_.orderMismatch = true;
                }
            }
            if (!vm->setGlobal("game_steps", apex::script::Value::makeNumber(
                                                    static_cast<f64>(run_.fixedSteps)))) {
                run_.orderMismatch = true;
            }
        }
        engine.camera().lookFrom(Vec3(0.0f, 5.0f, 10.0f), Vec3(0.0f, 1.0f, 0.0f));
    }

    void onFrame(apex::Engine &engine, f32 frameSeconds, f32 alpha) noexcept override
    {
        (void)frameSeconds;
        (void)alpha;
        ++run_.frames;
        if (run_.frames == 3u) {
            run_.scriptWriteOk = writeText(run_.scriptPath, kScriptV2);
        }
        if (run_.frames == 5u) {
            const std::vector<u8> png = makeStoredPng(2u, 2u, 10u, 240u, 90u, 255u);
            run_.assetWriteOk = writeBytes(run_.assetSource, png.data(), png.size());
            // Let the asset poll interval elapse so the next frame recooks and
            // reloads the runtime texture, and the fixed step runs script v2.
            const auto start = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - start <
                   std::chrono::milliseconds(350)) {
            }
        }
        if (run_.frames == 12u && engine.scripts() != nullptr) {
            run_.scriptReloads = engine.scripts()->stats().reloads;
            run_.scriptUpdates = engine.scripts()->stats().updates;
            run_.scriptTriggers = engine.scripts()->stats().triggers;
            run_.scriptErrors = engine.scripts()->stats().errors;
        }
        if (engine.audio().isInitialized()) {
            run_.audioCommandOk = true;
        }
    }

    void onShutdown(apex::Engine &engine) noexcept override
    {
        if (engine.scripts() != nullptr) {
            apex::script::VM &vm = engine.scripts()->vm();
            run_.scriptReloads = engine.scripts()->stats().reloads;
            run_.scriptUpdates = engine.scripts()->stats().updates;
            run_.scriptTriggers = engine.scripts()->stats().triggers;
            run_.scriptErrors = engine.scripts()->stats().errors;
            run_.finalVersion = 0.0;
            (void)vm.getNumber("v2_flag", run_.finalVersion);
            (void)scriptNumber(vm, "updates", run_.finalUpdates);
            (void)scriptNumber(vm, "v2_updates", run_.finalV2Updates);
            (void)scriptNumber(vm, "order_ok", run_.finalOrderOk);
            (void)scriptNumber(vm, "triggers", run_.finalTriggers);
            (void)scriptNumber(vm, "last_type", run_.finalLastType);
            (void)scriptNumber(vm, "trigger_entity", run_.finalTriggerEntity);
            (void)scriptNumber(vm, "other_entity", run_.finalOtherEntity);
        }
        if (engine.physics() != nullptr) {
            run_.bridgeBodies = engine.physics()->bodyCount();
            run_.bridgeActive = engine.physics()->bodyCount() >= 4u;
        }
        const apex::scene::ColliderComponent *dynamicCollider =
            engine.world().colliderAt(run_.dynamicEntity);
        if (dynamicCollider != nullptr) {
            run_.bridgeCreated = dynamicCollider->physicsBody;
        }
        const apex::Vec3 local = engine.world().localPosition(run_.dynamicEntity);
        run_.entityFell = local.y < 4.9f;
        const apex::renderer::RuntimeTexture *rt =
            engine.assets().runtimeTexture(run_.texture);
        if (rt != nullptr && rt->pixels != nullptr) {
            run_.finalRed = static_cast<f64>(rt->pixels[0]);
            run_.finalGreen = static_cast<f64>(rt->pixels[1]);
        }
    }

private:
    EngineRun &run_;
};

void testEngine(const std::string &scriptPath, const std::string &assetDir,
                const std::string &cacheDir, const std::string &assetSource,
                const std::string &assetProduct)
{
    // Assets and script are prepared by main; the Engine runs headless.
    EngineRun run;
    run.scriptPath = scriptPath;
    run.assetSource = assetSource;
    run.assetProduct = assetProduct;
    run.assetDir = assetDir;
    run.cacheDir = cacheDir;
    ServicesGame game(run);

    setEnv("APEX_OFFSCREEN", "1");
    setEnv("APEX_BENCH", "180");
    setEnv("APEX_RENDERER", "cpu");
    setEnv("APEX_AUDIO", "0");
    setEnv("APEX_SHOT", nullptr);

    apex::Engine engine;
    apex::Config config;
    config.title = "ApexServicesCheck";
    config.width = 320u;
    config.height = 180u;
    config.renderWidth = 320u;
    config.renderHeight = 180u;
    config.entityCapacity = 64u;
    config.shadowQuality = 0u;
    config.arenaBytes = 24u * 1024u * 1024u;
    check(engine.init(config), "engine: init headless");
    check(engine.run(game), "engine: run completes");

    check(run.frames >= 12u && run.fixedSteps > 0u,
          "engine: fixed steps and frames ran");
    check(run.accessorsOptional, "engine: optional accessors null before enable");
    check(run.scriptReloads >= 1u, "engine: script hot reload observed");
    check(run.finalVersion == 1.0, "engine: reloaded script active");
    check(run.finalV2Updates > 0.0, "engine: reloaded on_update ran");
    check(run.scriptUpdates == run.fixedSteps && run.finalUpdates == run.fixedSteps,
          "engine: script on_update runs once per fixed step");
    check(!run.orderMismatch && run.finalOrderOk == run.fixedSteps,
          "engine: inputs phase runs before script phase each fixed step");
    check(run.scriptErrors == 0u, "engine: script host reported no errors");
    check(run.scriptTriggers >= 1u && run.finalTriggers >= 1.0,
          "engine: trigger event reached script");
    check(run.finalLastType >= 0.0 && run.finalLastType <= 2.0 &&
              run.finalTriggerEntity > 0.0 && run.finalOtherEntity > 0.0,
          "engine: trigger payload mapped to entity handles");
    check(run.bridgeActive && run.bridgeCreated != apex::physics::kInvalidBody,
          "engine: scene bridge created collider bodies");
    check(run.entityFell, "engine: dynamic body rewrote entity transform in fixed step");
    check(run.scriptWriteOk && run.assetWriteOk, "engine: test wrote v2 script and source png");
    check(run.finalRed < 0.2 && run.finalGreen > 0.7 && run.finalGreen > run.initialGreen,
          "engine: asset hot reload refreshed runtime texture");
    // The listener is queued every step; the mixer thread consumes it.
    check(run.audioCommandOk, "engine: audio listener path exercised");

    engine.shutdown();
    check(engine.physics() == nullptr && engine.scripts() == nullptr,
          "engine: optional accessors null after shutdown");
}

} // namespace

int main()
{
    std::error_code ec;
    std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec) {
        base = ".";
    }
    const std::filesystem::path root = base / "apex_services_check_tmp";
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);

    const std::string scriptPath = (root / "game.apexscript").string();
    const std::filesystem::path assetDirPath = root / "asset_src";
    const std::filesystem::path cacheDirPath = root / "asset_cache";
    std::filesystem::create_directories(assetDirPath, ec);
    const std::string assetSource = (assetDirPath / "tex.png").string();
    const std::vector<u8> initialPng = makeStoredPng(2u, 2u, 200u, 30u, 10u, 255u);
    check(writeBytes(assetSource, initialPng.data(), initialPng.size()),
          "setup: write initial source png");
    check(writeText(scriptPath, kScriptV1), "setup: write initial script");

    apex::assets::CookOptions options;
    options.cacheDir = cacheDirPath.string();
    apex::assets::Cooker cooker;
    check(cooker.init(assetDirPath.string().c_str(), options), "setup: cooker init");
    const apex::assets::CookReport report =
        cooker.cookDirectory(assetDirPath.string().c_str());
    check(report.failed == 0u && !report.files.empty() && report.files[0].ok,
          "setup: initial cook");
    const std::string assetProduct =
        report.files.empty() ? std::string() : report.files[0].product;
    check(!assetProduct.empty(), "setup: cooked texture product exists");

    testBridgeAndHost(scriptPath);
    testEngine(scriptPath, assetDirPath.string(), cacheDirPath.string(), assetSource,
               assetProduct);

    setEnv("APEX_BENCH", nullptr);
    setEnv("APEX_OFFSCREEN", nullptr);
    std::filesystem::remove_all(root, ec);

    if (failures == 0) {
        std::printf("[services check] OK: %d checks passed\n", passes);
        return 0;
    }
    std::printf("[services check] %d failed, %d passed\n", failures, passes);
    return 1;
}
