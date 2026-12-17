// Headless physics check: reproducible scenarios, determinism at fixed thread
// counts, anti-tunneling, constraints, character controller, raycasts, triggers,
// static mesh and grid/BVH broadphase parity.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

#include "animation/ragdoll.h"
#include "animation/skeleton.h"
#include "physics/character.h"
#include "physics/physics_world.h"

namespace {

using namespace apex;
using namespace apex::physics;
using namespace apex::animation;

u32 gFailures = 0;
u32 gChecks = 0;

void check(bool condition, const char *name) noexcept
{
    ++gChecks;
    if (!condition) {
        ++gFailures;
        std::printf("FAIL: %s\n", name);
    }
}

bool near(f32 a, f32 b, f32 epsilon) noexcept
{
    return std::fabs(a - b) <= epsilon;
}

BodyDesc staticBox(Vec3 halfExtents, Vec3 position) noexcept
{
    BodyDesc desc;
    desc.type = BodyType::Static;
    desc.shape = Shape::box(halfExtents);
    desc.position = position;
    desc.friction = 0.8f;
    return desc;
}

BodyDesc dynamicSphere(f32 radius, Vec3 position) noexcept
{
    BodyDesc desc;
    desc.type = BodyType::Dynamic;
    desc.shape = Shape::sphere(radius);
    desc.position = position;
    desc.mass = 1.0f;
    desc.friction = 0.5f;
    return desc;
}

BodyDesc dynamicBox(Vec3 halfExtents, Vec3 position) noexcept
{
    BodyDesc desc;
    desc.type = BodyType::Dynamic;
    desc.shape = Shape::box(halfExtents);
    desc.position = position;
    desc.mass = 1.0f;
    desc.friction = 0.5f;
    return desc;
}

void testFreeFall() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    BodyDesc desc = dynamicSphere(0.5f, Vec3(0.0f, 10.0f, 0.0f));
    const BodyId id = world.addBody(desc);
    const f32 dt = 1.0f / 60.0f;
    for (int i = 0; i < 60; ++i) {
        world.step(dt);
    }
    const Body *body = world.body(id);
    check(body != nullptr, "free fall body exists");
    if (body != nullptr) {
        const f32 expected = 10.0f - 0.5f * 9.81f * 1.0f * 1.0f;
        check(near(body->position.y, expected, 0.35f), "free fall position");
        check(near(body->linearVelocity.y, -9.81f, 0.2f), "free fall velocity");
    }
}

void testSphereCollision() noexcept
{
    PhysicsWorld world;
    PhysicsConfig config;
    config.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)world.init(config);
    BodyDesc a = dynamicSphere(0.5f, Vec3(-0.6f, 0.0f, 0.0f));
    a.linearVelocity = Vec3(1.0f, 0.0f, 0.0f);
    a.restitution = 0.8f;
    BodyDesc b = dynamicSphere(0.5f, Vec3(0.6f, 0.0f, 0.0f));
    b.linearVelocity = Vec3(-1.0f, 0.0f, 0.0f);
    b.restitution = 0.8f;
    const BodyId idA = world.addBody(a);
    const BodyId idB = world.addBody(b);
    for (int i = 0; i < 60; ++i) {
        world.step(1.0f / 60.0f);
    }
    const Body *bodyA = world.body(idA);
    const Body *bodyB = world.body(idB);
    check(bodyA != nullptr && bodyB != nullptr, "sphere collision bodies exist");
    if (bodyA != nullptr && bodyB != nullptr) {
        const f32 distance = length(bodyB->position - bodyA->position);
        check(distance >= 0.98f, "sphere collision separates");
        check(bodyA->linearVelocity.x < 0.0f, "sphere A rebounds");
        check(bodyB->linearVelocity.x > 0.0f, "sphere B rebounds");
    }
}

void testBoxOnGround() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    (void)world.addBody(staticBox(Vec3(10.0f, 0.5f, 10.0f), Vec3(0.0f, -0.5f, 0.0f)));
    const BodyId box = world.addBody(dynamicBox(Vec3(0.5f, 0.5f, 0.5f), Vec3(0.0f, 1.0f, 0.0f)));
    for (int i = 0; i < 120; ++i) {
        world.step(1.0f / 60.0f);
    }
    const Body *body = world.body(box);
    check(body != nullptr, "box on ground exists");
    if (body != nullptr) {
        check(near(body->position.y, 0.5f, 0.08f), "box rests on ground");
        check(std::fabs(body->linearVelocity.y) < 0.2f, "box settles vertically");
    }
}

void testStacking() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    (void)world.addBody(staticBox(Vec3(10.0f, 0.5f, 10.0f), Vec3(0.0f, -0.5f, 0.0f)));
    const BodyId b0 = world.addBody(dynamicBox(Vec3(0.5f, 0.5f, 0.5f), Vec3(0.0f, 0.55f, 0.0f)));
    const BodyId b1 = world.addBody(dynamicBox(Vec3(0.5f, 0.5f, 0.5f), Vec3(0.0f, 1.55f, 0.0f)));
    const BodyId b2 = world.addBody(dynamicBox(Vec3(0.5f, 0.5f, 0.5f), Vec3(0.0f, 2.55f, 0.0f)));
    for (int i = 0; i < 180; ++i) {
        world.step(1.0f / 60.0f);
    }
    const Body *p0 = world.body(b0);
    const Body *p1 = world.body(b1);
    const Body *p2 = world.body(b2);
    check(p0 != nullptr && p1 != nullptr && p2 != nullptr, "stack bodies exist");
    if (p0 != nullptr && p1 != nullptr && p2 != nullptr) {
        check(near(p0->position.y, 0.5f, 0.12f), "stack bottom");
        check(near(p1->position.y, 1.5f, 0.18f), "stack middle");
        check(near(p2->position.y, 2.5f, 0.24f), "stack top");
        check(p1->position.y > p0->position.y + 0.8f, "stack middle above bottom");
        check(p2->position.y > p1->position.y + 0.8f, "stack top above middle");
    }
}

void testCapsuleOnGround() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    (void)world.addBody(staticBox(Vec3(10.0f, 0.5f, 10.0f), Vec3(0.0f, -0.5f, 0.0f)));
    BodyDesc desc;
    desc.type = BodyType::Dynamic;
    desc.shape = Shape::capsule(0.4f, 0.6f);
    desc.position = Vec3(0.0f, 2.0f, 0.0f);
    desc.mass = 1.0f;
    const BodyId id = world.addBody(desc);
    for (int i = 0; i < 180; ++i) {
        world.step(1.0f / 60.0f);
    }
    const Body *body = world.body(id);
    check(body != nullptr, "capsule exists");
    if (body != nullptr) {
        check(near(body->position.y, 1.0f, 0.08f), "capsule rests on ground");
    }
}

void testTunneling() noexcept
{
    PhysicsWorld world;
    PhysicsConfig config;
    config.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)world.init(config);
    (void)world.addBody(staticBox(Vec3(0.05f, 5.0f, 5.0f), Vec3(0.0f, 0.0f, 0.0f)));
    BodyDesc bullet = dynamicSphere(0.2f, Vec3(-5.0f, 0.0f, 0.0f));
    bullet.linearVelocity = Vec3(200.0f, 0.0f, 0.0f);
    bullet.restitution = 0.0f;
    const BodyId id = world.addBody(bullet);
    world.step(1.0f / 60.0f);
    const Body *body = world.body(id);
    check(body != nullptr, "tunneling body exists");
    if (body != nullptr) {
        check(body->position.x < 0.2f, "fast sphere does not tunnel through wall");
        check(body->position.x > -5.0f, "fast sphere moves forward");
    }
}

void testMeshGround() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    std::vector<Triangle> triangles;
    triangles.push_back(Triangle{Vec3(-10.0f, 0.0f, -10.0f), Vec3(10.0f, 0.0f, -10.0f),
                                 Vec3(10.0f, 0.0f, 10.0f)});
    triangles.push_back(Triangle{Vec3(-10.0f, 0.0f, -10.0f), Vec3(10.0f, 0.0f, 10.0f),
                                 Vec3(-10.0f, 0.0f, 10.0f)});
    BodyDesc mesh;
    mesh.type = BodyType::Static;
    mesh.shape = Shape::mesh(triangles);
    mesh.friction = 0.8f;
    (void)world.addBody(mesh);
    const BodyId sphere = world.addBody(dynamicSphere(0.5f, Vec3(0.0f, 2.0f, 0.0f)));
    for (int i = 0; i < 180; ++i) {
        world.step(1.0f / 60.0f);
    }
    const Body *body = world.body(sphere);
    check(body != nullptr, "mesh sphere exists");
    if (body != nullptr) {
        check(near(body->position.y, 0.5f, 0.12f), "sphere rests on static mesh");
    }
    RaycastHit hit;
    check(world.raycast(Vec3(5.0f, 5.0f, 5.0f), Vec3(0.0f, -1.0f, 0.0f), 10.0f, hit),
          "mesh raycast hits");
    if (hit.body != kInvalidBody) {
        check(near(hit.distance, 5.0f, 0.05f), "mesh raycast distance");
        check(hit.normal.y > 0.9f, "mesh raycast normal");
    }
}

void testBroadphaseParity() noexcept
{
    std::vector<BroadphaseProxy> proxies;
    for (u32 i = 0; i < 24; ++i) {
        const f32 x = static_cast<f32>((i % 6) * 2.5f) - 7.0f;
        const f32 y = static_cast<f32>((i / 6) * 1.5f) - 2.0f;
        BroadphaseProxy proxy;
        proxy.id = i;
        proxy.aabb.min = Vec3(x, y, -1.0f);
        proxy.aabb.max = Vec3(x + 3.0f, y + 2.0f, 1.0f);
        proxies.push_back(proxy);
    }
    Broadphase grid;
    grid.setMode(BroadphaseMode::Grid);
    grid.setCellSize(1.5f);
    grid.build(proxies);
    Broadphase bvh;
    bvh.setMode(BroadphaseMode::BVH);
    bvh.build(proxies);
    std::vector<BroadphasePair> gridPairs;
    std::vector<BroadphasePair> bvhPairs;
    grid.pairs(gridPairs);
    bvh.pairs(bvhPairs);
    check(!gridPairs.empty(), "grid produces pairs");
    check(gridPairs.size() == bvhPairs.size(), "grid and BVH pair count");
    bool same = gridPairs.size() == bvhPairs.size();
    for (usize i = 0; same && i < gridPairs.size(); ++i) {
        same = gridPairs[i].a == bvhPairs[i].a && gridPairs[i].b == bvhPairs[i].b;
    }
    check(same, "grid and BVH pairs identical");
    std::vector<u32> gridQuery;
    std::vector<u32> bvhQuery;
    Aabb query;
    query.min = Vec3(-1.0f, -1.0f, -1.0f);
    query.max = Vec3(4.0f, 3.0f, 1.0f);
    grid.query(query, gridQuery);
    bvh.query(query, bvhQuery);
    check(gridQuery == bvhQuery, "grid and BVH query identical");
    check(grid.nodeCount() == 0u, "grid has no BVH nodes");
    check(bvh.nodeCount() > 0u, "BVH has nodes");
}

struct Snapshot {
    std::vector<Vec3> positions;
    std::vector<Vec3> velocities;
};

Snapshot runDeterminismScene(u32 threads, BroadphaseMode mode) noexcept
{
    PhysicsWorld world;
    PhysicsConfig config;
    config.threadCount = threads;
    config.broadphase = mode;
    (void)world.init(config);
    (void)world.addBody(staticBox(Vec3(10.0f, 0.5f, 10.0f), Vec3(0.0f, -0.5f, 0.0f)));
    (void)world.addBody(dynamicBox(Vec3(0.5f, 0.5f, 0.5f), Vec3(0.0f, 0.6f, 0.0f)));
    (void)world.addBody(dynamicSphere(0.4f, Vec3(0.2f, 1.8f, 0.1f)));
    (void)world.addBody(dynamicBox(Vec3(0.4f, 0.4f, 0.4f), Vec3(-0.3f, 2.8f, 0.0f)));
    for (int i = 0; i < 120; ++i) {
        world.step(1.0f / 60.0f);
    }
    Snapshot snapshot;
    for (u32 i = 0; i < 4; ++i) {
        const Body *body = world.body(i);
        if (body != nullptr) {
            snapshot.positions.push_back(body->position);
            snapshot.velocities.push_back(body->linearVelocity);
        }
    }
    return snapshot;
}

void testDeterminism() noexcept
{
    const Snapshot a = runDeterminismScene(1u, BroadphaseMode::BVH);
    const Snapshot b = runDeterminismScene(4u, BroadphaseMode::BVH);
    const Snapshot c = runDeterminismScene(1u, BroadphaseMode::Grid);
    check(a.positions.size() == b.positions.size(), "determinism sizes");
    bool same = a.positions.size() == b.positions.size();
    for (usize i = 0; same && i < a.positions.size(); ++i) {
        same = a.positions[i].x == b.positions[i].x && a.positions[i].y == b.positions[i].y &&
               a.positions[i].z == b.positions[i].z &&
               a.velocities[i].x == b.velocities[i].x &&
               a.velocities[i].y == b.velocities[i].y &&
               a.velocities[i].z == b.velocities[i].z;
    }
    check(same, "same result for thread counts 1 and 4");
    bool gridSame = a.positions.size() == c.positions.size();
    for (usize i = 0; gridSame && i < a.positions.size(); ++i) {
        gridSame = near(a.positions[i].x, c.positions[i].x, 1e-4f) &&
                   near(a.positions[i].y, c.positions[i].y, 1e-4f) &&
                   near(a.positions[i].z, c.positions[i].z, 1e-4f);
    }
    check(gridSame, "grid and BVH produce the same simulation");
}

void testConstraints() noexcept
{
    {
        PhysicsWorld world;
        (void)world.init();
        const BodyId anchor = world.addBody(staticBox(Vec3(0.2f, 0.2f, 0.2f), Vec3(0.0f, 3.0f, 0.0f)));
        const BodyId bob = world.addBody(dynamicSphere(0.3f, Vec3(0.0f, 1.0f, 0.0f)));
        ConstraintDesc desc;
        desc.type = ConstraintType::Distance;
        desc.bodyA = anchor;
        desc.bodyB = bob;
        desc.restLength = 2.0f;
        const ConstraintId cid = world.addConstraint(desc);
        check(cid != kInvalidConstraint, "distance constraint added");
        for (int i = 0; i < 120; ++i) {
            world.step(1.0f / 60.0f);
        }
        const Body *a = world.body(anchor);
        const Body *b = world.body(bob);
        if (a != nullptr && b != nullptr) {
            const f32 distance = length(b->position - a->position);
            check(near(distance, 2.0f, 0.15f), "distance constraint holds");
        }
    }
    {
        PhysicsWorld world;
        (void)world.init();
        const BodyId anchor = world.addBody(staticBox(Vec3(0.2f, 0.2f, 0.2f), Vec3(0.0f, 3.0f, 0.0f)));
        const BodyId box = world.addBody(dynamicBox(Vec3(0.4f, 0.4f, 0.4f), Vec3(0.0f, 2.0f, 0.0f)));
        ConstraintDesc desc;
        desc.type = ConstraintType::Hinge;
        desc.bodyA = anchor;
        desc.bodyB = box;
        desc.localAnchorB = Vec3(0.0f, 1.0f, 0.0f);
        desc.localAxisA = Vec3(0.0f, 0.0f, 1.0f);
        desc.localAxisB = Vec3(0.0f, 0.0f, 1.0f);
        (void)world.addConstraint(desc);
        for (int i = 0; i < 120; ++i) {
            world.step(1.0f / 60.0f);
        }
        const Body *a = world.body(anchor);
        const Body *b = world.body(box);
        if (a != nullptr && b != nullptr) {
            const Vec3 anchorB = b->position + rotate(b->rotation, desc.localAnchorB);
            check(length(anchorB - a->position) < 0.15f, "hinge anchor holds");
        }
    }
    {
        PhysicsWorld world;
        PhysicsConfig config;
        config.gravity = Vec3(0.0f, 0.0f, 0.0f);
        (void)world.init(config);
        const BodyId base = world.addBody(staticBox(Vec3(0.2f, 0.2f, 0.2f), Vec3(0.0f, 0.0f, 0.0f)));
        BodyDesc boxDesc = dynamicBox(Vec3(0.4f, 0.4f, 0.4f), Vec3(0.0f, 0.0f, 0.0f));
        boxDesc.linearVelocity = Vec3(2.0f, 0.0f, 0.0f);
        const BodyId box = world.addBody(boxDesc);
        ConstraintDesc desc;
        desc.type = ConstraintType::Slider;
        desc.bodyA = base;
        desc.bodyB = box;
        desc.localAxisA = Vec3(1.0f, 0.0f, 0.0f);
        desc.localAxisB = Vec3(1.0f, 0.0f, 0.0f);
        (void)world.addConstraint(desc);
        for (int i = 0; i < 60; ++i) {
            world.step(1.0f / 60.0f);
        }
        const Body *b = world.body(box);
        if (b != nullptr) {
            check(b->position.x > 0.5f, "slider moves along axis");
            check(std::fabs(b->position.y) < 0.1f && std::fabs(b->position.z) < 0.1f,
                  "slider blocks perpendicular motion");
        }
    }
    {
        PhysicsWorld world;
        (void)world.init();
        const BodyId anchor = world.addBody(staticBox(Vec3(0.2f, 0.2f, 0.2f), Vec3(0.0f, 2.0f, 0.0f)));
        const BodyId box = world.addBody(dynamicBox(Vec3(0.4f, 0.4f, 0.4f), Vec3(0.0f, 1.0f, 0.0f)));
        ConstraintDesc desc;
        desc.type = ConstraintType::Fixed;
        desc.bodyA = anchor;
        desc.bodyB = box;
        desc.localAnchorB = Vec3(0.0f, 1.0f, 0.0f);
        (void)world.addConstraint(desc);
        for (int i = 0; i < 120; ++i) {
            world.step(1.0f / 60.0f);
        }
        const Body *a = world.body(anchor);
        const Body *b = world.body(box);
        if (a != nullptr && b != nullptr) {
            const Vec3 anchorB = b->position + rotate(b->rotation, desc.localAnchorB);
            check(length(anchorB - a->position) < 0.15f, "fixed anchor holds");
            check(std::fabs(b->rotation.x) < 0.2f && std::fabs(b->rotation.z) < 0.2f,
                  "fixed orientation holds");
        }
    }
}

void testCharacter() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    (void)world.addBody(staticBox(Vec3(20.0f, 0.5f, 20.0f), Vec3(0.0f, -0.5f, 0.0f)));
    CharacterController controller;
    controller.setCapsule(0.4f, 0.6f);
    controller.setPosition(Vec3(0.0f, 1.0f, 0.0f));
    for (int i = 0; i < 60; ++i) {
        controller.step(world, Vec3(0.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
    }
    check(controller.onGround, "character grounded");
    check(near(controller.position.y, 1.0f, 0.08f), "character stands on ground");

    const f32 groundY = controller.position.y;
    controller.step(world, Vec3(0.0f, 0.0f, 0.0f), true, 1.0f / 60.0f);
    for (int i = 0; i < 10; ++i) {
        controller.step(world, Vec3(0.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
    }
    check(controller.position.y > groundY + 0.2f, "character jumps");
    for (int i = 0; i < 120; ++i) {
        controller.step(world, Vec3(0.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
    }
    check(controller.onGround, "character lands");
    check(near(controller.position.y, 1.0f, 0.1f), "character lands on ground");

    // Wall: the capsule must stop before the wall face.
    (void)world.addBody(staticBox(Vec3(0.5f, 2.0f, 2.0f), Vec3(2.0f, 2.0f, 0.0f)));
    for (int i = 0; i < 90; ++i) {
        controller.step(world, Vec3(5.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
    }
    check(controller.position.x < 1.15f, "character stops at wall");
    check(controller.position.x > 0.8f, "character reaches wall");

    // Step: a 0.3 m high box must be climbed.
    PhysicsWorld stepWorld;
    (void)stepWorld.init();
    (void)stepWorld.addBody(staticBox(Vec3(20.0f, 0.5f, 20.0f), Vec3(0.0f, -0.5f, 0.0f)));
    (void)stepWorld.addBody(staticBox(Vec3(0.5f, 0.15f, 0.5f), Vec3(1.5f, 0.15f, 0.0f)));
    CharacterController climber;
    climber.setCapsule(0.4f, 0.6f);
    climber.setPosition(Vec3(0.0f, 1.0f, 0.0f));
    f32 maxY = climber.position.y;
    for (int i = 0; i < 90; ++i) {
        climber.step(stepWorld, Vec3(3.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
        maxY = std::fmax(maxY, climber.position.y);
    }
    check(climber.position.x > 1.2f, "character climbs step");
    check(maxY > 1.15f, "character rises on step");

    // A dynamic crate blocks the character too: the hero cannot walk through it.
    PhysicsWorld crateWorld;
    (void)crateWorld.init();
    (void)crateWorld.addBody(staticBox(Vec3(20.0f, 0.5f, 20.0f), Vec3(0.0f, -0.5f, 0.0f)));
    BodyDesc crateDesc;
    crateDesc.type = BodyType::Dynamic;
    crateDesc.shape = Shape::box(Vec3(0.4f, 0.4f, 0.4f));
    crateDesc.position = Vec3(1.2f, 0.4f, 0.0f);
    crateDesc.mass = 4.0f;
    (void)crateWorld.addBody(crateDesc);
    CharacterController blocked;
    blocked.setCapsule(0.4f, 0.6f);
    blocked.setPosition(Vec3(0.0f, 1.0f, 0.0f));
    for (int i = 0; i < 90; ++i) {
        blocked.step(crateWorld, Vec3(4.0f, 0.0f, 0.0f), false, 1.0f / 60.0f);
    }
    check(blocked.position.x < 0.8f, "character stops at a dynamic crate");
}

void testRaycasts() noexcept
{
    PhysicsWorld world;
    PhysicsConfig config;
    config.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)world.init(config);
    const BodyId box = world.addBody(staticBox(Vec3(1.0f, 1.0f, 1.0f), Vec3(0.0f, 0.0f, 0.0f)));
    RaycastHit hit;
    check(world.raycast(Vec3(-5.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, hit),
          "box raycast hits");
    check(hit.body == box, "box raycast body");
    check(near(hit.distance, 4.0f, 0.01f), "box raycast distance");
    check(hit.normal.x < -0.9f, "box raycast normal");
    check(!world.raycast(Vec3(-5.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, hit, 2u),
          "raycast layer mask filters");
    check(!world.raycast(Vec3(-5.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, hit,
                         0xFFFFFFFFu, box),
          "raycast ignore body");

    PhysicsWorld sphereWorld;
    (void)sphereWorld.init(config);
    const BodyId sphere = sphereWorld.addBody(dynamicSphere(1.0f, Vec3(0.0f, 0.0f, 0.0f)));
    check(sphereWorld.raycast(Vec3(-5.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, hit),
          "sphere raycast hits");
    check(hit.body == sphere && near(hit.distance, 4.0f, 0.01f), "sphere raycast distance");

    PhysicsWorld capsuleWorld;
    (void)capsuleWorld.init(config);
    BodyDesc capsule;
    capsule.type = BodyType::Static;
    capsule.shape = Shape::capsule(0.5f, 1.0f);
    const BodyId capId = capsuleWorld.addBody(capsule);
    check(capsuleWorld.raycast(Vec3(-5.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, hit),
          "capsule raycast hits");
    check(hit.body == capId && near(hit.distance, 4.5f, 0.02f), "capsule raycast distance");

    std::vector<BodyId> overlaps;
    check(sphereWorld.overlapSphere(Vec3(0.0f, 0.0f, 0.0f), 0.5f, overlaps) &&
              overlaps.size() == 1u && overlaps[0] == sphere,
          "overlap sphere");
    check(sphereWorld.overlapBox(Vec3(0.0f, 0.0f, 0.0f), Vec3(0.5f), Quat(0.0f, 0.0f, 0.0f, 1.0f),
                                 overlaps) &&
              overlaps.size() == 1u,
          "overlap box");
}

void testTriggers() noexcept
{
    PhysicsWorld world;
    PhysicsConfig config;
    config.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)world.init(config);
    BodyDesc trigger = staticBox(Vec3(1.0f, 1.0f, 1.0f), Vec3(0.0f, 0.0f, 0.0f));
    trigger.trigger = true;
    const BodyId triggerId = world.addBody(trigger);
    const BodyId sphere = world.addBody(dynamicSphere(0.5f, Vec3(0.0f, 0.0f, 0.0f)));
    world.step(1.0f / 60.0f);
    bool enter = false;
    for (const TriggerEvent &event : world.triggerEvents()) {
        if (event.type == TriggerEvent::Type::Enter && event.trigger == triggerId &&
            event.other == sphere) {
            enter = true;
        }
    }
    check(enter, "trigger enter event");
    world.step(1.0f / 60.0f);
    bool stay = false;
    for (const TriggerEvent &event : world.triggerEvents()) {
        if (event.type == TriggerEvent::Type::Stay && event.trigger == triggerId &&
            event.other == sphere) {
            stay = true;
        }
    }
    check(stay, "trigger stay event");
    (void)world.setBodyPosition(sphere, Vec3(5.0f, 0.0f, 0.0f));
    world.step(1.0f / 60.0f);
    bool exit = false;
    for (const TriggerEvent &event : world.triggerEvents()) {
        if (event.type == TriggerEvent::Type::Exit && event.trigger == triggerId &&
            event.other == sphere) {
            exit = true;
        }
    }
    check(exit, "trigger exit event");
}

Shape makeCompoundShape() noexcept
{
    std::vector<CompoundPart> parts;
    CompoundPart left;
    left.type = ShapeType::Box;
    left.boxHalfExtents = Vec3(0.5f, 0.5f, 0.5f);
    left.localPosition = Vec3(-0.5f, 0.0f, 0.0f);
    CompoundPart right = left;
    right.localPosition = Vec3(0.5f, 0.0f, 0.0f);
    parts.push_back(left);
    parts.push_back(right);
    return Shape::compound(parts);
}

void testCompound() noexcept
{
    const Shape compound = makeCompoundShape();
    check(compound.type == ShapeType::Compound && compound.parts.size() == 2u,
          "compound shape has parts");
    check(near(compound.localAabb.min.x, -1.0f, 0.001f) &&
              near(compound.localAabb.max.x, 1.0f, 0.001f) &&
              near(compound.localAabb.max.y, 0.5f, 0.001f),
          "compound local AABB covers parts");
    const Aabb worldBox = compound.worldAabb(Vec3(10.0f, 0.0f, 0.0f), Quat(0.0f, 0.0f, 0.0f, 1.0f));
    check(near(worldBox.min.x, 9.0f, 0.001f) && near(worldBox.max.x, 11.0f, 0.001f) &&
              near(worldBox.min.y, -0.5f, 0.001f),
          "compound world AABB");
    f32 mass = 0.0f;
    Vec3 inertia(0.0f, 0.0f, 0.0f);
    compound.massProperties(1.0f, mass, inertia);
    check(near(mass, 2.0f, 0.001f), "compound mass sums parts");
    check(inertia.x > 0.0f && inertia.y > inertia.x && near(inertia.y, inertia.z, 0.001f),
          "compound inertia includes parallel axis");

    PhysicsWorld probe;
    PhysicsConfig probeConfig;
    probeConfig.gravity = Vec3(0.0f, 0.0f, 0.0f);
    (void)probe.init(probeConfig);
    BodyDesc staticCompound;
    staticCompound.type = BodyType::Static;
    staticCompound.shape = compound;
    staticCompound.position = Vec3(0.0f, 0.0f, 0.0f);
    const BodyId compoundId = probe.addBody(staticCompound);
    check(compoundId != kInvalidBody, "compound body accepted");
    RaycastHit hit;
    check(probe.raycast(Vec3(-5.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 10.0f, hit),
          "compound raycast hits");
    check(hit.body == compoundId && near(hit.distance, 4.0f, 0.01f) && hit.normal.x < -0.9f,
          "compound raycast distance and normal");
    check(probe.raycast(Vec3(0.0f, 5.0f, 0.0f), Vec3(0.0f, -1.0f, 0.0f), 10.0f, hit) &&
              near(hit.distance, 4.5f, 0.01f) && hit.normal.y > 0.9f,
          "compound top raycast");
    std::vector<BodyId> overlaps;
    check(probe.overlapSphere(Vec3(0.9f, 0.0f, 0.0f), 0.2f, overlaps) && overlaps.size() == 1u &&
              overlaps[0] == compoundId,
          "compound overlap sphere hits sub-shape");
    check(!probe.overlapSphere(Vec3(0.0f, 1.0f, 0.0f), 0.2f, overlaps),
          "compound overlap sphere misses");
    check(probe.overlapBox(Vec3(-0.9f, 0.0f, 0.0f), Vec3(0.2f), Quat(0.0f, 0.0f, 0.0f, 1.0f),
                           overlaps) &&
              overlaps.size() == 1u,
          "compound overlap box");

    PhysicsWorld world;
    (void)world.init();
    (void)world.addBody(staticBox(Vec3(10.0f, 0.5f, 10.0f), Vec3(0.0f, -0.5f, 0.0f)));
    BodyDesc dynamicCompound;
    dynamicCompound.type = BodyType::Dynamic;
    dynamicCompound.shape = compound;
    dynamicCompound.position = Vec3(0.0f, 2.0f, 0.0f);
    dynamicCompound.density = 1.0f;
    dynamicCompound.friction = 0.7f;
    const BodyId falling = world.addBody(dynamicCompound);
    u32 totalContacts = 0u;
    u32 maxContacts = 0u;
    for (int i = 0; i < 300; ++i) {
        world.step(1.0f / 60.0f);
        const u32 count = static_cast<u32>(world.contacts().size());
        totalContacts += count;
        maxContacts = count > maxContacts ? count : maxContacts;
    }
    const Body *body = world.body(falling);
    check(body != nullptr, "compound drop body exists");
    if (body != nullptr) {
        check(near(body->position.y, 0.5f, 0.12f), "compound rests on ground");
        check(length(body->linearVelocity) < 0.25f, "compound settles");
        check(body->rotation.w > 0.97f, "compound stays level");
    }
    check(totalContacts > 0u && maxContacts >= 2u, "compound produces sub-shape contacts");
    std::printf("[physics check] compound drop: contacts=%u peak=%u\n",
                static_cast<unsigned>(totalContacts), static_cast<unsigned>(maxContacts));
}

Skeleton makeRagdollSkeleton(f32 rootY) noexcept
{
    Skeleton skeleton;
    auto addJoint = [&](const char *name, i32 parent, Vec3 translation) {
        Joint joint;
        std::snprintf(joint.name, sizeof(joint.name), "%s", name);
        joint.parent = parent;
        joint.bindTranslation = translation;
        joint.bindRotation = Quat(0.0f, 0.0f, 0.0f, 1.0f);
        joint.bindScale = Vec3(1.0f, 1.0f, 1.0f);
        skeleton.joints.push_back(joint);
    };
    addJoint("pelvis", -1, Vec3(0.0f, rootY, 0.0f));
    addJoint("spine", 0, Vec3(0.0f, 0.45f, 0.0f));
    addJoint("chest", 1, Vec3(0.0f, 0.45f, 0.0f));
    addJoint("head", 2, Vec3(0.0f, 0.42f, 0.0f));
    addJoint("arm_l", 2, Vec3(-0.38f, 0.08f, 0.0f));
    addJoint("arm_r", 2, Vec3(0.38f, 0.08f, 0.0f));
    addJoint("leg_l", 0, Vec3(-0.22f, -0.55f, 0.0f));
    addJoint("leg_r", 0, Vec3(0.22f, -0.55f, 0.0f));
    return skeleton;
}

void testRagdoll() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    world.reserve(96u);
    (void)world.addBody(staticBox(Vec3(10.0f, 0.5f, 10.0f), Vec3(0.0f, -0.5f, 0.0f)));
    const Skeleton skeleton = makeRagdollSkeleton(1.2f);
    apex::animation::RagdollConfig config;
    config.density = 10.0f;
    config.friction = 0.7f;
    config.linearDamping = 0.2f;
    config.angularDamping = 0.3f;
    const apex::animation::Ragdoll ragdoll =
        apex::animation::buildRagdoll(world, skeleton, Mat4::identity(), config);
    check(ragdoll.valid(), "ragdoll valid");
    check(ragdoll.boneBodies.size() == skeleton.joints.size(), "ragdoll body per bone");
    check(ragdoll.jointConstraints.size() == skeleton.joints.size(),
          "ragdoll constraint array per joint");
    check(ragdoll.jointConstraints[0] == kInvalidConstraint, "ragdoll root has no constraint");
    u32 validConstraints = 0u;
    for (usize i = 1u; i < ragdoll.jointConstraints.size(); ++i) {
        if (ragdoll.jointConstraints[i] != kInvalidConstraint &&
            world.constraint(ragdoll.jointConstraints[i]) != nullptr) {
            ++validConstraints;
        }
    }
    check(validConstraints == skeleton.jointCount() - 1u,
          "ragdoll one constraint per articulation");
    check(ragdoll.bodyForBone(0u) != kInvalidBody &&
              ragdoll.bodyForBone(0u) == ragdoll.boneBodies[0],
          "ragdoll bone to body mapping");
    check(ragdoll.bodyForBone(99u) == kInvalidBody, "ragdoll mapping bounds");
    const Body *rootBody = world.body(ragdoll.bodyForBone(0u));
    check(rootBody != nullptr && near(rootBody->position.y, 1.2f, 0.001f),
          "ragdoll root at bind position");
    apex::animation::Pose pose;
    check(apex::animation::readRagdollPose(world, skeleton, ragdoll, pose) &&
              pose.joints.size() == skeleton.joints.size(),
          "ragdoll initial pose readable");
    if (pose.joints.size() == skeleton.joints.size()) {
        check(near(pose.joints[1u].translation.y, 0.45f, 0.01f), "ragdoll local pose bind offset");
    }

    const BodyId chest = ragdoll.bodyForBone(2u);
    const Body *chestBefore = world.body(chest);
    const Vec3 chestStart = chestBefore != nullptr ? chestBefore->position : Vec3(0.0f);
    const Vec3 impulse(0.8f, 0.3f, 0.0f);
    check(apex::animation::applyRagdollImpulse(world, ragdoll, 2u, impulse, chestStart),
          "ragdoll impulse applied");
    const Body *chestAfter = world.body(chest);
    check(chestAfter != nullptr && length(chestAfter->linearVelocity) > 0.1f,
          "ragdoll impulse changes velocity");
    u32 totalContacts = 0u;
    for (int i = 0; i < 360; ++i) {
        world.step(1.0f / 60.0f);
        totalContacts += static_cast<u32>(world.contacts().size());
    }
    bool allAlive = true;
    bool allOnGround = true;
    f32 maxSpeed = 0.0f;
    for (BodyId id : ragdoll.boneBodies) {
        const Body *body = world.body(id);
        if (body == nullptr) {
            allAlive = false;
            continue;
        }
        maxSpeed = std::fmax(maxSpeed, length(body->linearVelocity));
        if (body->position.y < 0.02f || body->position.y > 2.0f) {
            allOnGround = false;
        }
    }
    check(allAlive, "ragdoll bodies stay alive");
    check(allOnGround, "ragdoll settled above ground");
    check(maxSpeed < 1.5f, "ragdoll velocities bounded");
    check(world.body(ragdoll.bodyForBone(0u)) != nullptr &&
              world.body(ragdoll.bodyForBone(2u)) != nullptr,
          "ragdoll bone mapping survives step");
    apex::animation::Pose settledPose;
    check(apex::animation::readRagdollPose(world, skeleton, ragdoll, settledPose) &&
              settledPose.joints.size() == skeleton.joints.size() &&
              std::isfinite(settledPose.joints[0u].translation.y) &&
              std::isfinite(settledPose.joints[3u].rotation.w),
          "ragdoll pose readback after simulation");
    const Body *chestSettled = world.body(chest);
    if (chestSettled != nullptr) {
        check(length(chestSettled->position - chestStart) > 0.05f,
              "ragdoll impulse moves bone");
    }
    check(totalContacts > 0u, "ragdoll generates contacts");
    std::printf("[physics check] ragdoll: bodies=%u constraints=%u contacts=%u maxSpeed=%.3f\n",
                static_cast<unsigned>(ragdoll.boneBodies.size()),
                static_cast<unsigned>(validConstraints), static_cast<unsigned>(totalContacts),
                static_cast<double>(maxSpeed));
}

void testFracture() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    world.reserve(96u);
    (void)world.addBody(staticBox(Vec3(60.0f, 0.5f, 60.0f), Vec3(0.0f, -0.5f, 0.0f)));
    const FractureTemplate tmpl = cookFractureBox(Vec3(0.5f, 0.5f, 0.5f), 2u, 2u, 2u, 1.0f);
    check(tmpl.pieces.size() == 8u, "cooked fracture template has pieces");
    check(world.addFractureTemplate(FractureTemplate{}) == kInvalidFractureTemplate,
          "empty fracture template rejected");
    const FractureTemplateId templateId = world.addFractureTemplate(tmpl);
    check(templateId != kInvalidFractureTemplate && world.fractureTemplate(templateId) != nullptr &&
              world.fractureTemplate(templateId)->pieces.size() == 8u,
          "fracture template registered");
    BreakableDesc desc;
    desc.body = dynamicBox(Vec3(0.5f, 0.5f, 0.5f), Vec3(0.0f, 2.0f, 0.0f));
    desc.body.linearVelocity = Vec3(3.0f, 0.0f, 0.0f);
    desc.body.angularVelocity = Vec3(0.0f, 0.0f, 0.5f);
    desc.fractureTemplate = templateId;
    desc.impulseThreshold = 5.0f;
    desc.scatterScale = 0.2f;
    desc.spinScale = 0.25f;
    const BodyId breakable = world.addBreakable(desc);
    check(breakable != kInvalidBody && world.isBreakable(breakable) &&
              world.breakableInfo(breakable) != nullptr &&
              !world.breakableInfo(breakable)->broken,
          "breakable entity registered");
    check(world.breakableCount() == 1u, "breakable count");

    const Body *before = world.body(breakable);
    check(before != nullptr, "breakable body exists");
    const Vec3 point = before != nullptr ? before->position : Vec3(0.0f, 2.0f, 0.0f);
    const bool brokeBelow = world.applyBreakableImpulse(breakable, Vec3(2.0f, 0.0f, 0.0f), point);
    check(!brokeBelow, "fracture below threshold stays intact");
    const Body *afterBelow = world.body(breakable);
    check(afterBelow != nullptr && !world.breakableInfo(breakable)->broken &&
              afterBelow->linearVelocity.x > 4.5f,
          "below-threshold impulse is applied without breaking");

    const bool brokeAbove = world.applyBreakableImpulse(breakable, Vec3(0.0f, 12.0f, 0.0f), point);
    check(brokeAbove, "fracture above threshold breaks");
    check(world.body(breakable) == nullptr, "fracture removes original body");
    const BreakableInfo *info = world.breakableInfo(breakable);
    check(info != nullptr && info->broken && info->pieceCount == 8u &&
              world.brokenPieceCount(breakable) == 8u,
          "fracture records spawned pieces");
    check(!world.breakBreakable(breakable, Vec3(0.0f, 12.0f, 0.0f), point),
          "fracture cannot break twice");
    bool piecesValid = true;
    bool inheritedVelocity = true;
    bool scatterVelocity = true;
    for (u32 i = 0u; i < world.brokenPieceCount(breakable); ++i) {
        const BodyId pieceId = world.brokenPieceBody(breakable, i);
        const Body *piece = world.body(pieceId);
        if (piece == nullptr || pieceId == breakable || piece->type != BodyType::Dynamic ||
            piece->invMass <= 0.0f || piece->shape.type != ShapeType::Box) {
            piecesValid = false;
            continue;
        }
        if (piece->linearVelocity.x < 4.0f) {
            inheritedVelocity = false;
        }
        if (piece->linearVelocity.y < 0.5f) {
            scatterVelocity = false;
        }
    }
    check(piecesValid, "fracture pieces are dynamic box bodies");
    const Body *firstPiece = world.body(world.brokenPieceBody(breakable, 0u));
    check(firstPiece != nullptr && near(firstPiece->position.x, -0.25f, 0.01f) &&
              near(firstPiece->position.y, 1.75f, 0.01f) &&
              near(firstPiece->position.z, -0.25f, 0.01f),
          "fracture pieces inherit world transform");
    check(inheritedVelocity, "fracture pieces inherit parent linear velocity");
    check(scatterVelocity, "fracture pieces get impulse scatter");

    u32 contacts = 0u;
    for (int i = 0; i < 180; ++i) {
        world.step(1.0f / 60.0f);
        contacts += static_cast<u32>(world.contacts().size());
    }
    bool piecesAlive = true;
    bool piecesAboveGround = true;
    for (u32 i = 0u; i < world.brokenPieceCount(breakable); ++i) {
        const Body *piece = world.body(world.brokenPieceBody(breakable, i));
        if (piece == nullptr) {
            piecesAlive = false;
            continue;
        }
        if (!std::isfinite(piece->position.x) || !std::isfinite(piece->position.y) ||
            !std::isfinite(piece->position.z) || piece->position.y < 0.05f) {
            piecesAboveGround = false;
        }
    }
    check(piecesAlive, "fracture pieces remain alive");
    check(piecesAboveGround, "fracture pieces stay on ground");
    check(contacts > 0u, "fracture pieces collide with ground");
    std::printf("[physics check] fracture: pieces=8 contacts=%u\n",
                static_cast<unsigned>(contacts));
}

struct FeatureSnapshot {
    std::vector<Vec3> positions;
    std::vector<Vec3> velocities;
    u32 contacts = 0u;
    u32 peakContacts = 0u;
    u32 alive = 0u;
    u32 brokenPieces = 0u;
    f64 elapsedMs = 0.0;
};

FeatureSnapshot runFeatureScene(u32 threads) noexcept
{
    const auto startTime = std::chrono::steady_clock::now();
    PhysicsConfig config;
    config.threadCount = threads;
    PhysicsWorld world;
    (void)world.init(config);
    world.setThreadCount(threads);
    world.reserve(128u);
    (void)world.addBody(staticBox(Vec3(20.0f, 0.5f, 20.0f), Vec3(0.0f, -0.5f, 0.0f)));

    BodyDesc compoundDesc;
    compoundDesc.type = BodyType::Dynamic;
    compoundDesc.shape = makeCompoundShape();
    compoundDesc.position = Vec3(-2.0f, 1.2f, 0.0f);
    compoundDesc.density = 1.0f;
    compoundDesc.friction = 0.7f;
    const BodyId compoundId = world.addBody(compoundDesc);

    const Skeleton skeleton = makeRagdollSkeleton(1.4f);
    apex::animation::RagdollConfig ragdollConfig;
    ragdollConfig.density = 10.0f;
    ragdollConfig.friction = 0.7f;
    ragdollConfig.linearDamping = 0.2f;
    ragdollConfig.angularDamping = 0.3f;
    const apex::animation::Ragdoll ragdoll =
        apex::animation::buildRagdoll(world, skeleton, Mat4::identity(), ragdollConfig);
    (void)apex::animation::applyRagdollImpulse(world, ragdoll, 2u, Vec3(0.6f, 0.2f, 0.0f),
                                               Vec3(0.0f, 2.2f, 0.0f));

    const FractureTemplateId templateId =
        world.addFractureTemplate(cookFractureBox(Vec3(0.4f, 0.4f, 0.4f), 2u, 2u, 2u, 1.0f));
    BreakableDesc breakableDesc;
    breakableDesc.body = dynamicBox(Vec3(0.4f, 0.4f, 0.4f), Vec3(2.0f, 1.2f, 0.0f));
    breakableDesc.body.linearVelocity = Vec3(1.0f, 0.0f, 0.0f);
    breakableDesc.body.angularVelocity = Vec3(0.0f, 0.0f, 0.5f);
    breakableDesc.fractureTemplate = templateId;
    breakableDesc.impulseThreshold = 5.0f;
    breakableDesc.scatterScale = 0.2f;
    breakableDesc.spinScale = 0.25f;
    const BodyId breakableId = world.addBreakable(breakableDesc);

    FeatureSnapshot snapshot;
    for (int i = 0; i < 10; ++i) {
        world.step(1.0f / 60.0f);
        const u32 count = static_cast<u32>(world.contacts().size());
        snapshot.contacts += count;
        snapshot.peakContacts = count > snapshot.peakContacts ? count : snapshot.peakContacts;
    }
    const Body *breakableBody = world.body(breakableId);
    const Vec3 breakPoint = breakableBody != nullptr ? breakableBody->position
                                                     : Vec3(2.0f, 1.2f, 0.0f);
    (void)world.applyBreakableImpulse(breakableId, Vec3(0.0f, 9.0f, 0.0f), breakPoint);
    for (int i = 0; i < 170; ++i) {
        world.step(1.0f / 60.0f);
        const u32 count = static_cast<u32>(world.contacts().size());
        snapshot.contacts += count;
        snapshot.peakContacts = count > snapshot.peakContacts ? count : snapshot.peakContacts;
    }
    auto record = [&](BodyId id) {
        const Body *body = world.body(id);
        if (body != nullptr) {
            snapshot.positions.push_back(body->position);
            snapshot.velocities.push_back(body->linearVelocity);
        }
    };
    record(compoundId);
    for (BodyId id : ragdoll.boneBodies) {
        record(id);
    }
    snapshot.brokenPieces = world.brokenPieceCount(breakableId);
    for (u32 i = 0u; i < snapshot.brokenPieces; ++i) {
        record(world.brokenPieceBody(breakableId, i));
    }
    snapshot.alive = world.bodyCount();
    const auto endTime = std::chrono::steady_clock::now();
    snapshot.elapsedMs =
        std::chrono::duration<double, std::milli>(endTime - startTime).count();
    return snapshot;
}

bool sameVec(Vec3 a, Vec3 b) noexcept
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

void testFeatureDeterminism() noexcept
{
    const FeatureSnapshot one = runFeatureScene(1u);
    const FeatureSnapshot four = runFeatureScene(4u);
    bool same = one.positions.size() == four.positions.size() &&
                one.velocities.size() == four.velocities.size() &&
                one.contacts == four.contacts && one.peakContacts == four.peakContacts &&
                one.alive == four.alive && one.brokenPieces == four.brokenPieces;
    if (same) {
        for (usize i = 0; i < one.positions.size(); ++i) {
            if (!sameVec(one.positions[i], four.positions[i]) ||
                !sameVec(one.velocities[i], four.velocities[i])) {
                same = false;
                break;
            }
        }
    }
    check(same, "compound/ragdoll/fracture deterministic at 1 and 4 threads");
    check(one.positions.size() == 1u + 8u + 8u, "feature scene records all bodies");
    check(one.brokenPieces == 8u, "feature scene fractures above threshold");
    std::printf("[physics check] determinism 1t: %.3f ms, 4t: %.3f ms, contacts=%u peak=%u\n",
                one.elapsedMs, four.elapsedMs, static_cast<unsigned>(one.contacts),
                static_cast<unsigned>(one.peakContacts));
}

void testRamp() noexcept
{
    PhysicsWorld world;
    (void)world.init();
    BodyDesc ramp = staticBox(Vec3(5.0f, 0.2f, 3.0f), Vec3(0.0f, 0.0f, 0.0f));
    ramp.rotation = quatFromAxisAngle(Vec3(0.0f, 0.0f, 1.0f), 0.35f);
    (void)world.addBody(ramp);
    const BodyId sphere = world.addBody(dynamicSphere(0.4f, Vec3(0.0f, 1.5f, 0.0f)));
    for (int i = 0; i < 120; ++i) {
        world.step(1.0f / 60.0f);
    }
    const Body *body = world.body(sphere);
    check(body != nullptr, "ramp sphere exists");
    if (body != nullptr) {
        const Vec3 rampNormal = rotate(ramp.rotation, Vec3(0.0f, 1.0f, 0.0f));
        const f32 planeDistance = dot(body->position, rampNormal);
        check(body->position.x < -0.2f, "sphere slides down ramp");
        check(planeDistance > 0.2f + 0.4f - 0.15f, "sphere stays above ramp");
    }
}

} // namespace

int main()
{
    testFreeFall();
    testSphereCollision();
    testBoxOnGround();
    testStacking();
    testCapsuleOnGround();
    testTunneling();
    testMeshGround();
    testBroadphaseParity();
    testDeterminism();
    testConstraints();
    testCharacter();
    testRaycasts();
    testTriggers();
    testRamp();
    testCompound();
    testRagdoll();
    testFracture();
    testFeatureDeterminism();
    if (gFailures == 0) {
        std::printf("physics check ok (%u checks)\n", static_cast<unsigned>(gChecks));
        return 0;
    }
    std::printf("physics check failed: %u/%u\n", static_cast<unsigned>(gFailures),
                static_cast<unsigned>(gChecks));
    return 1;
}
