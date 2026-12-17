#include "core/world.h"

#include <cmath>
#include <cstring>

#include "core/arena.h"

namespace apex {

namespace {

void copyText(char *dst, usize capacity, const char *src) noexcept
{
    if (dst == nullptr || capacity == 0) {
        return;
    }
    usize i = 0;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1u < capacity; ++i) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
}

Mat4 localMatrix(const scene::TransformComponent &t) noexcept
{
    return Mat4::translation(t.position) * Mat4::rotationY(t.rotation.y) *
           Mat4::rotationX(t.rotation.x) * Mat4::rotationZ(t.rotation.z) *
           Mat4::scaling(t.scale);
}

void putU16(u8 *out, u16 value) noexcept
{
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8) & 0xFFu);
}

void putU32(u8 *out, u32 value) noexcept
{
    out[0] = static_cast<u8>(value & 0xFFu);
    out[1] = static_cast<u8>((value >> 8) & 0xFFu);
    out[2] = static_cast<u8>((value >> 16) & 0xFFu);
    out[3] = static_cast<u8>((value >> 24) & 0xFFu);
}

u16 getU16(const u8 *in) noexcept
{
    return static_cast<u16>(static_cast<u16>(in[0]) | (static_cast<u16>(in[1]) << 8));
}

u32 getU32(const u8 *in) noexcept
{
    return static_cast<u32>(in[0]) | (static_cast<u32>(in[1]) << 8) |
           (static_cast<u32>(in[2]) << 16) | (static_cast<u32>(in[3]) << 24);
}

u32 floatBits(f32 value) noexcept
{
    u32 bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

f32 bitsFloat(u32 bits) noexcept
{
    f32 value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool validateStateHeader(const u8 *data, u32 size, u32 &tick, u32 &count) noexcept
{
    if (data == nullptr || size < kWorldStateHeaderBytes) {
        return false;
    }
    if (getU32(data) != kWorldStateMagic || getU16(data + 4) != kWorldStateVersion ||
        getU16(data + 6) != 0u) {
        return false;
    }
    tick = getU32(data + 8);
    count = getU32(data + 12);
    if (count > World::kMaxEntities) {
        return false;
    }
    const usize expected = static_cast<usize>(kWorldStateHeaderBytes) +
                           static_cast<usize>(count) * kWorldStateEntityBytes;
    return expected == size;
}

bool readStateEntity(const u8 *entry, WorldEntityState &out) noexcept
{
    out.slot = getU32(entry);
    out.generation = getU32(entry + 4);
    out.position = Vec3(bitsFloat(getU32(entry + 8)), bitsFloat(getU32(entry + 12)),
                        bitsFloat(getU32(entry + 16)));
    out.rotation = Vec3(bitsFloat(getU32(entry + 20)), bitsFloat(getU32(entry + 24)),
                        bitsFloat(getU32(entry + 28)));
    out.animationClip = getU32(entry + 32);
    out.animationTime = bitsFloat(getU32(entry + 36));
    if (out.generation == 0u || out.slot >= World::kMaxEntities) {
        return false;
    }
    if (!std::isfinite(out.position.x) || !std::isfinite(out.position.y) ||
        !std::isfinite(out.position.z) || !std::isfinite(out.rotation.x) ||
        !std::isfinite(out.rotation.y) || !std::isfinite(out.rotation.z) ||
        !std::isfinite(out.animationTime)) {
        return false;
    }
    return true;
}

} // namespace

bool World::init(memory::ArenaAllocator &arena, u32 capacity) noexcept
{
    if (capacity > kMaxEntities) {
        capacity = kMaxEntities;
    }
    if (capacity == 0) {
        return false;
    }

    local_ = arena.allocateArray<scene::TransformComponent>(capacity);
    previous_ = arena.allocateArray<scene::TransformComponent>(capacity);
    render_ = arena.allocateArray<scene::RenderComponent>(capacity);
    collider_ = arena.allocateArray<scene::ColliderComponent>(capacity);
    lightComp_ = arena.allocateArray<scene::LightComponent>(capacity);
    script_ = arena.allocateArray<scene::ScriptComponent>(capacity);
    animation_ = arena.allocateArray<scene::AnimationComponent>(capacity);
    skinnedAnimation_ = arena.allocateArray<scene::SkinnedAnimationComponent>(capacity);
    name_ = arena.allocateArray<scene::NameComponent>(capacity);
    animClip_ = arena.allocateArray<u32>(capacity);
    animTime_ = arena.allocateArray<f32>(capacity);
    mask_ = arena.allocateArray<u32>(capacity);
    generation_ = arena.allocateArray<u32>(capacity);
    alive_ = arena.allocateArray<u8>(capacity);
    parent_ = arena.allocateArray<u32>(capacity);
    firstChild_ = arena.allocateArray<u32>(capacity);
    nextSibling_ = arena.allocateArray<u32>(capacity);
    prevSibling_ = arena.allocateArray<u32>(capacity);
    world_ = arena.allocateArray<Mat4>(capacity);
    renderWorld_ = arena.allocateArray<Mat4>(capacity);
    order_ = arena.allocateArray<u32>(capacity);
    stack_ = arena.allocateArray<u32>(capacity);
    visited_ = arena.allocateArray<u8>(capacity);
    prefabId_ = arena.allocateArray<u32>(capacity);
    prefabNode_ = arena.allocateArray<u32>(capacity);
    overrideMask_ = arena.allocateArray<u32>(capacity);
    lights_ = arena.allocateArray<renderer::Light>(renderer::kMaxWorldLights);

    const bool ok = local_ != nullptr && previous_ != nullptr && render_ != nullptr &&
                    collider_ != nullptr && lightComp_ != nullptr && script_ != nullptr &&
                    animation_ != nullptr && skinnedAnimation_ != nullptr &&
                    name_ != nullptr && animClip_ != nullptr && animTime_ != nullptr &&
                    mask_ != nullptr && generation_ != nullptr &&
                    alive_ != nullptr && parent_ != nullptr && firstChild_ != nullptr &&
                    nextSibling_ != nullptr && prevSibling_ != nullptr &&
                    world_ != nullptr && renderWorld_ != nullptr && order_ != nullptr &&
                    stack_ != nullptr && visited_ != nullptr && prefabId_ != nullptr &&
                    prefabNode_ != nullptr && overrideMask_ != nullptr && lights_ != nullptr;
    if (!ok) {
        return false;
    }

    capacity_ = capacity;
    slotCount_ = 0;
    aliveCount_ = 0;
    orderCount_ = 0;
    freeHead_ = kInvalidEntity;
    lightCount_ = 0;
    transformsDirty_ = true;
    for (u32 i = 0; i < capacity_; ++i) {
        alive_[i] = 0;
        generation_[i] = 0;
        mask_[i] = 0;
        parent_[i] = kInvalidEntity;
        firstChild_[i] = kInvalidEntity;
        nextSibling_[i] = kInvalidEntity;
        prevSibling_[i] = kInvalidEntity;
        prefabId_[i] = scene::kInvalidPrefabId;
        prefabNode_[i] = 0;
        overrideMask_[i] = 0;
        local_[i] = scene::TransformComponent{};
        previous_[i] = local_[i];
        render_[i] = scene::RenderComponent{};
        collider_[i] = scene::ColliderComponent{};
        lightComp_[i] = scene::LightComponent{};
        script_[i] = scene::ScriptComponent{};
        animation_[i] = scene::AnimationComponent{};
        skinnedAnimation_[i] = scene::SkinnedAnimationComponent{};
        name_[i] = scene::NameComponent{};
        animClip_[i] = 0u;
        animTime_[i] = 0.0f;
        world_[i] = Mat4::identity();
        renderWorld_[i] = Mat4::identity();
        order_[i] = kInvalidEntity;
        stack_[i] = kInvalidEntity;
        visited_[i] = 0;
    }
    return true;
}

usize World::byteSize() const noexcept
{
    const usize n = capacity_;
    return n * (sizeof(scene::TransformComponent) * 2u + sizeof(scene::RenderComponent) +
                sizeof(scene::ColliderComponent) + sizeof(scene::LightComponent) +
                sizeof(scene::ScriptComponent) + sizeof(scene::AnimationComponent) +
                sizeof(scene::SkinnedAnimationComponent) + sizeof(scene::NameComponent) +
                sizeof(u32) * 12u + sizeof(f32) + sizeof(u8) * 2u + sizeof(Mat4) * 2u) +
           static_cast<usize>(renderer::kMaxWorldLights) * sizeof(renderer::Light);
}

void World::clear() noexcept
{
    for (u32 i = 0; i < capacity_; ++i) {
        alive_[i] = 0;
        generation_[i] = 0;
        mask_[i] = 0;
        parent_[i] = kInvalidEntity;
        firstChild_[i] = kInvalidEntity;
        nextSibling_[i] = kInvalidEntity;
        prevSibling_[i] = kInvalidEntity;
        prefabId_[i] = scene::kInvalidPrefabId;
        prefabNode_[i] = 0;
        overrideMask_[i] = 0;
        local_[i] = scene::TransformComponent{};
        previous_[i] = local_[i];
        render_[i] = scene::RenderComponent{};
        collider_[i] = scene::ColliderComponent{};
        lightComp_[i] = scene::LightComponent{};
        script_[i] = scene::ScriptComponent{};
        animation_[i] = scene::AnimationComponent{};
        skinnedAnimation_[i] = scene::SkinnedAnimationComponent{};
        name_[i] = scene::NameComponent{};
        animClip_[i] = 0u;
        animTime_[i] = 0.0f;
        world_[i] = Mat4::identity();
        renderWorld_[i] = Mat4::identity();
        order_[i] = kInvalidEntity;
        stack_[i] = kInvalidEntity;
        visited_[i] = 0;
    }
    slotCount_ = 0;
    aliveCount_ = 0;
    orderCount_ = 0;
    freeHead_ = kInvalidEntity;
    lightCount_ = 0;
    transformsDirty_ = true;
    terrain_.clear();
}

Entity World::createEntity() noexcept
{
    u32 slot = kInvalidEntity;
    if (freeHead_ != kInvalidEntity) {
        slot = freeHead_;
        freeHead_ = nextSibling_[slot];
    } else {
        if (slotCount_ >= capacity_) {
            return Entity::invalid();
        }
        slot = slotCount_++;
        generation_[slot] = 1;
    }

    alive_[slot] = 1;
    mask_[slot] = scene::kComponentTransform | scene::kComponentName;
    local_[slot] = scene::TransformComponent{};
    previous_[slot] = local_[slot];
    render_[slot] = scene::RenderComponent{};
    collider_[slot] = scene::ColliderComponent{};
    lightComp_[slot] = scene::LightComponent{};
    script_[slot] = scene::ScriptComponent{};
    animation_[slot] = scene::AnimationComponent{};
    skinnedAnimation_[slot] = scene::SkinnedAnimationComponent{};
    name_[slot] = scene::NameComponent{};
    animClip_[slot] = 0u;
    animTime_[slot] = 0.0f;
    parent_[slot] = kInvalidEntity;
    firstChild_[slot] = kInvalidEntity;
    nextSibling_[slot] = kInvalidEntity;
    prevSibling_[slot] = kInvalidEntity;
    prefabId_[slot] = scene::kInvalidPrefabId;
    prefabNode_[slot] = 0;
    overrideMask_[slot] = 0;
    world_[slot] = Mat4::identity();
    renderWorld_[slot] = Mat4::identity();
    ++aliveCount_;
    transformsDirty_ = true;
    return Entity{slot, generation_[slot]};
}

Entity World::spawnModelAsset(const char *path, u32 assetToken, Vec3 position,
                              Vec3 size) noexcept
{
    const Entity entity = createEntity();
    if (!entity.valid()) {
        return entity;
    }
    const u32 slot = entity.index;
    local_[slot].position = position;
    local_[slot].scale = size;
    previous_[slot] = local_[slot];
    mask_[slot] |= scene::kComponentRender;
    render_[slot] = scene::RenderComponent{};
    copyText(render_[slot].assetPath, sizeof(render_[slot].assetPath), path);
    render_[slot].assetToken = assetToken;
    transformsDirty_ = true;
    return entity;
}

Entity World::spawnEntity(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept
{
    const Entity entity = createEntity();
    if (!entity.valid()) {
        return entity;
    }
    const u32 slot = entity.index;
    local_[slot].position = position;
    local_[slot].scale = size;
    previous_[slot] = local_[slot];
    mask_[slot] |= scene::kComponentRender;
    render_[slot].mesh = mesh;
    render_[slot].texture = renderer::TextureId::White;
    render_[slot].color = packColor(Vec3(0.8f, 0.8f, 0.8f));
    render_[slot].roughness = renderer::materialRoughness(renderer::TextureId::White);
    render_[slot].metallic = renderer::materialMetallic(renderer::TextureId::White);
    render_[slot].emissive = Vec3(0.0f);
    transformsDirty_ = true;
    return entity;
}

u32 World::spawn(renderer::MeshId mesh, Vec3 position, Vec3 size) noexcept
{
    const Entity entity = spawnEntity(mesh, position, size);
    return entity.valid() ? entity.index : kInvalidEntity;
}

void World::unlinkFromParent(u32 slot) noexcept
{
    const u32 p = parent_[slot];
    if (p == kInvalidEntity || p >= slotCount_ || alive_[p] == 0u) {
        parent_[slot] = kInvalidEntity;
        prevSibling_[slot] = kInvalidEntity;
        nextSibling_[slot] = kInvalidEntity;
        return;
    }
    const u32 prev = prevSibling_[slot];
    const u32 next = nextSibling_[slot];
    if (prev != kInvalidEntity) {
        nextSibling_[prev] = next;
    } else {
        firstChild_[p] = next;
    }
    if (next != kInvalidEntity) {
        prevSibling_[next] = prev;
    }
    parent_[slot] = kInvalidEntity;
    prevSibling_[slot] = kInvalidEntity;
    nextSibling_[slot] = kInvalidEntity;
}

void World::destroyEntity(Entity entity) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    u32 top = 0;
    stack_[top++] = entity.index;
    while (top > 0) {
        const u32 slot = stack_[--top];
        if (slot >= slotCount_ || alive_[slot] == 0u) {
            continue;
        }
        // Push children before the slot is unlinked and recycled.
        for (u32 child = firstChild_[slot]; child != kInvalidEntity;
             child = nextSibling_[child]) {
            if (child < slotCount_ && alive_[child] != 0u && top < capacity_) {
                stack_[top++] = child;
            }
        }
        unlinkFromParent(slot);
        alive_[slot] = 0;
        mask_[slot] = 0;
        parent_[slot] = kInvalidEntity;
        firstChild_[slot] = kInvalidEntity;
        prevSibling_[slot] = kInvalidEntity;
        nextSibling_[slot] = freeHead_;
        freeHead_ = slot;
        ++generation_[slot];
        if (generation_[slot] == 0u) {
            generation_[slot] = 1u;
        }
        prefabId_[slot] = scene::kInvalidPrefabId;
        prefabNode_[slot] = 0;
        overrideMask_[slot] = 0;
        --aliveCount_;
        transformsDirty_ = true;
    }
}

bool World::isValid(Entity entity) const noexcept
{
    return entity.valid() && entity.index < slotCount_ && alive_[entity.index] != 0u &&
           generation_[entity.index] == entity.generation;
}

bool World::isAlive(u32 slot) const noexcept
{
    return slot < slotCount_ && alive_[slot] != 0u;
}

Entity World::entityAt(u32 slot) const noexcept
{
    if (!isAlive(slot)) {
        return Entity::invalid();
    }
    return Entity{slot, generation_[slot]};
}

bool World::setParent(Entity child, Entity parent) noexcept
{
    if (!isValid(child)) {
        return false;
    }
    if (parent.valid()) {
        if (!isValid(parent) || parent == child) {
            return false;
        }
        if (isDescendantOf(parent, child)) {
            return false;
        }
    }
    unlinkFromParent(child.index);
    if (parent.valid()) {
        const u32 c = child.index;
        const u32 p = parent.index;
        parent_[c] = p;
        prevSibling_[c] = kInvalidEntity;
        nextSibling_[c] = firstChild_[p];
        if (firstChild_[p] != kInvalidEntity) {
            prevSibling_[firstChild_[p]] = c;
        }
        firstChild_[p] = c;
    }
    transformsDirty_ = true;
    return true;
}

Entity World::parentOf(Entity entity) const noexcept
{
    if (!isValid(entity)) {
        return Entity::invalid();
    }
    const u32 p = parent_[entity.index];
    return p != kInvalidEntity ? entityAt(p) : Entity::invalid();
}

Entity World::firstChild(Entity entity) const noexcept
{
    if (!isValid(entity)) {
        return Entity::invalid();
    }
    const u32 c = firstChild_[entity.index];
    return c != kInvalidEntity ? entityAt(c) : Entity::invalid();
}

Entity World::nextSibling(Entity entity) const noexcept
{
    if (!isValid(entity)) {
        return Entity::invalid();
    }
    const u32 s = nextSibling_[entity.index];
    return s != kInvalidEntity ? entityAt(s) : Entity::invalid();
}

bool World::isDescendantOf(Entity child, Entity ancestor) const noexcept
{
    if (!isValid(child) || !isValid(ancestor)) {
        return false;
    }
    u32 p = parent_[child.index];
    u32 guard = 0;
    while (p != kInvalidEntity && guard++ < capacity_) {
        if (p == ancestor.index) {
            return true;
        }
        if (p >= slotCount_ || alive_[p] == 0u) {
            break;
        }
        p = parent_[p];
    }
    return false;
}

void World::markOverride(u32 slot, u32 bits) noexcept
{
    if (slot < capacity_ && prefabId_[slot] != scene::kInvalidPrefabId) {
        overrideMask_[slot] |= bits;
    }
}

void World::markDirtySlot(u32 slot) noexcept
{
    (void)slot;
    transformsDirty_ = true;
}

void World::setPosition(u32 index, Vec3 position) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    local_[index].position = position;
    markOverride(index, scene::kOverridePosition);
    transformsDirty_ = true;
}

void World::setScale(u32 index, Vec3 size) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    local_[index].scale = size;
    markOverride(index, scene::kOverrideScale);
    transformsDirty_ = true;
}

void World::setRotationX(u32 index, f32 radians) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    local_[index].rotation.x = radians;
    markOverride(index, scene::kOverrideRotation);
    transformsDirty_ = true;
}

void World::setRotationY(u32 index, f32 radians) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    local_[index].rotation.y = radians;
    markOverride(index, scene::kOverrideRotation);
    transformsDirty_ = true;
}

void World::setRotationZ(u32 index, f32 radians) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    local_[index].rotation.z = radians;
    markOverride(index, scene::kOverrideRotation);
    transformsDirty_ = true;
}

void World::setPosition(Entity entity, Vec3 position) noexcept
{
    if (isValid(entity)) {
        setPosition(entity.index, position);
    }
}

void World::setScale(Entity entity, Vec3 size) noexcept
{
    if (isValid(entity)) {
        setScale(entity.index, size);
    }
}

void World::setRotationX(Entity entity, f32 radians) noexcept
{
    if (isValid(entity)) {
        setRotationX(entity.index, radians);
    }
}

void World::setRotationY(Entity entity, f32 radians) noexcept
{
    if (isValid(entity)) {
        setRotationY(entity.index, radians);
    }
}

void World::setRotationZ(Entity entity, f32 radians) noexcept
{
    if (isValid(entity)) {
        setRotationZ(entity.index, radians);
    }
}

void World::setLocalRotation(Entity entity, Quat rotation) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    local_[entity.index].rotation = eulerYXZFromQuat(rotation);
    markOverride(entity.index, scene::kOverrideRotation);
    transformsDirty_ = true;
}

Vec3 World::localPosition(Entity entity) const noexcept
{
    return isValid(entity) ? local_[entity.index].position : Vec3(0.0f);
}

Vec3 World::localScale(Entity entity) const noexcept
{
    return isValid(entity) ? local_[entity.index].scale : Vec3(1.0f);
}

Vec3 World::localRotation(Entity entity) const noexcept
{
    return isValid(entity) ? local_[entity.index].rotation : Vec3(0.0f);
}

Quat World::localRotationQuat(Entity entity) const noexcept
{
    return isValid(entity) ? quatFromEulerYXZ(local_[entity.index].rotation) : quatIdentity();
}

const scene::TransformComponent &World::localTransform(Entity entity) const noexcept
{
    static const scene::TransformComponent kDefault{};
    return isValid(entity) ? local_[entity.index] : kDefault;
}

void World::buildOrder() noexcept
{
    orderCount_ = 0;
    if (capacity_ == 0) {
        return;
    }
    std::memset(visited_, 0, capacity_);
    u32 top = 0;

    auto drain = [&]() noexcept {
        while (top > 0) {
            const u32 slot = stack_[--top];
            if (slot >= slotCount_ || alive_[slot] == 0u || visited_[slot] != 0u) {
                continue;
            }
            visited_[slot] = 1;
            order_[orderCount_++] = slot;
            for (u32 child = firstChild_[slot]; child != kInvalidEntity;
                 child = nextSibling_[child]) {
                if (child < slotCount_ && alive_[child] != 0u && visited_[child] == 0u &&
                    top < capacity_) {
                    stack_[top++] = child;
                }
            }
        }
    };

    for (u32 slot = 0; slot < slotCount_; ++slot) {
        if (alive_[slot] != 0u && parent_[slot] == kInvalidEntity) {
            stack_[top++] = slot;
        }
    }
    drain();

    // Orphans or a cycle: treat the remaining slots as roots so every live
    // entity still gets a world matrix.
    for (u32 slot = 0; slot < slotCount_; ++slot) {
        if (alive_[slot] != 0u && visited_[slot] == 0u) {
            stack_[top++] = slot;
            drain();
        }
    }
}

void World::updateTransforms() noexcept
{
    if (!transformsDirty_) {
        return;
    }
    buildOrder();
    for (u32 i = 0; i < orderCount_; ++i) {
        const u32 slot = order_[i];
        const Mat4 local = localMatrix(local_[slot]);
        const u32 p = parent_[slot];
        if (p != kInvalidEntity && p < slotCount_ && alive_[p] != 0u) {
            world_[slot] = world_[p] * local;
        } else {
            world_[slot] = local;
        }
    }
    transformsDirty_ = false;
}

void World::updateRenderTransforms(f32 alpha) noexcept
{
    buildOrder();
    const f32 t = clampf(alpha, 0.0f, 1.0f);
    for (u32 i = 0; i < orderCount_; ++i) {
        const u32 slot = order_[i];
        scene::TransformComponent interp;
        interp.position = lerp(previous_[slot].position, local_[slot].position, t);
        interp.rotation = lerp(previous_[slot].rotation, local_[slot].rotation, t);
        interp.scale = local_[slot].scale;
        const Mat4 localRender = localMatrix(interp);
        const Mat4 localCurrent = localMatrix(local_[slot]);
        const u32 p = parent_[slot];
        if (p != kInvalidEntity && p < slotCount_ && alive_[p] != 0u) {
            renderWorld_[slot] = renderWorld_[p] * localRender;
            world_[slot] = world_[p] * localCurrent;
        } else {
            renderWorld_[slot] = localRender;
            world_[slot] = localCurrent;
        }
    }
    transformsDirty_ = false;
}

Vec3 World::worldPosition(Entity entity) const noexcept
{
    if (!isValid(entity)) {
        return Vec3(0.0f);
    }
    if (transformsDirty_) {
        const_cast<World *>(this)->updateTransforms();
    }
    const Mat4 &m = world_[entity.index];
    return Vec3(m.m[12], m.m[13], m.m[14]);
}

const Mat4 &World::worldMatrix(Entity entity) const noexcept
{
    static const Mat4 kIdentity = Mat4::identity();
    if (!isValid(entity)) {
        return kIdentity;
    }
    if (transformsDirty_) {
        const_cast<World *>(this)->updateTransforms();
    }
    return world_[entity.index];
}

const Mat4 &World::renderMatrixAt(u32 slot) const noexcept
{
    static const Mat4 kIdentity = Mat4::identity();
    if (slot >= capacity_) {
        return kIdentity;
    }
    return renderWorld_[slot];
}

Vec3 World::positionAt(u32 index) const noexcept
{
    return validSlot(index) ? local_[index].position : Vec3(0.0f);
}

Vec3 World::scaleAt(u32 index) const noexcept
{
    return validSlot(index) ? local_[index].scale : Vec3(1.0f);
}

Vec3 World::rotationAt(u32 index) const noexcept
{
    return validSlot(index) ? local_[index].rotation : Vec3(0.0f);
}

void World::renderState(u32 index, f32 alpha, Vec3 &position, Vec3 &rotation) const noexcept
{
    if (!validSlot(index)) {
        position = Vec3(0.0f);
        rotation = Vec3(0.0f);
        return;
    }
    const f32 t = clampf(alpha, 0.0f, 1.0f);
    position = lerp(previous_[index].position, local_[index].position, t);
    rotation = lerp(previous_[index].rotation, local_[index].rotation, t);
}

void World::setColor(u32 index, Vec3 rgb) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    render_[index].color = packColor(rgb);
    markOverride(index, scene::kOverrideColor);
}

void World::setTexture(u32 index, renderer::TextureId texture) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    render_[index].texture = texture;
    render_[index].roughness = renderer::materialRoughness(texture);
    render_[index].metallic = renderer::materialMetallic(texture);
    markOverride(index, scene::kOverrideTexture | scene::kOverrideMaterial);
}

void World::setMaterial(u32 index, f32 roughness, f32 metallic, Vec3 emissive) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    render_[index].roughness = clampf(roughness, 0.045f, 1.0f);
    render_[index].metallic = clampf(metallic, 0.0f, 1.0f);
    render_[index].emissive = Vec3(emissive.x > 0.0f ? emissive.x : 0.0f,
                                   emissive.y > 0.0f ? emissive.y : 0.0f,
                                   emissive.z > 0.0f ? emissive.z : 0.0f);
    markOverride(index, scene::kOverrideMaterial);
}

void World::setRoughness(u32 index, f32 roughness) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    render_[index].roughness = clampf(roughness, 0.045f, 1.0f);
    markOverride(index, scene::kOverrideMaterial);
}

void World::setMetallic(u32 index, f32 metallic) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    render_[index].metallic = clampf(metallic, 0.0f, 1.0f);
    markOverride(index, scene::kOverrideMaterial);
}

void World::setEmissive(u32 index, Vec3 emissive) noexcept
{
    if (!validSlot(index)) {
        return;
    }
    render_[index].emissive = Vec3(emissive.x > 0.0f ? emissive.x : 0.0f,
                                   emissive.y > 0.0f ? emissive.y : 0.0f,
                                   emissive.z > 0.0f ? emissive.z : 0.0f);
    markOverride(index, scene::kOverrideMaterial);
}

void World::setColor(Entity entity, Vec3 rgb) noexcept
{
    if (isValid(entity)) {
        setColor(entity.index, rgb);
    }
}

void World::setTexture(Entity entity, renderer::TextureId texture) noexcept
{
    if (isValid(entity)) {
        setTexture(entity.index, texture);
    }
}

void World::setMaterial(Entity entity, f32 roughness, f32 metallic, Vec3 emissive) noexcept
{
    if (isValid(entity)) {
        setMaterial(entity.index, roughness, metallic, emissive);
    }
}

void World::setRoughness(Entity entity, f32 roughness) noexcept
{
    if (isValid(entity)) {
        setRoughness(entity.index, roughness);
    }
}

void World::setMetallic(Entity entity, f32 metallic) noexcept
{
    if (isValid(entity)) {
        setMetallic(entity.index, metallic);
    }
}

void World::setEmissive(Entity entity, Vec3 emissive) noexcept
{
    if (isValid(entity)) {
        setEmissive(entity.index, emissive);
    }
}

renderer::MeshId World::meshAt(u32 index) const noexcept
{
    if (!validSlot(index) || (mask_[index] & scene::kComponentRender) == 0u) {
        return renderer::MeshId::Box;
    }
    return render_[index].mesh;
}

u32 World::colorAt(u32 index) const noexcept
{
    if (!validSlot(index) || (mask_[index] & scene::kComponentRender) == 0u) {
        return 0xCCCCCCu;
    }
    return render_[index].color;
}

renderer::TextureId World::textureAt(u32 index) const noexcept
{
    if (!validSlot(index) || (mask_[index] & scene::kComponentRender) == 0u) {
        return renderer::TextureId::White;
    }
    return render_[index].texture;
}

f32 World::roughnessAt(u32 index) const noexcept
{
    if (!validSlot(index) || (mask_[index] & scene::kComponentRender) == 0u) {
        return 0.65f;
    }
    return render_[index].roughness;
}

f32 World::metallicAt(u32 index) const noexcept
{
    if (!validSlot(index) || (mask_[index] & scene::kComponentRender) == 0u) {
        return 0.0f;
    }
    return render_[index].metallic;
}

Vec3 World::emissiveAt(u32 index) const noexcept
{
    if (!validSlot(index) || (mask_[index] & scene::kComponentRender) == 0u) {
        return Vec3(0.0f);
    }
    return render_[index].emissive;
}

bool World::hasRenderAt(u32 slot) const noexcept
{
    return validSlot(slot) && (mask_[slot] & scene::kComponentRender) != 0u;
}

void World::setModelAsset(Entity entity, const char *path, u32 assetToken) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    mask_[entity.index] |= scene::kComponentRender;
    copyText(render_[entity.index].assetPath, sizeof(render_[entity.index].assetPath), path);
    render_[entity.index].assetToken = assetToken;
}

void World::setModelAssetRaw(Entity entity, const char *path, u32 assetToken) noexcept
{
    setModelAsset(entity, path, assetToken);
}

void World::setAssetTokenRaw(Entity entity, u32 assetToken) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    render_[entity.index].assetToken = assetToken;
}

u32 World::assetTokenAt(u32 slot) const noexcept
{
    if (!validSlot(slot) || (mask_[slot] & scene::kComponentRender) == 0u) {
        return 0u;
    }
    return render_[slot].assetToken;
}

u32 World::assetTokenAt(Entity entity) const noexcept
{
    return isValid(entity) ? assetTokenAt(entity.index) : 0u;
}

const char *World::assetPathAt(u32 slot) const noexcept
{
    if (!validSlot(slot) || (mask_[slot] & scene::kComponentRender) == 0u) {
        return "";
    }
    return render_[slot].assetPath;
}

const char *World::assetPathAt(Entity entity) const noexcept
{
    return isValid(entity) ? assetPathAt(entity.index) : "";
}

bool World::hasAssetAt(u32 slot) const noexcept
{
    return validSlot(slot) && (mask_[slot] & scene::kComponentRender) != 0u &&
           render_[slot].assetPath[0] != '\0';
}

void World::setName(Entity entity, const char *name) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    copyText(name_[entity.index].name, sizeof(name_[entity.index].name), name);
    markOverride(entity.index, scene::kOverrideName);
}

void World::setNameRaw(Entity entity, const char *name) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    copyText(name_[entity.index].name, sizeof(name_[entity.index].name), name);
}

const char *World::nameOf(Entity entity) const noexcept
{
    return isValid(entity) ? name_[entity.index].name : "";
}

const char *World::nameAt(u32 slot) const noexcept
{
    return validSlot(slot) ? name_[slot].name : "";
}

void World::setScript(Entity entity, const char *name) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    if (name == nullptr || name[0] == '\0') {
        mask_[entity.index] &= ~scene::kComponentScript;
        script_[entity.index] = scene::ScriptComponent{};
        return;
    }
    mask_[entity.index] |= scene::kComponentScript;
    copyText(script_[entity.index].name, sizeof(script_[entity.index].name), name);
}

void World::setScriptRaw(Entity entity, const char *name) noexcept
{
    setScript(entity, name);
}

const char *World::scriptAt(Entity entity) const noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentScript) == 0u) {
        return "";
    }
    return script_[entity.index].name;
}

void World::setCollider(Entity entity, const scene::ColliderComponent &collider) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    mask_[entity.index] |= scene::kComponentCollider;
    collider_[entity.index] = collider;
}

void World::setColliderRaw(Entity entity, const scene::ColliderComponent &collider) noexcept
{
    setCollider(entity, collider);
}

scene::ColliderComponent *World::colliderAt(Entity entity) noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentCollider) == 0u) {
        return nullptr;
    }
    return &collider_[entity.index];
}

const scene::ColliderComponent *World::colliderAt(Entity entity) const noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentCollider) == 0u) {
        return nullptr;
    }
    return &collider_[entity.index];
}

void World::setLightComponent(Entity entity, const scene::LightComponent &light) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    mask_[entity.index] |= scene::kComponentLight;
    lightComp_[entity.index] = light;
}

void World::setLightRaw(Entity entity, const scene::LightComponent &light) noexcept
{
    setLightComponent(entity, light);
}

void World::setAnimation(Entity entity, const scene::AnimationComponent &animation) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    mask_[entity.index] |= scene::kComponentAnimation;
    animation_[entity.index] = animation;
}

void World::setAnimationRaw(Entity entity, const scene::AnimationComponent &animation) noexcept
{
    setAnimation(entity, animation);
}

scene::AnimationComponent *World::animationAt(Entity entity) noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentAnimation) == 0u) {
        return nullptr;
    }
    return &animation_[entity.index];
}

const scene::AnimationComponent *World::animationAt(Entity entity) const noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentAnimation) == 0u) {
        return nullptr;
    }
    return &animation_[entity.index];
}

void World::setSkinnedAnimation(Entity entity,
                                const scene::SkinnedAnimationComponent &animation) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    mask_[entity.index] |= scene::kComponentSkinnedAnimation;
    skinnedAnimation_[entity.index] = animation;
}

void World::setSkinnedAnimationRaw(Entity entity,
                                   const scene::SkinnedAnimationComponent &animation) noexcept
{
    setSkinnedAnimation(entity, animation);
}

scene::SkinnedAnimationComponent *World::skinnedAnimationAt(Entity entity) noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentSkinnedAnimation) == 0u) {
        return nullptr;
    }
    return &skinnedAnimation_[entity.index];
}

const scene::SkinnedAnimationComponent *World::skinnedAnimationAt(Entity entity) const noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentSkinnedAnimation) == 0u) {
        return nullptr;
    }
    return &skinnedAnimation_[entity.index];
}

bool World::hasSkinnedAnimation(Entity entity) const noexcept
{
    return isValid(entity) && (mask_[entity.index] & scene::kComponentSkinnedAnimation) != 0u;
}

scene::LightComponent *World::lightComponentAt(Entity entity) noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentLight) == 0u) {
        return nullptr;
    }
    return &lightComp_[entity.index];
}

const scene::LightComponent *World::lightComponentAt(Entity entity) const noexcept
{
    if (!isValid(entity) || (mask_[entity.index] & scene::kComponentLight) == 0u) {
        return nullptr;
    }
    return &lightComp_[entity.index];
}

void World::setLocalTransformRaw(Entity entity, const scene::TransformComponent &transform) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    local_[entity.index] = transform;
    previous_[entity.index] = transform;
    transformsDirty_ = true;
}

void World::setRenderRaw(Entity entity, const scene::RenderComponent &render) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    mask_[entity.index] |= scene::kComponentRender;
    render_[entity.index] = render;
}

void World::setPrefabInstance(Entity entity, u32 prefabId, u32 nodeIndex,
                              u32 overrideMask) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    prefabId_[entity.index] = prefabId;
    prefabNode_[entity.index] = nodeIndex;
    overrideMask_[entity.index] = overrideMask;
}

u32 World::prefabIdAt(u32 slot) const noexcept
{
    return slot < capacity_ ? prefabId_[slot] : scene::kInvalidPrefabId;
}

u32 World::prefabNodeAt(u32 slot) const noexcept
{
    return slot < capacity_ ? prefabNode_[slot] : 0u;
}

u32 World::overrideMaskAt(u32 slot) const noexcept
{
    return slot < capacity_ ? overrideMask_[slot] : 0u;
}

u32 World::componentMask(Entity entity) const noexcept
{
    return isValid(entity) ? mask_[entity.index] : 0u;
}

void World::clearLights() noexcept
{
    lightCount_ = 0;
}

u32 World::addDirectionalLight(Vec3 direction, Vec3 color, f32 intensity) noexcept
{
    if (lightCount_ >= renderer::kMaxWorldLights) {
        return kInvalidEntity;
    }
    const u32 index = lightCount_++;
    renderer::Light &light = lights_[index];
    light = renderer::Light{};
    light.type = renderer::LightType::Directional;
    light.direction = normalize(direction);
    light.color = color;
    light.intensity = intensity > 0.0f ? intensity : 0.0f;
    return index;
}

u32 World::addPointLight(Vec3 position, Vec3 color, f32 intensity, f32 range) noexcept
{
    if (lightCount_ >= renderer::kMaxWorldLights) {
        return kInvalidEntity;
    }
    const u32 index = lightCount_++;
    renderer::Light &light = lights_[index];
    light = renderer::Light{};
    light.type = renderer::LightType::Point;
    light.position = position;
    light.color = color;
    light.intensity = intensity > 0.0f ? intensity : 0.0f;
    light.range = range > 0.01f ? range : 0.01f;
    return index;
}

u32 World::addSpotLight(Vec3 position, Vec3 direction, Vec3 color, f32 intensity,
                        f32 range, f32 innerAngle, f32 outerAngle) noexcept
{
    if (lightCount_ >= renderer::kMaxWorldLights) {
        return kInvalidEntity;
    }
    const f32 limit = kPi * 0.5f;
    const f32 outer = clampf(outerAngle, 0.0f, limit);
    const f32 inner = clampf(innerAngle, 0.0f, outer);
    const u32 index = lightCount_++;
    renderer::Light &light = lights_[index];
    light = renderer::Light{};
    light.type = renderer::LightType::Spot;
    light.position = position;
    light.direction = normalize(direction);
    light.color = color;
    light.intensity = intensity > 0.0f ? intensity : 0.0f;
    light.range = range > 0.01f ? range : 0.01f;
    light.innerCos = std::cos(inner);
    light.outerCos = std::cos(outer);
    return index;
}

const renderer::Light &World::lightAt(u32 index) const noexcept
{
    return lights_[index < lightCount_ ? index : 0];
}

void World::buildLightBuffer(Vec3 viewPosition, renderer::LightBuffer &out) const noexcept
{
    out.count = 0;
    if (lightCount_ == 0) {
        renderer::Light &key = out.lights[0];
        key = renderer::Light{};
        key.type = renderer::LightType::Directional;
        key.direction = normalize(Vec3(-0.40f, -0.82f, -0.41f));
        key.color = Vec3(1.0f, 0.97f, 0.93f);
        key.intensity = 2.2f;
        out.count = 1;
        return;
    }

    struct Scored {
        renderer::Light light;
        f32 score;
    };
    Scored scored[renderer::kMaxWorldLights];
    u32 scoredCount = 0;
    for (u32 i = 0; i < lightCount_; ++i) {
        const renderer::Light &light = lights_[i];
        const f32 luma = 0.2126f * light.color.x + 0.7152f * light.color.y +
                         0.0722f * light.color.z;
        f32 score = light.intensity * luma;
        if (light.type != renderer::LightType::Directional) {
            const Vec3 delta = light.position - viewPosition;
            const f32 dist2 = dot(delta, delta);
            const f32 ratio2 = dist2 / (light.range * light.range);
            score *= 1.0f / (1.0f + ratio2);
            if (light.type == renderer::LightType::Spot) {
                const f32 dist = std::sqrt(dist2);
                f32 cone = 0.0f;
                if (dist > 1e-5f) {
                    const f32 cosAngle = dot(light.direction, delta / dist);
                    const f32 denom = light.innerCos - light.outerCos;
                    const f32 t = denom > 1e-5f
                                      ? clampf((cosAngle - light.outerCos) / denom, 0.0f, 1.0f)
                                      : (cosAngle >= light.innerCos ? 1.0f : 0.0f);
                    cone = t * t * (3.0f - 2.0f * t);
                }
                score *= 0.05f + 0.95f * cone;
            }
        }
        scored[scoredCount].light = light;
        scored[scoredCount].score = score;
        ++scoredCount;
    }
    for (u32 i = 1; i < scoredCount; ++i) {
        Scored current = scored[i];
        u32 j = i;
        while (j > 0 && scored[j - 1].score < current.score) {
            scored[j] = scored[j - 1];
            --j;
        }
        scored[j] = current;
    }
    const u32 keep = scoredCount < renderer::kMaxLights ? scoredCount : renderer::kMaxLights;
    for (u32 i = 0; i < keep; ++i) {
        out.lights[i] = scored[i].light;
    }
    out.count = keep;
}

void World::beginStep() noexcept
{
    for (u32 i = 0; i < slotCount_; ++i) {
        if (alive_[i] != 0u) {
            previous_[i] = local_[i];
        }
    }
}

void World::setSimpleAnimation(Entity entity, u32 clip, f32 time) noexcept
{
    if (!isValid(entity)) {
        return;
    }
    animClip_[entity.index] = clip;
    animTime_[entity.index] = (std::isfinite(time) && time >= 0.0f) ? time : 0.0f;
}

u32 World::simpleAnimationClip(Entity entity) const noexcept
{
    return isValid(entity) ? animClip_[entity.index] : 0u;
}

f32 World::simpleAnimationTime(Entity entity) const noexcept
{
    return isValid(entity) ? animTime_[entity.index] : 0.0f;
}

u32 World::serializeState(u8 *out, u32 capacity, u32 tick) const noexcept
{
    if (out == nullptr || capacity < kWorldStateHeaderBytes) {
        return 0u;
    }
    u32 count = 0u;
    for (u32 i = 0; i < slotCount_; ++i) {
        if (alive_[i] != 0u) {
            ++count;
        }
    }
    // Snapshots fit one packet: serialize the lowest slots that fit instead of
    // dropping the whole snapshot when the world grows past the budget. A
    // caller with a tiny buffer still gets 0, never a truncated packet.
    const u32 fit = (capacity - kWorldStateHeaderBytes) / kWorldStateEntityBytes;
    if (count > fit) {
        count = fit;
    }
    if (count == 0u && aliveCount_ > 0u) {
        return 0u;
    }
    const usize total = static_cast<usize>(kWorldStateHeaderBytes) +
                        static_cast<usize>(count) * kWorldStateEntityBytes;
    if (total > capacity) {
        return 0u;
    }
    putU32(out, kWorldStateMagic);
    putU16(out + 4, kWorldStateVersion);
    putU16(out + 6, 0u);
    putU32(out + 8, tick);
    putU32(out + 12, count);
    u32 offset = kWorldStateHeaderBytes;
    u32 written = 0u;
    for (u32 i = 0; i < slotCount_ && written < count; ++i) {
        if (alive_[i] == 0u) {
            continue;
        }
        ++written;
        u8 *entry = out + offset;
        putU32(entry, i);
        putU32(entry + 4, generation_[i]);
        putU32(entry + 8, floatBits(local_[i].position.x));
        putU32(entry + 12, floatBits(local_[i].position.y));
        putU32(entry + 16, floatBits(local_[i].position.z));
        putU32(entry + 20, floatBits(local_[i].rotation.x));
        putU32(entry + 24, floatBits(local_[i].rotation.y));
        putU32(entry + 28, floatBits(local_[i].rotation.z));
        putU32(entry + 32, animClip_[i]);
        putU32(entry + 36, floatBits(animTime_[i]));
        offset += kWorldStateEntityBytes;
    }
    return offset;
}

bool World::parseState(const u8 *data, u32 size, u32 &outTick,
                       WorldEntityState *outEntities, u32 maxEntities,
                       u32 &outCount) noexcept
{
    outCount = 0u;
    if (outEntities == nullptr && maxEntities > 0u) {
        return false;
    }
    u32 tick = 0u;
    u32 count = 0u;
    if (!validateStateHeader(data, size, tick, count) || count > maxEntities) {
        return false;
    }
    u32 previousSlot = 0u;
    for (u32 i = 0; i < count; ++i) {
        WorldEntityState entry{};
        if (!readStateEntity(data + kWorldStateHeaderBytes + i * kWorldStateEntityBytes, entry)) {
            return false;
        }
        if (i > 0u && entry.slot <= previousSlot) {
            return false;
        }
        previousSlot = entry.slot;
        outEntities[i] = entry;
    }
    outTick = tick;
    outCount = count;
    return true;
}

bool World::deserializeState(const u8 *data, u32 size, u32 *outTick) noexcept
{
    u32 tick = 0u;
    u32 count = 0u;
    if (!validateStateHeader(data, size, tick, count) || count > capacity_) {
        return false;
    }
    u32 previousSlot = 0u;
    for (u32 i = 0; i < count; ++i) {
        WorldEntityState entry{};
        if (!readStateEntity(data + kWorldStateHeaderBytes + i * kWorldStateEntityBytes, entry) ||
            entry.slot >= capacity_ || (i > 0u && entry.slot <= previousSlot)) {
            return false;
        }
        previousSlot = entry.slot;
    }
    clear();
    for (u32 i = 0; i < count; ++i) {
        const u8 *entry = data + kWorldStateHeaderBytes + i * kWorldStateEntityBytes;
        WorldEntityState state{};
        (void)readStateEntity(entry, state);
        const u32 slot = state.slot;
        generation_[slot] = state.generation;
        alive_[slot] = 1;
        mask_[slot] = scene::kComponentTransform | scene::kComponentName;
        local_[slot] = scene::TransformComponent{};
        local_[slot].position = state.position;
        local_[slot].rotation = state.rotation;
        previous_[slot] = local_[slot];
        animClip_[slot] = state.animationClip;
        animTime_[slot] = state.animationTime;
        if (slot + 1u > slotCount_) {
            slotCount_ = slot + 1u;
        }
        ++aliveCount_;
    }
    transformsDirty_ = true;
    updateTransforms();
    if (outTick != nullptr) {
        *outTick = tick;
    }
    return true;
}

bool World::applyState(const WorldEntityState *entities, u32 count) noexcept
{
    if ((entities == nullptr && count > 0u) || count > capacity_) {
        return false;
    }
    u32 previousSlot = 0u;
    for (u32 i = 0; i < count; ++i) {
        const WorldEntityState &entry = entities[i];
        if (entry.slot >= capacity_ || entry.generation == 0u ||
            (i > 0u && entry.slot <= previousSlot) || !std::isfinite(entry.position.x) ||
            !std::isfinite(entry.position.y) || !std::isfinite(entry.position.z) ||
            !std::isfinite(entry.rotation.x) || !std::isfinite(entry.rotation.y) ||
            !std::isfinite(entry.rotation.z) || !std::isfinite(entry.animationTime)) {
            return false;
        }
        previousSlot = entry.slot;
    }
    clear();
    for (u32 i = 0; i < count; ++i) {
        const WorldEntityState &entry = entities[i];
        const u32 slot = entry.slot;
        generation_[slot] = entry.generation;
        alive_[slot] = 1;
        mask_[slot] = scene::kComponentTransform | scene::kComponentName;
        local_[slot] = scene::TransformComponent{};
        local_[slot].position = entry.position;
        local_[slot].rotation = entry.rotation;
        previous_[slot] = local_[slot];
        animClip_[slot] = entry.animationClip;
        animTime_[slot] = entry.animationTime;
        if (slot + 1u > slotCount_) {
            slotCount_ = slot + 1u;
        }
        ++aliveCount_;
    }
    transformsDirty_ = true;
    updateTransforms();
    return true;
}

} // namespace apex
