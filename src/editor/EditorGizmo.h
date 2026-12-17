#pragma once

// Translate / rotate / scale gizmo math, shared by the editor window and the
// headless checks. Drags are previewed directly on the scene, then committed
// as one Transform command on release (or cancelled back to the initial state).

#include <vector>

#include "editor/EditorDocument.h"

namespace apex::editor {

enum class GizmoMode : u8 {
    Translate = 0,
    Rotate,
    Scale,
};

enum class GizmoAxis : u8 {
    X = 0,
    Y,
    Z,
};

struct GizmoSettings {
    GizmoMode mode = GizmoMode::Translate;
    bool snap = false;
    f32 translateStep = 0.5f;
    f32 rotateStepDegrees = 15.0f;
    f32 scaleStep = 0.25f;
};

struct GizmoEntry {
    NodeId id = kNoNode;
    scene::TransformComponent initial{};
};

struct GizmoDragState {
    bool active = false;
    GizmoAxis axis = GizmoAxis::X;
    GizmoSettings settings{};
    Vec3 pivot{};
    std::vector<GizmoEntry> entries;
    f32 rawDelta = 0.0f;
    f32 appliedDelta = 0.0f;
};

[[nodiscard]] Vec3 gizmoAxisVector(GizmoAxis axis) noexcept;
[[nodiscard]] f32 gizmoSnap(f32 value, f32 step) noexcept;
[[nodiscard]] f32 gizmoStepRadians(const GizmoSettings &settings) noexcept;
// Returns the snapped delta for the active mode.
[[nodiscard]] f32 gizmoSnappedDelta(const GizmoSettings &settings, f32 rawDelta) noexcept;
// Writes the preview transform for every entry, starting from its initial
// transform each time, so drags are reversible and never accumulate error.
void applyGizmoPreview(EditorScene &scene, const GizmoDragState &drag, f32 appliedDelta);

} // namespace apex::editor
