"""Renderbud Python helpers.

The engine itself is C++. This package exposes the pure-Python twin of engine
subsystems that scripts can import directly:

    from Renderbud import deformation

    mark = deformation.evaluate_impact(
        deformation.DeformationImpact(speed=1.4, mass=10.0),   # 10 kg crate
        deformation.SurfaceMaterial(hardness=1.0),            # steel
    )
    if mark.deformed:
        print(mark.type, round(mark.depth, 4))
"""

from . import deformation

__all__ = ["deformation"]
