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
include/apex   API publique : ApexCore.h (Config, Game, Engine, World, Camera)
src/core       moteur : boucle à pas fixe, fenêtre, monde SoA, moniteur de frame
src/demo       jeu d'exemple écrit uniquement avec l'API publique
src/games      trois jeux complets : plateforme 2D, aim trainer, conduite 3D
src/memory     ArenaAllocator (linéaire) et StaticPool (pool fixe)
src/math       caméra (GLM, uniquement les en-têtes nécessaires)
src/renderer   shader unique, maillages DSA, instancing, upload de texture
shaders        basic.vert / basic.frag
third_party    GLFW 3.4, GLM 1.0.1, GLAD 4.5 core, cgltf, stb_image
```

Cibles : la bibliothèque statique `apexcore` (le moteur) et quatre exécutables
(`ApexCore` la démo, `ApexPlatformer`, `ApexAimTrainer`, `ApexDrive`).

## utiliser le moteur

L'API publique tient dans un seul en-tête : `include/apex/ApexCore.h`. Copie
`src/demo/DemoGame.cpp` pour commencer une scène.

```cpp
#include "apex/ApexCore.h"

class MaScene final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override {
        engine.camera().lookFrom(glm::vec3(0.0f, 12.0f, 22.0f),
                                 glm::vec3(0.0f, 1.0f, 0.0f));
        for (apex::u32 i = 0; i < 64; ++i) {
            engine.world().spawn(
                glm::vec3(static_cast<apex::f32>(i) * 2.0f - 64.0f, 0.5f, 0.0f),
                glm::vec3(1.0f));
        }
    }

    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override {
        time_ += dt;
        apex::World &world = engine.world();
        for (apex::u32 i = 0; i < world.count(); ++i) {
            world.setRotationY(i, time_);
        }
    }

private:
    apex::f32 time_ = 0.0f;
};

int main() {
    apex::Config config;
    config.title = "Ma scene";
    apex::Engine engine;
    if (!engine.init(config)) return 1;
    MaScene scene;
    const bool ran = engine.run(scene);
    engine.shutdown();
    return ran ? 0 : 1;
}
```

| Élément | Rôle |
| --- | --- |
| `apex::Config` | titre, taille, capacité d'entités, taille de l'arène |
| `apex::Game` | `onStart`, `onFixedUpdate`, `onShutdown` |
| `apex::Engine` | `init`, `run`, `shutdown`, `quit`, `isKeyDown`, `setStatus`, `setGridVisible`, `setClearColor`, `setMouseCaptured`, `mouseDelta`, `isMouseDown`, `mouseClicked`, `world`, `camera`, `fps`, `frameMs`, `arenaUsedBytes` |
| `apex::World` | `spawn(position, taille)`, `clear`, `setPosition`, `setScale`, `setRotationY`, `setColor`, `count` |
| `apex::Camera` | `lookFrom(position, cible)`, `setPerspective(fov)`, `setOrthographic(demi-hauteur)` |

Règles à respecter dans les rappels :

- `onFixedUpdate` reçoit toujours `1/60` s. Ne lis pas l'horloge : le moteur
  fournit le temps, pour que la simulation reste reproductible.
- Aucune allocation : pas de `new`, `malloc`, `std::vector` ni `std::string`.
  La capacité du monde est fixée dans `Config` et `spawn()` refuse au-delà.
- Les positions sont en espace monde, l'échelle vaut 1 pour un cube d'une unité,
  et une entité est un cube pour l'instant.

Pour lier le moteur à un autre projet :

```cmake
add_subdirectory(chemin/vers/ApexCore)
target_link_libraries(MonJeu PRIVATE apexcore)
```

Les shaders sont lus dans `shaders/` au démarrage ; le chemin compilé pointe
vers le dossier source d'ApexCore.

## Trois jeux d'exemple

Chaque jeu tient dans un seul fichier de `src/games/` et n'utilise que l'API
publique. Ils servent de point de départ pour trois genres différents.

| Exécutable | Type | Commandes |
| --- | --- | --- |
| `ApexPlatformer` | plateforme 2D type Mario, caméra orthographique, collisions AABB, gravité, saut, pièces | A/D ou flèches, Espace pour sauter, R pour recommencer |
| `ApexAimTrainer` | aim trainer 3D à la première personne, souris capturée, cibles qui réapparaissent, session de 60 s | souris pour viser, clic gauche pour tirer, R pour relancer |
| `ApexDrive` | simulateur de conduite 3D avec physique : modèle bicyclette (empattement, angle de braquage, force moteur, traînée, perte d'adhérence hors piste) | W/S accélérer et freiner, A/D braquer, R pour repartir |

La plateforme 2D utilise `setOrthographic()` et cache la grille. L'aim trainer
capture le curseur et affiche son score dans le titre. Le simulateur calcule
`heading += (vitesse / empattement) * tan(braquage) * dt` et applique une
traînée quadratique ; hors de la bande de route, la vitesse chute vite.

Les scores et compteurs passent par `Engine::setStatus()`, affiché dans la barre
de titre : aucune bibliothèque d'interface n'est nécessaire.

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
- Les quatre exécutables se lancent sous Mesa llvmpipe (OpenGL logiciel) et
  leurs titres évoluent :
  `ApexPlatformer` → `FPS: 258 | Pieces: 0/9 | Distance: 0 m | Sauts: 0`,
  `ApexAimTrainer` → `FPS: 270 | Score: 0 | Precision: 0% | Temps: 8 s`,
  `ApexDrive` → `FPS: 157 | Vitesse: 0 km/h | Distance: 0 m | PISTE`.
- Le GPU de la machine de test (Intel HD 5500) plafonne à OpenGL 4.4 sans DSA :
  le rendu accéléré demande une carte 4.5 ou plus récente.
- Les entrées clavier et souris n'ont pas été testées (aucune frappe envoyée
  sur la machine de test), et l'image n'a pas été contrôlée visuellement.
- Le RSS n'est pas représentatif sous rendu logiciel : le JIT LLVM de Mesa
domine la mesure.

## Étape suivante

`third_party/cgltf/cgltf.h` est déjà présent et prêt pour le chargement de
modèles glTF, avec l'arène comme allocateur de chargement.
