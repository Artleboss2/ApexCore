#include "editor/EditorGizmo.h"

#include <cmath>

namespace apex::editor {

namespace {

f32 getAxis(Vec3 v, GizmoAxis axis) noexcept
{
    switch (axis) {
    case GizmoAxis::X:
        return v.x;
    case GizmoAxis::Y:
        return v.y;
    case GizmoAxis::Z:
        return v.z;
    default:
        return v.x;
    }
}

Vec3 setAxis(Vec3 v, GizmoAxis axis, f32 value) noexcept
{
    switch (axis) {
    case GizmoAxis::X:
        v.x = value;
        break;
    case GizmoAxis::Y:
        v.y = value;
        break;
    case GizmoAxis::Z:
        v.z = value;
        break;
    default:
        break;
    }
    return v;
}

} // namespace

Vec3 gizmoAxisVector(GizmoAxis axis) noexcept
{
    switch (axis) {
    case GizmoAxis::X:
        return Vec3(1.0f, 0.0f, 0.0f);
    case GizmoAxis::Y:
        return Vec3(0.0f, 1.0f, 0.0f);
    case GizmoAxis::Z:
        return Vec3(0.0f, 0.0f, 1.0f);
    default:
        return Vec3(1.0f, 0.0f, 0.0f);
    }
}

f32 gizmoSnap(f32 value, f32 step) noexcept
{
    if (step <= 1e-6f) {
        return value;
    }
    return std::round(value / step) * step;
}

f32 gizmoStepRadians(const GizmoSettings &settings) noexcept
{
    return settings.rotateStepDegrees * (kPi / 180.0f);
}

f32 gizmoSnappedDelta(const GizmoSettings &settings, f32 rawDelta) noexcept
{
    f32 step = 0.0f;
    switch (settings.mode) {
    case GizmoMode::Translate:
        step = settings.translateStep;
        break;
    case GizmoMode::Rotate:
        step = gizmoStepRadians(settings);
        break;
    case GizmoMode::Scale:
        step = settings.scaleStep;
        break;
    }
    if (!settings.snap) {
        return rawDelta;
    }
    return gizmoSnap(rawDelta, step);
}

void applyGizmoPreview(EditorScene &scene, const GizmoDragState &drag, f32 appliedDelta)
{
    const Vec3 axisVector = gizmoAxisVector(drag.axis);
    const Quat rotation = quatFromAxisAngle(axisVector, appliedDelta);
    const Mat4 rotationMatrix = quatToMat4(rotation);
    for (const GizmoEntry &entry : drag.entries) {
        SceneNode *node = scene.find(entry.id);
        if (node == nullptr) {
            continue;
        }
        scene::TransformComponent transform = entry.initial;
        switch (drag.settings.mode) {
        case GizmoMode::Translate:
            transform.position = entry.initial.position + axisVector * appliedDelta;
            break;
        case GizmoMode::Rotate: {
            const Vec3 relative = entry.initial.position - drag.pivot;
            transform.position = drag.pivot + transformPoint(rotationMatrix, relative);
            const Quat initial = quatFromEulerYXZ(entry.initial.rotation);
            transform.rotation = eulerYXZFromQuat(quatMultiply(rotation, initial));
            break;
        }
        case GizmoMode::Scale: {
            const f32 initialScale = getAxis(entry.initial.scale, drag.axis);
            const f32 newScale = initialScale + appliedDelta < 0.01f
                                     ? 0.01f
                                     : initialScale + appliedDelta;
            transform.scale = setAxis(entry.initial.scale, drag.axis, newScale);
            if (drag.entries.size() > 1u) {
                const f32 ratio = initialScale > 0.01f ? newScale / initialScale : 1.0f;
                Vec3 relative = entry.initial.position - drag.pivot;
                relative = setAxis(relative, drag.axis, getAxis(relative, drag.axis) * ratio);
                transform.position = drag.pivot + relative;
            }
            break;
        }
        }
        node->transform = transform;
    }
}

} // namespace apex::editor
