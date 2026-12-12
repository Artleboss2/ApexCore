# ApexCore

Socle d'un moteur de jeu 3D minimaliste, déterministe et économe en mémoire.
C++20, GLFW, OpenGL 4.5 core en Direct State Access (GLAD), GLM, cgltf et
stb_image. Toutes les dépendances sont dans `third_party/` : la compilation ne
demande aucun accès réseau.

## Compiler et lancer

Prérequis : CMake ≥ 3.20, un compilateur C++20, et les paquets de développement
X11 de GLFW (`libx11-dev`, `libxrandr-dev`, `libxinerama-dev`, `libxcursor-dev`,
`libxi-dev`, `libxext-dev`).

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/ApexCore
```

Sur un système uniquement Wayland : `-DGLFW_BUILD_WAYLAND=ON` (exige
`wayland-scanner` et `libxkbcommon-dev`).

Sous Windows, avec MSYS2 UCRT64 (testé avec g++ 15.2 et CMake 4.2) :

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/ApexCore.exe
```

Aucune bibliothèque X11 n'est nécessaire sous Windows.

Le moteur demande un contexte **OpenGL 4.5 core avec Direct State Access**. Un
pilote limité à la 4.4 (Intel HD 5500 par exemple) refuse ce contexte et
l'application s'arrête sur un message explicite.

Échap ferme la fenêtre. Le titre affiche
`ApexCore | FPS: XX | Frame: X.XX ms | RAM Arena: X.XX Mo`.

## Arborescence

```
src/core       boucle à pas fixe, fenêtre, monde SoA, moniteur de frame
src/memory     ArenaAllocator (linéaire) et StaticPool (pool fixe)
src/math       caméra (GLM, uniquement les en-têtes nécessaires)
src/renderer   shader unique, maillages DSA, instancing, upload de texture
shaders        basic.vert / basic.frag
third_party    GLFW 3.4, GLM 1.0.1, GLAD 4.5 core, cgltf, stb_image
```

## Règles mémoire respectées

- **Une seule allocation système** : l'arène réserve 8 Mio au démarrage
  (`src/memory/ArenaAllocator.cpp`). Ensuite, allouer coûte quatre opérations
  entières, sans en-tête de bloc ni fragmentation.
- **Zéro allocation par frame** : `World::update`, `World::writeInstances` et
  `Renderer::drawWorld` ne font que des écritures dans des tableaux
  pré-alloués. Aucun `new`, `malloc`, `std::vector::push_back` ni `std::string`
  dans le chemin de la boucle. Le titre est écrit dans un tampon de pile de
  160 octets avec `snprintf`.
- **Pools statiques** : les maillages viennent de `StaticPool<Mesh, 2>`, dont le
  stockage est dans l'objet ; aucun handle GPU n'est alloué dynamiquement.
- **Données orientées cache (SoA)** : une entité = 8 octets par champ × 8
  champs = 32 octets, répartis en 8 tableaux contigus (32 Kio pour 1024
  entités). La boucle de simulation avance en ligne droite dans la mémoire.
- **Libération CPU immédiate** : les sources GLSL sont lues dans l'arène,
  compilées, puis `arena.reset()` les libère. `uploadTexture2D()` libère les
  pixels avec `stbi_image_free` juste après `glTextureSubImage2D`. Les
  géométries sont dans des buffers immuables (`glNamedBufferStorage`, flags 0) :
  le pilote peut ne garder qu'une copie VRAM.
- **Pas de MSAA** : un tampon multisample 1280×720 coûterait plusieurs Mo, pour
  aucune information utile à la grille et aux cubes.
- **Instancing compact** : 32 octets par instance (position + échelle + angle)
  au lieu d'une `mat4` de 64 octets ; 4096 instances = 128 Kio de staging.

Le flux d'instances est un buffer de taille immuable mis à jour par
`glNamedBufferSubData` (pas de réallocation, pas de resynchronisation implicite
côté CPU). Tout l'état OpenGL fixe est réglé une fois au démarrage via DSA : les
appels `glBind*` de la boucle se limitent au VAO et au programme.

## Boucle

Pas fixe 60 Hz (`kFixedTimestep = 1/60`), rendu non borné
(`glfwSwapInterval(0)`). Le temps mural est accumulé puis consommé par tranches
exactes : la simulation est reproductible, et `alpha` interpole l'état visuel
entre deux pas. Le delta est plafonné à 250 ms pour éviter une rafale de pas
après un gel de la fenêtre.

## État des vérifications

- Compilation Windows complète (MSYS2 UCRT64, g++ 15.2, CMake 4.2) en
  `-O3 -fno-exceptions -fno-rtti -Wall -Wextra -Werror` : aucune sortie du
  compilateur.
- Shaders validés (link GLSL desktop), puis compilés par le pilote au démarrage.
- Allocateur et pool vérifiés (alignement, refus de dépassement, reset, réemploi
  de slot).
- Boucle de rendu exécutée sous Mesa llvmpipe (OpenGL logiciel) : titre stable
  `ApexCore | FPS: 39 | Frame: 25.56 ms | RAM Arena: 0.03 Mo` avec 1024
  instances. Le GPU de la machine de test (Intel HD 5500) plafonne à OpenGL 4.4
  sans DSA : le rendu accéléré demande une carte 4.5 ou plus récente.
- Image non contrôlée visuellement, et RSS non représentatif sous rendu
  logiciel (le JIT LLVM de Mesa domine la mesure).

## Étape suivante

`third_party/cgltf/cgltf.h` est déjà présent et prêt pour le chargement de
modèles glTF, avec l'arène comme allocateur de chargement.
