// ApexSceneV2Check: headless checks for the hierarchical scene model.
//
// Covers generational entities, parent/child transforms, typed components,
// queries, the command buffer, prefabs with overrides and refresh, text and
// binary round-trip, the legacy scene format, and a 10 000 entity load/save.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "apex/Renderbud.h"
#include "core/arena.h"

namespace {

using namespace apex;

int failures = 0;

void check(bool condition, const char *what) noexcept
{
    if (!condition) {
        std::fprintf(stderr, "[scene check] FAIL: %s\n", what);
        ++failures;
    }
}

bool near(f32 a, f32 b, f32 eps = 1.0e-4f) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool nearVec(Vec3 a, Vec3 b, f32 eps = 1.0e-4f) noexcept
{
    return near(a.x, b.x, eps) && near(a.y, b.y, eps) && near(a.z, b.z, eps);
}

void copyName(char *dst, usize cap, const char *src) noexcept
{
    std::snprintf(dst, cap, "%s", src != nullptr ? src : "");
}

void testHierarchy() noexcept
{
    memory::ArenaAllocator arena(8u * 1024u * 1024u);
    World world;
    check(world.init(arena, 256), "hierarchy world init");

    const Entity root = world.createEntity();
    world.setName(root, "root");
    world.setPosition(root, Vec3(10.0f, 0.0f, 0.0f));
    world.setRotationY(root, kPi * 0.5f);
    world.setScale(root, Vec3(2.0f));

    const Entity child = world.createEntity();
    world.setName(child, "child");
    world.setLocalPosition(child, Vec3(1.0f, 0.0f, 0.0f));
    check(world.setParent(child, root), "set parent");
    check(world.parentOf(child) == root, "parentOf");
    check(world.firstChild(root) == child, "firstChild");

    const Entity grand = world.createEntity();
    world.setName(grand, "grand");
    world.setLocalPosition(grand, Vec3(0.0f, 0.0f, 1.0f));
    check(world.setParent(grand, child), "set grandchild parent");
    check(world.isDescendantOf(grand, root), "isDescendantOf");

    world.updateTransforms();
    check(nearVec(world.worldPosition(child), Vec3(10.0f, 0.0f, -2.0f)),
          "child world position");
    check(nearVec(world.worldPosition(grand), Vec3(12.0f, 0.0f, -2.0f)),
          "grandchild world position");

    // A cycle is refused.
    check(!world.setParent(root, grand), "cycle refused");
    check(world.parentOf(root) == Entity::invalid(), "root stays root");

    // Reparent the grandchild directly under the root.
    check(world.setParent(grand, root), "reparent grandchild");
    world.updateTransforms();
    check(nearVec(world.worldPosition(grand), Vec3(12.0f, 0.0f, 0.0f)),
          "reparented world position");

    // Destroying a parent destroys its descendants; the handle is stale.
    const Entity doomed = world.createEntity();
    const Entity doomedChild = world.createEntity();
    check(world.setParent(doomedChild, doomed), "doomed child parent");
    const u32 oldGeneration = doomed.generation;
    const u32 oldChildGeneration = doomedChild.generation;
    world.destroyEntity(doomed);
    check(!world.isValid(doomed), "destroyed handle invalid");
    check(!world.isValid(doomedChild), "destroyed child handle invalid");
    const Entity reused = world.createEntity();
    const Entity reused2 = world.createEntity();
    check((reused.index == doomed.index || reused.index == doomedChild.index) &&
              (reused2.index == doomed.index || reused2.index == doomedChild.index) &&
              reused.index != reused2.index,
          "slots reused");
    check(reused.generation != oldGeneration && reused.generation != oldChildGeneration,
          "generation changed on reuse");
    check(!world.isValid(doomed), "old generation stays invalid");

    // Local rotation quaternion round-trip.
    const Entity spin = world.createEntity();
    world.setLocalRotation(spin, quatFromAxisAngle(Vec3(0.0f, 1.0f, 0.0f), 0.7f));
    const Quat q = world.localRotationQuat(spin);
    check(near(q.y, std::sin(0.35f), 1.0e-4f) && near(q.w, std::cos(0.35f), 1.0e-4f),
          "quaternion local rotation");
}

void testComponentsAndCommands() noexcept
{
    memory::ArenaAllocator arena(8u * 1024u * 1024u);
    World world;
    check(world.init(arena, 128), "components world init");

    const Entity a = world.createEntity();
    const Entity b = world.createEntity();
    const Entity c = world.createEntity();
    world.setName(a, "a");
    world.setName(b, "b");
    world.setName(c, "c");

    check(world.addComponent<scene::RenderComponent>(a), "add render a");
    check(world.addComponent<scene::RenderComponent>(b), "add render b");
    check(world.addComponent<scene::ColliderComponent>(a), "add collider a");
    check(world.addComponent<scene::LightComponent>(a), "add light a");
    world.setScript(a, "spin");
    check(world.hasComponent<scene::RenderComponent>(a), "has render");
    check(world.hasComponent<scene::ColliderComponent>(a), "has collider");
    check(world.hasComponent<scene::LightComponent>(a), "has light");
    check(world.hasComponent<scene::ScriptComponent>(a), "has script");
    check(std::strcmp(world.scriptAt(a), "spin") == 0, "script name");

    check(world.countWith<scene::RenderComponent>() == 2u, "query render count");
    check(world.countWith<scene::TransformComponent, scene::RenderComponent>() == 2u,
          "query transform+render count");
    check(world.countWith<scene::ColliderComponent>() == 1u, "query collider count");

    u32 visited = 0;
    world.forEach<scene::TransformComponent, scene::RenderComponent>(
        [&](Entity entity, scene::TransformComponent &t, scene::RenderComponent &r) {
            ++visited;
            t.position.x += 1.0f;
            r.color = packColor(Vec3(1.0f, 0.0f, 0.0f));
            (void)entity;
        });
    check(visited == 2u, "forEach visits matching entities");
    check(near(world.localPosition(a).x, 1.0f) && near(world.localPosition(b).x, 1.0f),
          "forEach mutates components");

    // Command buffer: structural changes are deferred until flush. The buffer
    // holds 8192 commands (about 2 MiB), too large for the default 1 MiB
    // Windows stack, so keep it in static storage.
    static scene::CommandBuffer commands;
    commands.clear();
    check(commands.spawn(Mesh::Box, Vec3(3.0f, 4.0f, 5.0f), Vec3(1.0f)), "queue spawn");
    check(commands.addComponent(c, scene::kComponentCollider), "queue add collider");
    check(commands.removeComponent(b, scene::kComponentRender), "queue remove render");
    check(commands.setParent(c, a), "queue set parent");
    scene::TransformComponent moved;
    moved.position = Vec3(7.0f, 8.0f, 9.0f);
    check(commands.setLocalTransform(c, moved), "queue transform");
    check(commands.destroy(b), "queue destroy");
    check(world.isValid(b), "destroy is deferred");
    check(commands.flush(world) == 6u, "flush applies all commands");
    check(!world.isValid(b), "destroy applied");
    check(world.hasComponent<scene::ColliderComponent>(c), "collider added");
    check(world.parentOf(c) == a, "parent applied");
    check(nearVec(world.localPosition(c), Vec3(7.0f, 8.0f, 9.0f)), "transform applied");
    check(commands.lastSpawned().valid(), "spawn applied");
    check(world.aliveCount() == 3u, "spawn added one entity");
}

void testPrefabs() noexcept
{
    memory::ArenaAllocator arena(8u * 1024u * 1024u);
    World world;
    check(world.init(arena, 256), "prefab world init");

    scene::PrefabLibrary lib;
    scene::Prefab crate{};
    copyName(crate.name, sizeof(crate.name), "crate");
    crate.nodeCount = 2;
    copyName(crate.nodes[0].name, sizeof(crate.nodes[0].name), "crate");
    crate.nodes[0].parent = -1;
    crate.nodes[0].hasRender = false;
    copyName(crate.nodes[1].name, sizeof(crate.nodes[1].name), "lid");
    crate.nodes[1].parent = 0;
    crate.nodes[1].hasRender = true;
    crate.nodes[1].render.mesh = Mesh::Box;
    crate.nodes[1].render.texture = Texture::Wood;
    crate.nodes[1].render.color = packColor(Vec3(0.7f, 0.5f, 0.3f));
    crate.nodes[1].transform.position = Vec3(0.0f, 1.0f, 0.0f);
    crate.nodes[1].transform.scale = Vec3(1.0f, 0.2f, 1.0f);
    crate.nodes[1].hasCollider = true;
    crate.nodes[1].collider.shape = scene::ColliderComponent::Shape::Box;
    crate.nodes[1].collider.halfExtents = Vec3(0.5f, 0.1f, 0.5f);
    check(lib.add(crate), "add crate prefab");

    scene::Prefab stack{};
    copyName(stack.name, sizeof(stack.name), "stack");
    stack.nodeCount = 2;
    copyName(stack.nodes[0].name, sizeof(stack.nodes[0].name), "stack");
    stack.nodes[0].parent = -1;
    stack.nodes[0].hasRender = false;
    copyName(stack.nodes[1].name, sizeof(stack.nodes[1].name), "crateSlot");
    stack.nodes[1].parent = 0;
    stack.nodes[1].hasRender = false;
    stack.nodes[1].transform.position = Vec3(0.0f, 2.0f, 0.0f);
    copyName(stack.nodes[1].nestedPrefab, sizeof(stack.nodes[1].nestedPrefab), "crate");
    check(lib.add(stack), "add nested prefab");

    scene::PrefabOverride ov{};
    ov.node = 0;
    ov.fields = scene::kOverridePosition;
    ov.transform.position = Vec3(5.0f, 0.0f, 0.0f);
    Entity nodes[2]{};
    const Entity root = lib.instantiate(world, "crate", Entity::invalid(), &ov, 1u, nodes, 2u);
    check(root.valid() && nodes[1].valid(), "instantiate crate");
    check(world.parentOf(nodes[1]) == root, "prefab child parent");
    world.updateTransforms();
    check(nearVec(world.worldPosition(nodes[1]), Vec3(5.0f, 1.0f, 0.0f)),
          "prefab child world position");
    check(world.colliderAt(nodes[1]) != nullptr, "prefab collider copied");
    check(world.prefabIdAt(root.index) == lib.indexOf("crate"), "prefab metadata");

    // Override the child colour on a second instance.
    scene::PrefabOverride colorOv{};
    colorOv.node = 1;
    colorOv.fields = scene::kOverrideColor;
    colorOv.render.color = packColor(Vec3(0.1f, 0.9f, 0.2f));
    Entity nodes2[2]{};
    const Entity root2 = lib.instantiate(world, "crate", Entity::invalid(), nullptr, 0u, nodes2, 2u);
    check(root2.valid(), "instantiate second crate");
    const Entity root3 = lib.instantiate(world, "crate", Entity::invalid(), &colorOv, 1u, nodes2, 2u);
    check(root3.valid(), "instantiate overridden crate");
    const u32 overriddenColor = world.colorAt(nodes2[1].index);

    // Edit the prefab: non-overridden fields propagate, overridden ones stay.
    scene::Prefab *mutableCrate = lib.findMutable("crate");
    check(mutableCrate != nullptr, "findMutable");
    if (mutableCrate != nullptr) {
        mutableCrate->nodes[1].render.color = packColor(Vec3(0.2f, 0.3f, 0.4f));
        mutableCrate->nodes[1].transform.position = Vec3(0.0f, 1.5f, 0.0f);
    }
    const u32 refreshed = lib.refreshInstances(world);
    check(refreshed >= 6u, "refresh updates prefab instances");
    check(world.colorAt(nodes[1].index) == packColor(Vec3(0.2f, 0.3f, 0.4f)),
          "prefab edit propagates to non-overridden instance");
    check(world.colorAt(nodes2[1].index) == overriddenColor,
          "prefab edit keeps colour override");
    check(near(world.localPosition(nodes[1]).y, 1.5f), "prefab edit propagates transform");
    check(near(world.localPosition(root).x, 5.0f), "prefab edit keeps position override");

    // Nested prefab: stack root -> crateSlot -> crate root -> lid.
    const Entity stackRoot = lib.instantiate(world, "stack", Entity::invalid());
    check(stackRoot.valid(), "instantiate nested prefab");
    const Entity slot = world.firstChild(stackRoot);
    check(slot.valid(), "nested slot exists");
    const Entity nestedRoot = world.firstChild(slot);
    check(nestedRoot.valid(), "nested crate root exists");
    const Entity nestedLid = world.firstChild(nestedRoot);
    check(nestedLid.valid(), "nested crate lid exists");
    world.updateTransforms();
    check(nearVec(world.worldPosition(nestedLid), Vec3(0.0f, 3.5f, 0.0f)),
          "nested prefab world position");
}

bool compareWorlds(const World &a, const World &b, bool compareAnimation = true) noexcept
{
    if (a.aliveCount() != b.aliveCount()) {
        return false;
    }
    u32 slotB = 0;
    for (u32 slotA = 0; slotA < a.count(); ++slotA) {
        if (!a.isAlive(slotA)) {
            continue;
        }
        while (slotB < b.count() && !b.isAlive(slotB)) {
            ++slotB;
        }
        if (slotB >= b.count()) {
            return false;
        }
        const Entity ea = a.entityAt(slotA);
        const Entity eb = b.entityAt(slotB);
        if (std::strcmp(a.nameOf(ea), b.nameOf(eb)) != 0) {
            return false;
        }
        const Entity pa = a.parentOf(ea);
        const Entity pb = b.parentOf(eb);
        if (std::strcmp(a.nameOf(pa), b.nameOf(pb)) != 0) {
            return false;
        }
        const scene::TransformComponent &ta = a.localTransform(ea);
        const scene::TransformComponent &tb = b.localTransform(eb);
        if (!nearVec(ta.position, tb.position) || !nearVec(ta.rotation, tb.rotation) ||
            !nearVec(ta.scale, tb.scale)) {
            return false;
        }
        if (a.hasRenderAt(slotA) != b.hasRenderAt(slotB)) {
            return false;
        }
        if (a.hasRenderAt(slotA)) {
            if (a.meshAt(slotA) != b.meshAt(slotB) || a.textureAt(slotA) != b.textureAt(slotB) ||
                a.colorAt(slotA) != b.colorAt(slotB) ||
                !near(a.roughnessAt(slotA), b.roughnessAt(slotB)) ||
                !near(a.metallicAt(slotA), b.metallicAt(slotB)) ||
                !nearVec(a.emissiveAt(slotA), b.emissiveAt(slotB))) {
                return false;
            }
        }
        const scene::ColliderComponent *ca = a.colliderAt(ea);
        const scene::ColliderComponent *cb = b.colliderAt(eb);
        if ((ca == nullptr) != (cb == nullptr)) {
            return false;
        }
        if (ca != nullptr) {
            if (ca->shape != cb->shape || !nearVec(ca->halfExtents, cb->halfExtents) ||
                !near(ca->radius, cb->radius) || !near(ca->height, cb->height) ||
                ca->trigger != cb->trigger) {
                return false;
            }
        }
        const scene::LightComponent *la = a.lightComponentAt(ea);
        const scene::LightComponent *lb = b.lightComponentAt(eb);
        if ((la == nullptr) != (lb == nullptr)) {
            return false;
        }
        if (la != nullptr) {
            if (la->type != lb->type || !nearVec(la->color, lb->color) ||
                !near(la->intensity, lb->intensity) || !near(la->range, lb->range) ||
                !near(la->innerAngle, lb->innerAngle) || !near(la->outerAngle, lb->outerAngle)) {
                return false;
            }
        }
        if (std::strcmp(a.scriptAt(ea), b.scriptAt(eb)) != 0) {
            return false;
        }
        if (compareAnimation) {
            const scene::AnimationComponent *aa = a.animationAt(ea);
            const scene::AnimationComponent *ab = b.animationAt(eb);
            if ((aa == nullptr) != (ab == nullptr)) {
                return false;
            }
            if (aa != nullptr) {
                if (aa->clipCount != ab->clipCount) {
                    return false;
                }
                for (u32 c = 0; c < aa->clipCount && c < scene::kMaxAnimationClips; ++c) {
                    const scene::AnimationClip &ca = aa->clips[c];
                    const scene::AnimationClip &cb = ab->clips[c];
                    if (std::strcmp(ca.name, cb.name) != 0 ||
                        !near(ca.duration, cb.duration) || ca.loop != cb.loop ||
                        ca.keyCount != cb.keyCount) {
                        return false;
                    }
                    for (u32 k = 0; k < ca.keyCount && k < scene::kMaxAnimationKeys; ++k) {
                        const scene::AnimationKey &ka = ca.keys[k];
                        const scene::AnimationKey &kb = cb.keys[k];
                        if (!near(ka.time, kb.time) ||
                            !nearVec(ka.transform.position, kb.transform.position) ||
                            !nearVec(ka.transform.rotation, kb.transform.rotation) ||
                            !nearVec(ka.transform.scale, kb.transform.scale)) {
                            return false;
                        }
                    }
                }
            }
        }
        ++slotB;
    }
    return true;
}

void testRoundTrip() noexcept
{
    memory::ArenaAllocator arena(16u * 1024u * 1024u);
    World source;
    check(source.init(arena, 256), "round-trip source init");

    const Entity root = source.createEntity();
    source.setName(root, "root");
    source.setLocalPosition(root, Vec3(1.5f, 2.5f, -3.5f));
    source.setRotationY(root, 0.6f);
    source.setScale(root, Vec3(2.0f, 3.0f, 4.0f));

    const Entity child = source.createEntity();
    source.setName(child, "child");
    source.setLocalPosition(child, Vec3(-1.0f, 0.5f, 2.0f));
    source.setRotationX(child, 0.25f);
    source.setRotationZ(child, -0.4f);
    source.setScale(child, Vec3(0.5f, 0.75f, 1.25f));
    check(source.setParent(child, root), "round-trip parent");
    scene::RenderComponent render;
    render.mesh = Mesh::Sphere;
    render.texture = Texture::Brick;
    render.color = packColor(Vec3(0.8f, 0.4f, 0.2f));
    render.roughness = 0.33f;
    render.metallic = 0.7f;
    render.emissive = Vec3(0.1f, 0.2f, 0.3f);
    source.setRenderRaw(child, render);
    scene::ColliderComponent collider;
    collider.shape = scene::ColliderComponent::Shape::Capsule;
    collider.radius = 0.4f;
    collider.height = 1.8f;
    collider.trigger = true;
    source.setColliderRaw(child, collider);
    source.setScriptRaw(child, "spin");

    // Node animation: two clips on the child, the first with two keys.
    scene::AnimationComponent animation;
    animation.clipCount = 2u;
    std::snprintf(animation.clips[0].name, sizeof(animation.clips[0].name), "%s", "Walk");
    animation.clips[0].duration = 2.0f;
    animation.clips[0].loop = true;
    animation.clips[0].keyCount = 2u;
    animation.clips[0].keys[0].time = 0.0f;
    animation.clips[0].keys[0].transform.position = Vec3(0.0f, 0.0f, 0.0f);
    animation.clips[0].keys[0].transform.scale = Vec3(1.0f);
    animation.clips[0].keys[1].time = 2.0f;
    animation.clips[0].keys[1].transform.position = Vec3(1.0f, 2.0f, 3.0f);
    animation.clips[0].keys[1].transform.rotation = Vec3(0.25f, 0.5f, 0.75f);
    animation.clips[0].keys[1].transform.scale = Vec3(2.0f, 2.0f, 2.0f);
    std::snprintf(animation.clips[1].name, sizeof(animation.clips[1].name), "%s", "Pulse");
    animation.clips[1].duration = 0.5f;
    animation.clips[1].loop = false;
    animation.clips[1].keyCount = 1u;
    animation.clips[1].keys[0].time = 0.0f;
    animation.clips[1].keys[0].transform = scene::TransformComponent{};
    source.setAnimationRaw(child, animation);

    const Entity lightEntity = source.createEntity();
    source.setName(lightEntity, "sun");
    source.setLocalPosition(lightEntity, Vec3(0.0f, 10.0f, 0.0f));
    scene::LightComponent light;
    light.type = renderer::LightType::Spot;
    light.color = Vec3(1.0f, 0.9f, 0.8f);
    light.intensity = 3.0f;
    light.range = 25.0f;
    light.innerAngle = 0.3f;
    light.outerAngle = 0.7f;
    source.setLightRaw(lightEntity, light);

    const char *textPath = "apex_scene_roundtrip.apex";
    const char *binPath = "apex_scene_roundtrip.apxs";
    scene::SceneError error;
    check(scene::saveSceneText(source, textPath, "roundtrip", &error), "save text");
    World loadedText;
    check(loadedText.init(arena, 256), "round-trip text world init");
    scene::SceneInfo info;
    check(scene::loadSceneText(loadedText, textPath, &info, &error), "load text");
    check(info.version == 2u && info.entities == 3u, "text info");
    check(compareWorlds(source, loadedText), "text round-trip identical");
    {
        const Entity loadedChild = loadedText.entityAt(1u);
        const scene::AnimationComponent *loadedAnim = loadedText.animationAt(loadedChild);
        check(loadedAnim != nullptr && loadedAnim->clipCount == 2u &&
                  loadedAnim->clips[0].keyCount == 2u &&
                  std::strcmp(loadedAnim->clips[0].name, "Walk") == 0,
              "text round-trip keeps animation clips");
    }

    check(scene::saveSceneBinary(source, binPath, "roundtrip", &error), "save binary");
    World loadedBin;
    check(loadedBin.init(arena, 256), "round-trip binary world init");
    check(scene::loadSceneBinary(loadedBin, binPath, &info, &error), "load binary");
    check(info.version == 2u && info.entities == 3u, "binary info");
    check(compareWorlds(source, loadedBin, false), "binary round-trip identical");
    check(loadedBin.animationAt(loadedBin.entityAt(1u)) == nullptr,
          "binary record excludes animation (220-byte layout)");

    // Legacy one-line format still loads.
    World legacy;
    check(legacy.init(arena, 64), "legacy world init");
    const char *legacyText = "# old scene\nbox 0 1 0 2 2 2 brick .9 .5 .4\nsphere 3 2 1 1 1 1 metal\n";
    scene::SceneInfo legacyInfo;
    check(scene::parseSceneText(legacy, legacyText,
                                static_cast<u32>(std::strlen(legacyText)), &legacyInfo, &error),
          "legacy parse");
    check(legacyInfo.version == 1u && legacyInfo.entities == 2u, "legacy entity count");
    check(legacy.meshAt(0) == Mesh::Box && legacy.textureAt(0) == Texture::Brick,
          "legacy fields");

    // Strict v2 error carries line and column.
    World bad;
    check(bad.init(arena, 32), "bad world init");
    const char *badText = "scene \"bad\" version 2\nentity 1 \"a\" parent 0\n  mesh nope material white\n";
    scene::SceneError badError;
    check(!scene::parseSceneText(bad, badText, static_cast<u32>(std::strlen(badText)), nullptr,
                                 &badError),
          "bad v2 rejected");
    check(badError.line == 3u && badError.column > 0u, "error line and column");

    std::remove(textPath);
    std::remove(binPath);
}

void testTenThousand() noexcept
{
    constexpr u32 kCount = 10000u;
    memory::ArenaAllocator arena(64u * 1024u * 1024u);
    World world;
    check(world.init(arena, World::kMaxEntities), "10k world init");

    const Entity root = world.createEntity();
    world.setName(root, "root");
    for (u32 i = 1; i < kCount; ++i) {
        const Entity entity = world.createEntity();
        if (!entity.valid()) {
            check(false, "10k create entity");
            break;
        }
        char name[32];
        std::snprintf(name, sizeof(name), "e%u", static_cast<unsigned>(i));
        world.setName(entity, name);
        world.setLocalPosition(entity, Vec3(static_cast<f32>(i % 100u),
                                            static_cast<f32>(i / 100u), 0.0f));
        check(world.setParent(entity, root), "10k parent");
        scene::RenderComponent render;
        render.mesh = static_cast<Mesh>(i % 4u);
        render.texture = static_cast<Texture>(i % 8u);
        render.color = packColor(Vec3(0.5f, 0.6f, 0.7f));
        world.setRenderRaw(entity, render);
    }
    check(world.aliveCount() == kCount, "10k alive count");
    world.updateTransforms();
    const Entity last = world.entityAt(kCount - 1u);
    check(nearVec(world.worldPosition(last), Vec3(99.0f, 99.0f, 0.0f)),
          "10k hierarchy world position");

    const char *textPath = "apex_scene_10k.apex";
    const char *binPath = "apex_scene_10k.apxs";
    scene::SceneError error;
    using clock = std::chrono::steady_clock;

    const auto saveTextStart = clock::now();
    const bool savedText = scene::saveSceneText(world, textPath, "tenk", &error);
    const double saveTextMs =
        std::chrono::duration<double, std::milli>(clock::now() - saveTextStart).count();
    check(savedText, "10k save text");

    World loadedText;
    check(loadedText.init(arena, World::kMaxEntities), "10k text world init");
    const auto loadTextStart = clock::now();
    const bool loadedTextOk = scene::loadSceneText(loadedText, textPath, nullptr, &error);
    const double loadTextMs =
        std::chrono::duration<double, std::milli>(clock::now() - loadTextStart).count();
    check(loadedTextOk, "10k load text");
    check(loadedText.aliveCount() == kCount, "10k text count");
    check(compareWorlds(world, loadedText), "10k text round-trip identical");

    const auto saveBinStart = clock::now();
    const bool savedBin = scene::saveSceneBinary(world, binPath, "tenk", &error);
    const double saveBinMs =
        std::chrono::duration<double, std::milli>(clock::now() - saveBinStart).count();
    check(savedBin, "10k save binary");

    World loadedBin;
    check(loadedBin.init(arena, World::kMaxEntities), "10k binary world init");
    const auto loadBinStart = clock::now();
    const bool loadedBinOk = scene::loadSceneBinary(loadedBin, binPath, nullptr, &error);
    const double loadBinMs =
        std::chrono::duration<double, std::milli>(clock::now() - loadBinStart).count();
    check(loadedBinOk, "10k load binary");
    check(loadedBin.aliveCount() == kCount, "10k binary count");
    check(compareWorlds(world, loadedBin), "10k binary round-trip identical");

    std::printf("[scene check] 10k: text save %.1f ms, load %.1f ms | binary save %.1f ms, "
                "load %.1f ms\n",
                saveTextMs, loadTextMs, saveBinMs, loadBinMs);
    check(loadTextMs < 1000.0, "10k text load under 1 s");
    check(loadBinMs < 1000.0, "10k binary load under 1 s");

    std::remove(textPath);
    std::remove(binPath);
}

} // namespace

int main()
{
    testHierarchy();
    testComponentsAndCommands();
    testPrefabs();
    testRoundTrip();
    testTenThousand();

    if (failures == 0) {
        std::printf("[scene check] hierarchy, components, commands, prefabs, round-trip, "
                    "10k entities: all rules ok\n");
        return 0;
    }
    std::printf("[scene check] %d failure(s)\n", failures);
    return 1;
}
