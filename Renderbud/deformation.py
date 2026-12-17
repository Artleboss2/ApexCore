"""Impact deformation model, the Python twin of physics/deformation.cpp.

A collision marks a surface only when its impact speed reaches a threshold.
Then the kinetic energy (0.5 * mass * speed^2), divided by the surface
hardness, picks:

* a scratch for a light grazing hit,
* a bump for a medium hit,
* a dent for a heavy hit (for example a one-tonne car).

The formulas and defaults match the C++ engine so a script predicts the marks
the engine produces.
"""

from dataclasses import dataclass, field
from typing import List, Optional

SCRATCH = "scratch"
BUMP = "bump"
DENT = "dent"

CRATE_MASS_KG = 10.0
CAR_MASS_KG = 1000.0
CHARACTER_MASS_KG = 75.0


def _clamp(value: float, low: float, high: float) -> float:
    return low if value < low else high if value > high else value


@dataclass(frozen=True)
class Vec3:
    x: float = 0.0
    y: float = 0.0
    z: float = 0.0


@dataclass
class SurfaceMaterial:
    """Surface hardness: 1.0 = steel reference, 0.4 = soft wood, 4 = hardened plate."""

    hardness: float = 1.0


@dataclass
class DeformationImpact:
    point: Vec3 = field(default_factory=lambda: Vec3(0.0, 0.0, 0.0))
    normal: Vec3 = field(default_factory=lambda: Vec3(0.0, 1.0, 0.0))
    direction: Vec3 = field(default_factory=lambda: Vec3(1.0, 0.0, 0.0))
    speed: float = 0.0  # impact speed along the normal, m/s
    mass: float = 1.0  # mass of the striking body, kg
    radius: float = 0.10  # contact radius, m


@dataclass
class DeformationMark:
    type: str = SCRATCH
    point: Vec3 = field(default_factory=lambda: Vec3(0.0, 0.0, 0.0))
    normal: Vec3 = field(default_factory=lambda: Vec3(0.0, 1.0, 0.0))
    direction: Vec3 = field(default_factory=lambda: Vec3(1.0, 0.0, 0.0))
    depth: float = 0.0
    radius: float = 0.0
    severity: float = 0.0


@dataclass
class DeformationResult:
    deformed: bool = False
    type: str = SCRATCH
    depth: float = 0.0
    radius: float = 0.0
    severity: float = 0.0
    energy: float = 0.0


@dataclass
class DeformationConfig:
    scratch_speed: float = 0.8
    bump_energy: float = 8.0
    dent_energy: float = 80.0
    max_depth: float = 0.05
    scratch_depth: float = 0.002
    max_marks_per_body: int = 64


def impact_energy(mass: float, speed: float) -> float:
    """Kinetic energy in joules (0.5 * m * v^2)."""
    if mass <= 0.0 or speed <= 0.0:
        return 0.0
    return 0.5 * mass * speed * speed


def evaluate_impact(
    impact: DeformationImpact,
    surface: Optional[SurfaceMaterial] = None,
    config: Optional[DeformationConfig] = None,
) -> DeformationResult:
    """Classify one impact into nothing, a scratch, a bump or a dent."""
    surface = surface or SurfaceMaterial()
    config = config or DeformationConfig()
    result = DeformationResult()
    if impact.speed <= 0.0 or impact.mass <= 0.0:
        return result
    result.energy = impact_energy(impact.mass, impact.speed)
    if impact.speed < config.scratch_speed or result.energy <= 0.0:
        return result
    hardness = _clamp(surface.hardness, 0.05, 100.0)
    effective = result.energy / hardness
    contact_radius = impact.radius if impact.radius > 0.0 else 0.10

    if effective >= config.dent_energy:
        excess = (effective - config.dent_energy) / config.dent_energy
        result.type = DENT
        result.severity = _clamp(0.30 + 0.35 * excess, 0.30, 1.0)
        result.depth = config.max_depth * result.severity
        result.radius = contact_radius * (0.75 + 0.55 * result.severity)
        result.deformed = True
        return result
    if effective >= config.bump_energy:
        span = config.dent_energy - config.bump_energy
        t = (effective - config.bump_energy) / span if span > 1e-6 else 1.0
        result.type = BUMP
        result.severity = _clamp(0.15 + 0.75 * t, 0.15, 0.90)
        result.depth = config.max_depth * 0.45 * result.severity
        result.radius = contact_radius * (0.55 + 0.55 * result.severity)
        result.deformed = True
        return result
    t = effective / config.bump_energy if config.bump_energy > 1e-6 else 1.0
    result.type = SCRATCH
    result.severity = _clamp(t, 0.05, 1.0)
    result.depth = config.scratch_depth * result.severity
    result.radius = contact_radius * (0.18 + 0.20 * result.severity)
    result.deformed = True
    return result


class DeformationSystem:
    """Bounded per-body mark list with accumulated damage, like the engine one."""

    def __init__(self, config: Optional[DeformationConfig] = None):
        self.config = config or DeformationConfig()
        self._marks: dict = {}
        self._damage: dict = {}

    def apply(
        self,
        body: int,
        impact: DeformationImpact,
        surface: Optional[SurfaceMaterial] = None,
    ) -> DeformationResult:
        result = evaluate_impact(impact, surface, self.config)
        if not result.deformed:
            return result
        marks = self._marks.setdefault(body, [])
        mark = DeformationMark(
            type=result.type,
            point=impact.point,
            normal=impact.normal,
            direction=impact.direction,
            depth=result.depth,
            radius=result.radius,
            severity=result.severity,
        )
        limit = self.config.max_marks_per_body
        if len(marks) < limit:
            marks.append(mark)
        elif limit > 0:
            weakest = min(range(len(marks)), key=lambda i: marks[i].severity)
            if mark.severity > marks[weakest].severity:
                marks[weakest] = mark
        self._damage[body] = self._damage.get(body, 0.0) + result.depth * 3.141592653589793 * result.radius * result.radius
        return result

    def marks(self, body: int) -> List[DeformationMark]:
        return list(self._marks.get(body, []))

    def mark_count(self, body: int) -> int:
        return len(self._marks.get(body, []))

    def damage(self, body: int) -> float:
        return self._damage.get(body, 0.0)

    def remove_body(self, body: int) -> None:
        self._marks.pop(body, None)
        self._damage.pop(body, None)
