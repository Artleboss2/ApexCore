// Renderbud prop: a wooden crate, parametric.
//
// This file is the source of models/crate.stl. Open it in the Forgent3D
// OpenSCAD viewer to change a size and export a new STL:
//
//   https://app.forgent3d.com/scad#code=<base64 of this file>
//
// The generator in models/README.md builds that link for you. Twelve beams make
// the frame, four slats close the bottom, and the four side panels are left open
// so the crate reads as a crate from every angle.

SIZE = 12;   // outside size, in engine units
BEAM = 1.4;  // frame thickness
SLAT = 1.0;  // bottom slat thickness
GAP = 0.2;   // clearance so no face is coplanar with another

module beam_x(y, z) { translate([0, y, z]) cube([SIZE, BEAM, BEAM], center = true); }
module beam_y(x, z) { translate([x, 0, z]) cube([BEAM, SIZE, BEAM], center = true); }
module beam_z(x, y) { translate([x, y, 0]) cube([BEAM, BEAM, SIZE], center = true); }

module crate() {
    h = SIZE / 2 - BEAM / 2;

    // Four vertical posts.
    for (x = [-h, h]) for (y = [-h, h]) beam_z(x, y);

    // Eight horizontal rails, top and bottom rings.
    for (z = [-h, h]) {
        for (y = [-h, h]) beam_x(y, z);
        for (x = [-h, h]) beam_y(x, z);
    }

    // Four bottom slats, slightly inside the rails.
    n = 4;
    for (i = [0 : n - 1]) {
        x = -SIZE / 2 + BEAM + (i + 0.5) * (SIZE - 2 * BEAM) / n;
        translate([x, 0, SIZE / 2 - BEAM - SLAT / 2 - GAP])
            cube([(SIZE - 2 * BEAM) / n - BEAM * 0.4, SIZE - BEAM * 1.6, SLAT], center = true);
    }
}

crate();
