# 3D models

The prop models of Renderbud are made with **[Forgent3D](https://www.forgent3d.com/en/agents)**,
the CAD platform that turns a described part into real geometry. Forgent3D writes
editable parametric code, shows the solid, and exports the mesh the engine bakes.

Nothing here is needed to build the engine: the models are baked into a C++
header, and without that header the engine still compiles.

| File | Role |
| --- | --- |
| `crate.scad` | the parametric source of the wooden crate |
| `crate.stl` | the same part as a mesh, 192 triangles |
| `forgent3d_link.sh` | prints the Forgent3D link that opens a source in the browser |
| `../packaging/models/bake.cpp` | the STL to header baker |
| `../packaging/models/bake_models.sh` | runs the baker on a model |

## Open a model in Forgent3D

```sh
./models/forgent3d_link.sh models/crate.scad
```

The command prints a link such as
`https://app.forgent3d.com/scad#code=<base64>`. Open it: the crate appears at
once, with its sizes as sliders, and no account is needed. The code travels in
the fragment of the URL, so the page renders it in the browser and nothing is
uploaded.

Change a size (`SIZE`, `BEAM`, `SLAT`), check the shape, then export the STL.
Forgent3D also gives a STEP file, which keeps true surfaces for a CAD program;
the engine wants the STL. Save it as `models/crate.stl` and bake again, and the
part in the three programs is the one you see in Forgent3D.

The `crate.stl` of this folder holds the same part, so the build works before
anybody opens the site. Replace it with your export when you change a size.

Other parts come from the Forgent3D generators, and the parameters travel in the
link: a spur gear is
`https://www.forgent3d.com/en/generators/spur-gear-generator?MODULE=2&TEETH=30`,
a box with a lid, a pulley, a bracket and a flange work the same way. Export the
STL from the generator page, put it in this folder, and bake it.

## Bake a model into the engine

```sh
./packaging/models/bake_models.sh                      # models/crate.stl
./packaging/models/bake_models.sh models/my_part.stl   # another part
```

The baker compiles with the same compiler as the engine, reads the STL (ASCII or
binary) and writes `src/renderer/prop_mesh.h`:

- the mesh is centred on its bounding box and scaled so its longest side is 1,
  which is the engine rule: an entity scale of 1 is one unit;
- each vertex keeps the facet normal of the STL, so a crate stays sharp and a
  curved part keeps the normals the CAD tool computed;
- each vertex gets a 0..1 UV from its position, so a wood or metal tile covers
  the part instead of stretching over it.

Then build as usual (`cmake --build build`). The model is compiled in: no file is
read when a game starts, which is the rule of the project.

## Use the baked model

The baked model takes the mesh `Mesh::Prop` in C++, and the name `crate` in a
scene:

```text
crate 5.5 0.9 9 1.8 1.8 1.8 wood .92 .64 .52
```

`crate x y z sizeX sizeY sizeZ texture [r g b]`, like every scene line. The model
is centred, so `y` is half of its height when it stands on the ground.

In C++:

```cpp
const apex::u32 box = engine.world().spawn(apex::Mesh::Prop, apex::Vec3(5.5f, 0.9f, 9.0f),
                                           apex::Vec3(1.8f));
engine.world().setTexture(box, apex::Texture::Wood);
```

`ApexDrive` puts three crates beside the start line and `scenes/courtyard.apex`
places three in the courtyard. One slot only: a second model means replacing
`prop_mesh.h`, and a model per prop would need a mesh array in `Geometry`, which
the project will add when a game needs it.

## Why a bake and not a loader

The engine has no file loader, no image decoder and no STL parser at run time, on
purpose: a missing file cannot break a program that reads none. A model becomes
constants in the executable, which is why a game is 3.2 MB and starts at once.
The cost is a build step, which is the command above.
