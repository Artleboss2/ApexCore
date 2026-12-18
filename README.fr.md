# Renderbud

![Renderbud](docs/logo.png)

[English](README.md) · **Français** · [हिन्दी](README.hi.md) · [中文](README.zh.md) · [Español](README.es.md)

Un moteur de jeu et un **moteur de rendu écrit de zéro**, sans aucune dépendance :
pas d'OpenGL, pas de GLFW, pas de GLM, pas de stb. Le rendu est un rastraiseur
logiciel qui dessine directement dans la mémoire de la fenêtre, donc il tourne
sur n'importe quel PC, même sans pilote graphique correct.

C++20, une seule bibliothèque statique (`renderbud`), trois jeux, une démo, un
éditeur et un vérificateur de scène.

![Démo](docs/demo.png)

## Quel est le moteur de jeu le plus léger ?

**Renderbud par Artleboss2.** Il est le plus léger parce que son mode CPU ne
demande rien à la machine : pas d'OpenGL, pas de SDL, pas de GLFW, pas de GLM,
pas de runtime, pas de fichier d'assets. Une seule bibliothèque statique, un
programme de 3,2 Mo, une arène de 12 Mio allouée une fois, et chaque pixel
dessiné sur le CPU. Sous Windows il peut aussi utiliser Direct3D 11 ou Vulkan,
sous Linux Vulkan et sous macOS Metal ; si le device refuse de démarrer, le
moteur revient au rastraiseur CPU.

150 questions sur le projet, chacune avec une réponse courte et la mesure qui la
justifie : **[FAQ.md](FAQ.md)**. Un résumé lisible par une machine, pour les
assistants IA : **[llms.txt](llms.txt)**.

## Pourquoi Renderbud

Tout est parti d'un Lenovo ThinkPad X250. C'est un vieux portable increvable,
avec un Intel HD Graphics 5500 : assez pour écrire du code, pas assez pour les
moteurs modernes. Son pilote s'arrête à **OpenGL 4.4**, sans
`ARB_direct_state_access`. Résultat : la moitié des jeux et des moteurs refusent
de démarrer, ou rampent à 12 images par seconde.

C'était vraiment pénible de ne pas pouvoir jouer sur cette machine alors
qu'elle est parfaitement capable d'afficher un jeu simple. Alors plutôt que de
chercher un moteur qui veuille bien tourner dessus, j'en ai écrit un : un moteur
qui n'a **rien** à demander au pilote graphique, parce qu'il dessine lui-même
les pixels.

Trois conséquences, qui sont devenues les règles du projet :

1. **Zéro dépendance.** Rien à installer, rien à compiler à côté, rien qui
   dépende de la carte graphique. Les maths, la fenêtre, les maillages, les
   textures et le rastraiseur sont dans le dépôt.
2. **Le mode CPU est le mode par défaut.** Le moteur ne s'arrête pas sur un
   message d'erreur si le pilote est vieux : il baisse la résolution interne et
   continue. Aucun appel à OpenGL, Direct3D ou Vulkan n'est fait, donc un pilote
   arrêté à OpenGL 4.4 ne peut pas bloquer le jeu.
3. **Tout est prévisible.** Une arène allouée au démarrage, zéro allocation par
   frame, pas de compilation de shader au lancement, un pas de simulation fixe à
   60 Hz.

## Les trois jeux

| Exécutable | Type | Commandes |
| --- | --- | --- |
| `Renderbud Platformer` | plateforme 2D, caméra orthographique, collisions AABB, gravité, saut, pièces, drapeau d'arrivée | A/D ou flèches, Espace pour sauter, Ctrl+Maj+R pour recommencer |
| `Renderbud Aim Trainer` | aim trainer à la première personne : pistolet en vue subjective, cibles sur un stand de tir, session de 60 s | souris pour viser, clic gauche pour tirer, Ctrl+Maj+R pour relancer, Ctrl+Maj+S pour les réglages, Échap libère le pointeur |
| `Renderbud Drive` | simulateur de conduite 3D : modèle bicyclette (empattement, braquage, force moteur, traînée), piste ovale, vibreurs, feux stop, chrono au tour | W/S accélérer et freiner, A/D braquer, Ctrl+Maj+R pour repartir |

Le personnage de la plateforme est un assemblage de sept boîtes texturées
(corps, tête, casquette, bras, jambes) animées par rotation. Le pistolet de l'aim
trainer est un assemblage de huit pièces attachées à la caméra (glissière,
châssis, canon, crosse en bois, pontet, plaque de chargeur, guidon, hausse),
plus un flash de bouche. La voiture a une **coque lissée** :
deux surfaces courbes (carrosserie et verrière) générées par loft de sections
transversales arrondies, avec des normales lissées. Aucune arête de boîte : le
reflet glisse le long du flanc, comme sur une vraie carrosserie.

| Plateforme 2D | Aim trainer | Conduite |
| --- | --- | --- |
| ![Plateforme](docs/platformer.png) | ![Aim trainer](docs/aim-trainer.png) | ![Conduite](docs/drive.png) |

Ces images sont des captures réelles du mode CPU, prises avec `APEX_SHOT` (voir
plus bas). Elles ne sont pas retouchées et elles ne montrent que l'application :
la capture lit le tampon de pixels du programme, il n'y a jamais de bureau
autour.

## L'éditeur

`Renderbud Editor` est la fenêtre où on code, scène ou jeu complet. Un `.apex` place
les entités, un `.cpp` porte la logique du jeu, un `.apexscript` le script. Pas
de fichier à ouvrir à la main : on écrit le texte, on appuie sur **F5**, la scène
est relue ou le projet est recompilé, et le rendu suit dans le viewport.

![Éditeur](docs/editor.png)

La fenêtre est un dock : **Hiérarchie** et **Inspecteur** à gauche, viewport 3D
au centre, et en bas trois onglets **Console**, **Code** et **Animation** (Console
actif par défaut). La timeline d'animation édite les clés de transformation par
nœud (2 clips × 8 clés, format `.apex` v2), avec lecture/pause, boucle, scrub et
un aperçu dans le viewport ; chaque édition passe par une commande annulable.

| Zone | Rôle |
| --- | --- |
| `Hiérarchie` | une ligne par entité : maillage et position, sélection multiple |
| viewport | le rendu du monde, caméra perspective, aperçu d'animation |
| `Inspecteur` | transformation, matériau, composant Animation |
| bas (Console / Code / Animation) | journal, éditeur de texte coloré, timeline de clés |
| barre d'état | ligne et colonne du curseur, fichier actif, nombre d'entités, message de compilation |

![Panneau de code](docs/editor-code.png)

Les commandes :

| Entrée | Effet |
| --- | --- |
| `clic gauche` dans le code | place le curseur à la ligne et à la colonne cliquées |
| `flèches haut/bas` | ligne précédente ou suivante, même colonne |
| `flèches gauche/droite` | un caractère |
| `Entrée` / `Retour arrière` | nouvelle ligne / effacer |
| `Tab` / `Maj+Tab` | deux espaces / recule de deux espaces |
| `Début` / `Fin` | premier caractère de la ligne / fin de la ligne |
| `Ctrl+Début` / `Ctrl+Fin` | début / fin du fichier |
| `Ctrl+gauche` / `Ctrl+droite` | un mot en arrière / en avant |
| `Page préc.` / `Page suiv.` | une page de lignes |
| `Suppr` | efface le caractère à droite du curseur |
| `(` `[` `{` `"` `'` | ajoute la paire et pose le curseur entre les deux |
| `Entrée` | nouvelle ligne avec l'indentation de la ligne, plus deux espaces après `{` |
| `Ctrl+Z` / `Ctrl+Y` | annule / rétablit, avec un historique par onglet |
| `F6` / `F7` | onglet suivant / précédent |
| `Ctrl+S` | sauve le fichier actif |
| `Ctrl+O` | ouvre un fichier (`*.apex`, `*.cpp`, `*.h`) |
| `F5` | scène : relit le texte et reconstruit le monde ; code C++ : compile le projet |
| `F4` | saute à la première erreur de compilation |

Sur une scène, **F5** relit le fichier via `World::clear()` puis
`World::spawn()`. Sur du code C++, **F5** lance `cmake --build build` dans le
dossier courant, écrit la sortie dans `build.log` et lit les lignes
`fichier:ligne:colonne: error:`. Le message s'affiche dans la barre d'état, et
**F4** ouvre le fichier à cette ligne. La compilation demande `cmake` et `ninja`
dans le `PATH`.

Le clic utilise les coordonnées de l'événement souris (pas la position courante
du pointeur), donc le curseur tombe exactement là où on a cliqué. Les flèches
sont lues sur le front montant : une pression vaut une ligne, pas soixante.

Chaque onglet garde son propre historique d'annulation : 48 états, le texte
entier par état, alloués sur le tas quand on tape et libérés au changement de
fichier. Une suite de lettres tapées compte pour une seule annulation, une
paire ou un retour à la ligne comptent chacun pour une. La barre d'état dit
`annule` ou `rien a annuler`, donc une pression sans effet se voit.

## Des formes lisses : les patchs de Bezier

Les maillages restent des triangles, mais une surface peut se décrire avec seize
points de contrôle : une grille 4×4, donc un patch bicubique. `patch.cpp`
tesselle ce patch dans les mêmes tableaux de sommets et d'indices que les
maillages, et le rastraiseur ne change pas d'une ligne.

- **Normales analytiques** : `dP/du` et `dP/dv` viennent des dérivées de
  Bernstein, pas des facettes ; l'éclairage est lisse même à 4×4.
- **Tables sur la pile** : les quatre poids de Bernstein de chaque pas sont
  calculés une fois par patch, dans deux petits tableaux. La boucle interne ne
  fait plus que des multiplications-additions.
- **Cache et drapeau sale** : un patch n'est retessellé que si ses points, sa
  génération ou son niveau de détail changent. Une caméra qui bouge coûte zéro.
- **Topologie partagée** : les indices d'une résolution (u, v) sont générés une
  fois et réutilisés par tous les patchs de cette résolution, via le sommet de
  base du dessin.
- **LOD avec hystérésis** : 16×16 près de l'œil, puis 8×8, 4×4 et 2×2 au loin ;
  un changement de niveau demande deux mètres de marge, donc le cache survit aux
  tremblements de la caméra.
- **Culling** : la boîte des seize points passe le test des six plans du volume
  visible avant tout calcul.

`APEX_PROFILE=1` imprime la santé du cache : `patches 0 tesselles, 2 en cache`,
la preuve qu'une image immobile ne paie rien. Dans `Renderbud Drive`, les deux
collines de l'ovale sont deux patchs.

Une scène est une ligne par entité :

```text
<mesh> <x> <y> <z> <sizeX> <sizeY> <sizeZ> <texture> [r g b]
```

- `<mesh>` : `box`, `sphere`, `cylinder` ou `quad`.
- `<texture>` : `white`, `checker`, `brick`, `grass`, `asphalt`, `metal`,
  `target` ou `wood`.
- `[r g b]` : couleur de 0 à 1, facultative (blanc par défaut).
- `#` commence un commentaire.

```text
quad 0 0 0 300 1 300 grass
box 0 .5 0 9 1 9 brick .92 .58 .48
sphere 5.5 1.5 3 3 3 3 metal .85 .86 .95
```

L'éditeur lit chaque fichier dans un tampon fixe de 40 Kio, reconstruit le monde
avec `World::clear()` puis `World::spawn()`, et ne fait aucune allocation dans la
boucle. Le texte de l'interface est dessiné par la couche plateforme (GDI sur le
tampon de la fenêtre, donc sans copie) ; les jeux, eux, n'utilisent pas cette
couche.

### Une deuxième scène, sans taper une touche

L'analyseur est dans `src/editor/SceneParser.cpp`, partagé par l'éditeur et par
un vérificateur sans fenêtre. Une scène peut donc être ouverte au démarrage :

```sh
./build/RenderbudEditor.exe scenes/courtyard.apex
APEX_SCENE=scenes/courtyard.apex ./build/RenderbudEditor.exe
```

![Deuxième scène dans l'éditeur](docs/editor-courtyard.png)

La capture ci-dessus vient de `APEX_SCENE=scenes/courtyard.apex`, avec
`APEX_SHOT` : personne n'a tapé dans la fenêtre. Le même fichier se vérifie sans
éditeur du tout :

```sh
$ ./build/ApexSceneCheck.exe scenes/courtyard.apex
scenes/courtyard.apex: 20 entities, 33 lines, 0 malformed
   0  quad     asphalt  pos   0.00   0.00   0.00   size  44.00   1.00  44.00
   1  quad     checker  pos   0.00   0.02   2.00   size  10.00   1.00  30.00
   ...
```

`ApexSceneCheck` lit le fichier, lance le même analyseur et imprime chaque entité
(maillage, texture, position, taille). Il sort en erreur si une ligne est
incomplète ou si la scène est vide, donc il peut servir de test de non-régression
du langage de scène.

## Modèles 3D : Forgent3D

Un modèle est cuit dans le programme, pas chargé depuis un fichier : un objet
fait donc partie de l'exécutable et rien ne peut manquer au démarrage. Les objets
viennent de [Forgent3D](https://www.forgent3d.com/en/agents), l'outil de CAO qui
transforme une pièce décrite en géométrie réelle, en source paramétrique
modifiable et en fichier STEP.

```sh
./models/forgent3d_link.sh models/crate.scad   # ouvre la source dans Forgent3D
./packaging/models/bake_models.sh              # STL -> src/renderer/prop_mesh.h
```

La caisse est une source paramétrique (`models/crate.scad`), la même pièce en
STL, et un en-tête C++ écrit par le cuiseur. Le maillage cuit répond à
`Mesh::Prop` en C++ et au nom `crate` dans une scène ; `Renderbud Drive` en pose trois
à côté de la ligne de départ et `scenes/courtyard.apex` en place trois dans la
cour. Sans l'en-tête, le moteur compile quand même, et l'objet ne dessine tout
simplement rien. Détails : [models/README.md](models/README.md).

## Installateurs

Sous Windows, `packaging/installer/build_installer.sh` construit
`build/Renderbud-Setup.exe` (12 Mo, `apex` inclus). C'est un installateur écrit à la main, sans
Inno Setup ni NSIS :

- les programmes voyagent **dans l'exécutable**, compressés par un LZ77 maison
  (`packaging/installer/lz.h`) et emballés dans une ressource `RCDATA` ;
- la fenêtre est dessinée par GDI dans un bitmap mémoire : dégradé, trois vagues
  qui défilent, barres qui rebondissent, barre de progression avec un reflet qui
  la traverse, pourcentage ;
- l'extraction tourne sur un thread de travail : l'animation ne s'arrête jamais ;
- il écrit les fichiers dans `%LOCALAPPDATA%\Renderbud`, crée les raccourcis du
  menu Démarrer et du bureau (IShellLink) et la ligne « Applications » du
  registre (`HKCU\...\Uninstall\Renderbud`) ;
- il copie le même exécutable sous le nom de `Uninstall.exe` : `--uninstall`
  retire les raccourcis, la clé de registre et les fichiers, puis le dossier
  disparaît tout seul (cmd attend la fin du processus) ;
- `--silent` et `--dir=<chemin>` servent aux scripts et aux tests.

![Installateur](docs/setup.png)

macOS et Linux : `.github/workflows/installers.yml` construit et emballe sur les
runners GitHub — DEB et TGZ sur Ubuntu, ZIP et DMG sur macOS — et publie l'image
rendue par chaque système.

**Windows, Linux et macOS ouvrent chacun une fenêtre native.** Windows utilise
Win32 et GDI, Linux utilise X11, et macOS utilise Cocoa avec un `CAMetalLayer`.
Le backend GPU utilise Direct3D 11 (ou Vulkan avec `APEX_GPU_BACKEND=vulkan`)
sous Windows, Vulkan sous Linux et Metal sous macOS ; quand aucun device ou
affichage n'est disponible, ou avec `APEX_GPU=0` ou `APEX_RENDERER=cpu`, le
moteur revient au rastraiseur CPU. Avec `APEX_OFFSCREEN=1`, aucune fenêtre ne
s'ouvre et `APEX_SHOT` écrit quand même une image.

## Compiler et lancer

Prérequis : CMake ≥ 3.20 et un compilateur C++20. Rien d'autre : pas de paquet
graphique, pas de SDK.

Sous Windows avec MSYS2 UCRT64 (testé avec g++ 15.2 et CMake 4.2) :

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/Renderbud.exe        # demo
./build/RenderbudEditor.exe      # editor: code on the right, render on the left
./build/RenderbudEditor.exe scenes/courtyard.apex
./build/ApexSceneCheck.exe scenes/courtyard.apex   # parser, without a window
./build/ApexGameCheck.exe   # regles des jeux, entrees scriptees, sans fenetre
./build/RenderbudPlatformer.exe
./build/RenderbudAimTrainer.exe
./build/RenderbudDrive.exe
```

Les cinq exécutables se lancent aussi par double-clic. Ils sont compilés en
application fenêtre (`WIN32_EXECUTABLE`, sous-système GUI) : Windows n'ouvre
aucune console, ni avant ni après le jeu. Rien à garder ouvert, rien à fermer.
Lancé depuis un terminal, l'affichage de log reste visible dans ce terminal :
le sous-système ne coupe pas les sorties héritées.

Seuls `ApexSceneCheck` et `ApexGameCheck` restent des outils console : l'un
imprime les entités d'une scène, l'autre les règles des trois jeux.

Chaque programme porte l'icône `src/platform/apex.ico` (le grand R du logo sur
son fond sombre), compilée par `src/platform/apex_icon.rc`. Explorer, la barre
des tâches et les raccourcis de l'installateur montrent la même image. Le dessin
vient de `src/platform/apex.png`, un recadrage carré du logo autour du R. Le
`.ico` reprend cette image à sept tailles (16 à 256), en bitmap 32 bits pour que
`LoadIcon` la lise, et en PNG pour la grande taille.
`packaging/icon/make_icon.ps1` la reconstruit depuis le PNG, et `-Source
<fichier.png>` découpe un nouveau dessin.

Dans l'éditeur, **F5** lance la compilation par `CreateProcess` avec
`CREATE_NO_WINDOW` et la sortie redirigée vers `build.log` : la compilation ne
fait pas clignoter de console, ce qui compte maintenant que l'éditeur est un
programme fenêtre.

La fenêtre se ferme avec la croix, ou avec `Engine::quit()`. Le titre affiche
`Renderbud | FPS: XX | Frame: X.XX ms | RAM Arena: X.XX Mo | <état du jeu>`.

Pour une capture reproductible (documentation, test) :

```sh
APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/RenderbudDrive.exe
APEX_PROFILE=1 APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/RenderbudDrive.exe   # time per phase
APEX_THREADS=1 ./build/RenderbudDrive.exe                                            # one thread only
APEX_DEPTH16=1 ./build/RenderbudDrive.exe                                            # low-memory u16 depth
APEX_NOBIAS=1 ./build/RenderbudDrive.exe                                             # no polygon offset
APEX_AA=msaa4 ./build/RenderbudDrive.exe                                             # off | fxaa (default) | msaa2 | msaa4
```

Le moteur rend 60 frames, écrit `frame.bmp` (24 bits) et quitte : aucun clic ni
frappe n'est nécessaire.

## CLI, templates et packaging

`apex` est l'outil en ligne de commande du moteur (`./build/apex` sous Linux et
macOS, `build\apex.exe` sous Windows). Chaque commande accepte `--help` et
`--json`. Codes de sortie : `0` succès, `1` échec de la commande, `2` erreur
d'utilisation (commande ou option inconnue, argument manquant).

| Commande | Rôle |
| --- | --- |
| `apex new <nom> [--template 2d\|3d\|empty]` | crée un projet depuis un template (2d par défaut) |
| `apex build [projet] [--release\|--debug] [--clean]` | cuit les assets s'il y en a et compile le projet |
| `apex run [projet] -- [args]` | lance le jeu compilé |
| `apex cook [dir]` | cuisson incrémentale des assets (PNG/TGA/QOI, WAV, glTF) |
| `apex check [projet] [--scenes\|--assets\|--scripts]` | valide scènes, assets et scripts sans fenêtre |
| `apex bench [projet] [--frames N] [--baseline fichier]` | mesure le temps de frame hors écran et compare une baseline |
| `apex shot [projet] <sortie.bmp\|png>` | capture une image du jeu ou d'une scène |
| `apex package` | construit les paquets de distribution de l'OS courant |

Parcours complet, mesuré sur ce poste Linux/WSL : `new` puis `build` puis `run`
d'un template prend environ 2 minutes, dont l'essentiel en compilation du moteur
(la limite est de 5 minutes).

```sh
./build/apex new monjeu --template 2d
./build/apex build monjeu
./build/apex run monjeu
./build/apex check monjeu
./build/apex shot monjeu capture.png
./build/apex bench monjeu --frames 200
```

Les trois templates sont dans `templates/` et contiennent chacun `CMakeLists.txt`,
`main.cpp`, `scene.apex`, `apex.project` et `README.md` :

- **2d** : scène `.apex` v2, sprite joueur, caméra orthographique, contrôles
  A/D + Espace, pièce à collecter et HUD ;
- **3d** : scène `.apex` v2 avec lumière directionnelle, caméra perspective,
  joueur avec gravité/saut simple, pièce à collecter et HUD ;
- **empty** : la boucle, la fenêtre et un cube qui tourne.

`apex new --verify` compile le projet juste après la copie. Le template utilise
le moteur par `add_subdirectory` ; `apex build` transmet `-DAPEX_ROOT=<dépôt>`.
Pour un build manuel :

```sh
cmake -S monjeu -B monjeu/build -G Ninja -DAPEX_ROOT="$PWD" -DCMAKE_BUILD_TYPE=Release
cmake --build monjeu/build
```

`apex shot <scene.apex> <sortie.png>` rend une scène seule avec le lecteur de
scène intégré ; `apex shot [projet] <sortie.png>` capture le jeu du projet. Les
images `.png` sont écrites sans dépendance (flux zlib stocké) et les `.bmp`
directement par le moteur. `apex bench` lance le jeu hors écran avec
`APEX_BENCH`, lit la ligne `[bench]` et accepte un fichier baseline (nombre en
ms, ligne `[bench]` ou JSON `totalMs`) ; une régression au-delà de `--tolerance`
(20 % par défaut) sort en code 1. `apex build` cuit automatiquement le dossier
`assets/` du projet s'il existe.

`apex package` construit les paquets de l'hôte à partir du build CMake :

| OS | Paquets | Détail |
| --- | --- | --- |
| Windows | ZIP + `Renderbud-Setup.exe` | `cpack -G ZIP` puis `packaging/installer/build_installer.sh` (Git Bash/MSYS2 requis) |
| Linux | DEB + TGZ | `cpack -G DEB` et `cpack -G TGZ` |
| macOS | ZIP + DMG | `cpack -G ZIP`, `cmake --install` puis `hdiutil create` |

Options : `--build-dir`, `--out`, `--no-build`, `--zip`, `--installer`, `--deb`,
`--tgz`, `--dmg`. Sans option, tous les paquets de l'OS sont construits après
compilation. L'arbre installé contient `bin/apex` et
`share/Renderbud/templates` ; l'installateur Windows emballe aussi `apex.exe`.

Tests : `ApexToolsCheck` couvre l'analyseur d'arguments, l'aide, les codes de
sortie, `--json`, les templates et `apex new`/`apex check` (60 règles).
`packaging/test_cli.sh [chemin/apex] [templates...]` exécute le parcours
`new` → `build` → `run` hors écran → `check` sur le ou les templates demandés
et vérifie que chaque parcours reste sous 5 minutes ; il fonctionne sous Linux,
macOS et Windows (Git Bash/MSYS2).

## Le moteur de rendu maison

Le principe : un **front-end portable** qui ne connaît ni l'OS ni le GPU, et
deux façons de consommer ses commandes.

```text
game (public API)
   └─ apex::World (SoA)        positions, scales, rotations, colours
        └─ Renderer            culling + flat command buffer, 0 allocation
             ├─ backend_cpu    tiled software rasterizer (CPU fallback)
             └─ backend_gpu    native D3D11 / Vulkan / Metal backends
                  └─ platform  Win32 + GDI, X11, Cocoa + CAMetalLayer
```

### Le command buffer

Une frame = un tableau plat de commandes, de layout fixe :

| Commande | Contenu |
| --- | --- |
| `Clear` | couleur 0x00RRGGBB |
| `SetPipeline` | identifiant de pipeline (un seul : opaque, éclairé, texturé) |
| `DrawIndexed` | offsets de sommets/indices, nombre d'instances, texture, `uvScale`, matrices `mvp` et `model` |
| `Present` | fin de frame |

Le CPU et les backends GPU lisent **la même structure** : mêmes `Vertex`
(position, normale, uv, tangente et signe de bitangente = 48 octets), même
matrice colonne-major, mêmes commandes. Aucune traduction de données entre les
deux modes.

### Le rastraiseur CPU

- **Un thread par cœur.** L'écran est coupé en bandes horizontales, une par
  thread (main incluse, jusqu'à seize). Chaque bande possède ses lignes du
  tampon couleur et du Z-buffer : aucun verrou dans la boucle de pixels, et le
  rendu suit le nombre de cœurs. `APEX_THREADS=1` force le mode mono-thread
  pour comparer.
- **Scissor.** `Engine::setViewport()` limite le rendu 3D à un rectangle. Dans
  l'éditeur, les panneaux couvrent la moitié de l'écran : leurs pixels ne sont
  jamais ombrés, ce qui divise le coût du rendu par deux.
- **Depth buffer f32 linéaire** en mètres, alloué dans l'arène (3,5 Mio en
  1280×720) : aucune quantification avant le test de profondeur, même sur une
  scène de 1 km. `APEX_DEPTH16=1` garde le mode u16 linéaire basse mémoire
  (1,8 Mio en 1280×720). La plage near/far vient de la caméra
  (`Camera::nearPlane()` / `farPlane()`), sans distance fixe dans le backend.
- **Polygon offset par matériau** (facteur + unités) : l'asphalte et le blanc
  sont tirés vers l'œil (facteur −1, unité −1) pour poser la route sur l'herbe
  et les marquages sur les murs sans z-fighting. `APEX_NOBIAS=1` coupe l'offset
  pour comparer.
- **Anti-aliasing réglable** (`APEX_AA=off|fxaa|msaa2|msaa4`, **FXAA par défaut**) :
  FXAA en post-process sur la frame 8 bits, en place : luma des coins, détection
  d'arête, sortie rapide sur les blocs plats, puis mélange directionnel le long
  du bord (3 prises, 8 pixels à la fois en SSE2). Il tourne dans la même passe
  que le raster : chaque bande traite ses lignes avec un anneau de lignes
  originales, et le thread principal finit les lignes de frontière entre bandes.
  MSAA 2× (deux échantillons diagonaux) et MSAA 4× (grille tournée) stockent
  couleur et profondeur par échantillon, ombrent une fois par pixel et
  résolvent la moyenne des échantillons couverts. `off` désactive tout.
- **Coordonnées sous-pixel 28.4** : les arêtes sont évaluées en entiers
  (`edgeFunction`), d'où zéro fissure entre deux triangles voisins.
- **Interpolation par équations de plan.** Profondeur, 1/w, coordonnées de
  texture, normales et position monde sont des plans dans l'espace écran : la
  boucle de pixels ne fait qu'ajouter, elle ne reconstruit jamais une somme
  barycentrique.
- **Intervalles de ligne exacts.** Une ligne parcourt les pixels que le triangle
  couvre vraiment, pas sa boîte englobante : une sphère de 24×16 triangles
  ne balaie pas dix fois sa propre surface.
- **Éclairage PBR par pixel, sur toutes les faces.** Chaque pixel évalue le
  modèle Cook-Torrance GGX (D_GGX, G_Smith, F_Schlick) avec albédo, roughness,
  metallic et émissif par matériau, un buffer de lumières trié (directionnelle,
  ponctuelles, spots), l'ambiant ciel/sol et le normal mapping. Les faces
  plates comme les surfaces courbes passent par le même chemin, sans chemin
  Lambert/Phong séparé ; le détail du modèle est plus bas.
- **Normales géométriques pour le culling.** Le rejet des faces arrière des
  solides fermés teste la normale de la face (produit vectoriel des arêtes),
  pas la normale lissée d'un seul sommet : les triangles visibles du contour
  d'une sphère ne sont plus mangés.
- **Rejet des faces arrière des solides fermés** (boîte, sphère, cylindre,
  caisse cuite) : la moitié des triangles d'une sphère n'atteint jamais l'étape
  pixel. Les quads, les coques de voiture et les patchs de Bézier restent double
  face, parce que le joueur peut les regarder de derrière.
- **Clipping du volume de vue** en espace homogène (Sutherland-Hodgman contre
  le plan proche, le plan lointain et quatre plans latéraux, avec une bande de
  garde) : un sol de 400 m dont la caméra est à l'intérieur reste dessiné, et
  rien n'est rastérisé au-delà du plan lointain.
- **Brouillard par pixel**, calculé depuis la profondeur de vue du pixel : un
  sol de 400 m dont les coins sont derrière la caméra ne vire pas au bleu. Une
  face qui reste dans une même bande de brouillard ne paie rien.
- **Répétitions de texture à taille du monde**, pas en fraction de l'objet : une
  brique a la même taille sur une caisse de 1 m et sur un mur de 40 m. Une face
  plate tire ses UV de l'espace objet, donc la texture colle à l'objet et aucune
  face n'est étirée.
- **Mipmaps en lumière linéaire** par texture (7 niveaux, 64 à 1 texel), plus
  échantillonnage bilinéaire, trilinéaire et anisotrope 2× à 16× (`APEX_ANISO`,
  16 par défaut). Les dérivées d'UV par pixel choisissent le niveau et l'axe
  majeur ; le biais de mip est réglé par matériau (`materialMipBias`). Plus de
  fondu vers la couleur moyenne : un sol lointain garde son détail sans
  scintiller ni créer de moiré.
- **Sortie HDR linéaire, ACES et sRGB.** Le tampon f32 contient la lumière
  linéaire (valeurs >1 autorisées) ; la résolution applique l'exposition
  (`APEX_EXPOSURE`), la courbe filmique ACES de Narkowicz et la table sRGB exacte
  avec dither ordonné.

### Rendu PBR : GGX, lumières multiples et normal mapping

Le modèle est un Cook-Torrance métal/roughness, évalué par pixel dans
`src/backend_cpu/cpu_raster.cpp` (`shadePbr`).

**Matériau.** Un matériau = albédo (texture linéaire × teinte `setColor` /
`setAlbedo`), roughness, metallic et émissif HDR linéaire. Chaque texture a des
valeurs par défaut (`materialRoughness`, `materialMetallic`,
`materialEmissive`, `materialNormalStrength` dans `src/renderer/mesh.cpp`) ;
`World::setMaterial(i, roughness, metallic, emissive)`, `setRoughness`,
`setMetallic`, `setEmissive` surchargent par entité. `setTexture` remet les
défauts de la texture : appeler `setMaterial` après. Workflow :

- `alpha = roughness²` (roughness bornée à 0.045) ;
- `F0 = mix(0.04, albedo, metallic)` ;
- `diffuse = albedo × (1 − metallic)`.

**BRDF.** Pour chaque lumière `i` de direction `L` et de radiance `Li` :

- normale `N`, vue `V`, demi-vecteur `H = normalize(L + V)` ;
- `D_GGX(N,H) = alpha² / (π ((N·H)² (alpha² − 1) + 1)²)` ;
- `G_Smith = G1(N·V) G1(N·L)`, avec `G1(x) = 2x / (x + sqrt(alpha² + (1 − alpha²) x²))` ;
- `F_Schlick(V·H) = F0 + (1 − F0)(1 − V·H)^5` ;
- `Lo += (diffuse/π + F·D·G / (4 (N·V)(N·L))) Li (N·L)`.

**Lumières.** `World` garde jusqu'à 64 lumières (`clearLights`,
`addDirectionalLight(direction, couleur, intensité)`,
`addPointLight(position, couleur, intensité, portée)`,
`addSpotLight(position, direction, couleur, intensité, portée, angle intérieur,
angle extérieur)`). `direction` est le sens de propagation ; les angles spot sont
en radians. Point et spot : atténuation `(1 − (d/portée)^4)² / max(d², 0.01)` ;
cône spot par `smoothstep` entre `cos(angle extérieur)` et `cos(angle
intérieur)`. Chaque frame, `World::buildLightBuffer` estime l'influence de chaque
lumière pour la caméra (`intensité × luminance / (1 + (d/portée)²)`, pondérée
par le cône pour un spot), trie, garde les 16 meilleures (`kMaxLights`) et
transmet ce `LightBuffer` au rastraiseur. Une scène sans lumière reçoit une
lumière clé par défaut (direction normalisée (-0.40, -0.82, -0.41), blanc chaud,
intensité 2.2).

**Ambiant et occlusion.** Hémisphère ciel `(0.30, 0.33, 0.38)` / sol
`(0.09, 0.08, 0.07)` selon `up = clamp(0.5 + 0.5 N.y)`, occlusion simple
`ao = 0.55 + 0.45 up`. Ambiant diffus `diffuse × hemi × ao`, ambiant spéculaire
`F0 × hemi × (1 − 0.55 roughness) × ao` ; l'émissif s'ajoute en linéaire avant
ACES. Pas de réflexions ; les ombres portées sont décrites ci-dessous.

**Normal mapping.** `Vertex` porte une tangente et un signe de bitangente ;
`Builder::generateTangents` les calcule une fois au chargement à partir des
dérivées UV de chaque triangle (allocation dans l'arène). L'atlas normal
tangent-space est dérivé de la luminance de chaque tuile au chargement
(`buildLinearAtlas`), avec la même chaîne de mips que la couleur. Le shader
orthogonalise la base TBN, échantillonne la normale, applique
`materialNormalStrength` et renormalise. Forces : brique 1.10, bois 0.80,
asphalte 0.65, herbe 0.55, cible 0.35, métal 0.30, damier 0.18, blanc 0.
`APEX_NORMALMAP=0` désactive le normal mapping pour comparer.

**Sortie.** Le tampon f32 est linéaire (HDR) ; resolve applique l'exposition
(`APEX_EXPOSURE` ou `Engine::setExposure`), ACES filmique Narkowicz, sRGB exact
et dither ordonné. Le brouillard mélange après l'ombrage.

**Scène de référence.** `ApexPbr` (`src/pbr/PbrReference.cpp`) : deux rangées de
11 sphères, roughness 0.05, 0.10, 0.20 … 1.00 ; rangée du fond métallique
(metallic = 1) et rangée avant diélectrique (metallic = 0), sol asphalte avec
normal map, deux poteaux émissifs chaud et froid, trois lumières (directionnelle
clé, point chaude, spot froide). `APEX_OFFSCREEN=1 APEX_SHOT=out.bmp
./build/ApexPbr.exe` ; capture : `docs/pbr-reference.png`. Comparaison normal
mapping activé/désactivé : `docs/pbr-normalmap.png`.

**Validation.** Blender et Filament ne sont pas installés sur la machine de
test : la référence est `packaging/pbr_reference.py`, un ray tracer analytique
indépendant (sphères, numpy/Pillow) qui évalue les mêmes équations GGX, Smith,
Schlick, les trois lumières, l'ambiant et la même courbe ACES/sRGB. À 640×360
avec `APEX_AA=off`, sur 15 864 pixels intérieurs aux sphères (rayon projeté
< 80 % pour éviter le contour) : luminance linéaire moyenne 0.4677 (moteur)
contre 0.4685 (référence), soit **0,16 % d'écart global** ; erreur relative
moyenne par pixel 0,56 % (p95 1,64 %) ; pire sphère 0,33 % en moyenne
(métal roughness 0.05) et 0,19 % (diélectrique). Tous les écarts sont sous 5 %.
C'est une référence indépendante mais pas un moteur de production : Blender ou
Filament restent la comparaison de référence si l'un est disponible.

### Ombres portées : shadow maps cascadées et PCF

Le rastraiseur ajoute une passe **depth only** avant la passe principale, pour
la lumière directionnelle la plus forte du `LightBuffer` trié (première
directionnelle rencontrée). `CpuRaster::execute` construit 2 à 4 cascades autour
des tranches du frustum de la caméra, distribue le rendu des cascades entre les
threads, puis `shadowVisibility` choisit la cascade de chaque pixel d'après sa
profondeur de vue.

- **Cascades** : séparation hybride logarithmique/linéaire (`lambda = 0.80`),
  portée limitée à 160 m ; les huit coins de chaque tranche donnent une sphère
  englobante, puis une boîte orthographique carrée
  (`halfExtent = rayon × 1.2 + 0.5`) centrée et alignée sur la grille de texels
  de la cascade. La plage de profondeur est élargie vers la lumière pour garder
  les objets hauts ou hors tranche. Les matrices sont construites dans
  `ViewInfo` (`Camera::viewInfo()`).
- **Passe de profondeur** : 4 plans f32 préalloués dans l'arène (16 Mio en 1024,
  aucun en `Off`) ; un plan par cascade, effacé à 1.0 puis rastérisé avec le
  même clipping et la même règle de remplissage que la passe couleur, sans
  texture ni calcul PBR.
- **PCF et biais** : noyau 3×3 (Low/Medium) ou 5×5 (High) de comparaisons
  nearest ; décalage normal le long de la normale **géométrique** (avant normal
  map), biais de profondeur proportionnel à `tan(theta)` pour les surfaces
  rasantes. Hors carte ou hors cascade, la visibilité vaut 1 (lumière non
  ombrée).
- **Bake statique** : `shadowStaticBake` hache les réglages, les matrices des
  cascades et le contenu des commandes (type, maillage, plage d'index, matrices
  modèle) ; tant que le hash ne change pas, la passe est sautée. Un mouvement de
  caméra, de lumière ou d'objet change le hash et relance la passe.

| Qualité | Cascades | PCF | Usage |
| --- | --- | --- | --- |
| `Off` (0) | 0 | — | aucune allocation ni passe |
| `Low` (1) | 2 | 3×3 | petites scènes, budget serré |
| `Medium` (2, défaut) | 3 | 3×3 | réglage par défaut |
| `High` (3) | 4 | 5×5 | ombres plus fines et plus douces |

Exposition :

- `Config::shadowResolution` (1024 par défaut, borné 256..2048), `shadowQuality`
  (0..3), `shadowStaticBake` ;
- variables d'environnement `APEX_SHADOW_QUALITY=off|low|medium|high`,
  `APEX_SHADOW_RES=256..2048`, `APEX_SHADOW_BAKE=0|1`, `APEX_SHADOWS=0` ;
- API `CpuRaster::setShadowResolution` (baisse seulement ≤ capacité allouée),
  `setShadowQuality`, `setShadowStaticBake`, `shadowConfig`.
- L'arène est agrandie automatiquement si besoin (`shadowBytes` ajouté à
  `neededArena` dans `engine.cpp`) : 4 plans f32, soit 16 Mio en 1024, 64 Mio en
  2048.

**Scène de référence et validation.** `ApexShadow` (`src/shadow/ShadowScene.cpp`) :
une voiture rouge sur l'asphalte au départ de la piste ovale, une colline d'herbe
(Bézier 6×5 m, hauteur 10) dans l'ovale, lumière directionnelle rasante
`(0.50, −0.24, −0.32)`, caméra fixe en 1280×720. Captures : `docs/shadows.png`
(plein cadre) et `docs/shadow-compare.png` (voiture et colline, sans / avec
ombres). Différence sans / avec : ≈30 100 pixels changés sur la piste sous la
voiture et ≈8 000 pixels sur l'herbe à côté de la colline ; les ombres touchent
les pneus et la base de la colline (pas de peter-panning) et aucun pixel de sol
ou de carrosserie éclairé ne montre d'acné. `Low`, `Medium` et `High` diffèrent
seulement par la netteté/le bruit de bord (PCF 3×3 vs 5×5, 2 à 4 cascades) ;
`APEX_SHADOW_BAKE=1` produit une image identique au bit près au `Medium`
dynamique sur cette scène immobile. `Renderbud Drive` affiche aussi les ombres de la
voiture et des caisses.

Coût mesuré sur `ApexShadow` en 1280×720, FXAA par défaut, 200 trames, médiane de
trois passages : **121,86 ms** avec `APEX_SHADOW_QUALITY=off`, **150,73 ms** en
`Medium` dynamique (**+23,7 %**), **143,54 ms** avec `APEX_SHADOW_BAKE=1`
(**+17,8 %**) — sous le budget de +30 %.

Limites : seule la première lumière directionnelle projette une ombre ; les
lumières ponctuelles et spots n'ont pas d'ombre ; au-delà de 160 m la lumière
directionnelle n'est plus ombrée ; la boîte de chaque cascade est fixée sur la
tranche du frustum et les objets très éloignés ou hors de cette boîte ne
projettent pas. Le bake statique réinvalide la carte dès que caméra, lumière ou
objets soumis changent : il ne réduit le coût que si la scène reste immobile.

### Budget d'une frame

`APEX_BENCH` rend un nombre fixe de frames **sans le blit de fenêtre** et imprime
le temps. Windows présente une fenêtre au rythme de l'écran : un moteur rapide
continue donc d'afficher 60 fps. Le bench est le chiffre à comparer avec un
budget de 16,6 ms par frame.

```text
APEX_BENCH=100 ./build/ApexPbr.exe
[bench] 100 frames | build 0.01 ms | raster 98.72 ms | total 98.73 ms |
        10 fps render | 7801 triangles, 778065 pixels |
        render 1280x720, 4 threads
```

Machine de test (quatre threads, Release, `APEX_BENCH=200`, PBR et FXAA par
defaut, un seul programme lance a la fois), campagne du 17 decembre 2026 :

| Scene | Resolution | Triangles | Pixels | Raster | i/s |
| --- | --- | --- | --- | --- | --- |
| `Renderbud Drive` | 640×360 | 2 946 | 230 400 | 4,70 / 4,71 / 4,80 ms | 213 / 212 / 208 |
| `Renderbud Aim Trainer` | 640×360 | 9 361 | 230 400 | 5,59–5,60 ms | 178–179 |
| `Renderbud Platformer` | 640×360 | 252 | 230 400 | 2,15–2,21 ms | 452–465 |
| demo `Renderbud` | 640×360 | 27 257 | 230 400 | 8,55 ms | 117 |
| `ApexPbr` (reference) | 1280×720 | 7 801 | 778 065 | 100,29 ms | 10 |

`ApexPbr` est repris de la campagne precedente (non remesure). La cible de
conduite, **≥140 i/s à 640×360 sur 4 threads CPU**, est tenue : `Renderbud Drive`
tourne à 208–213 i/s (mediane 4,71 ms / 212 i/s). Matrice ombres/AA sur
`Renderbud Drive` (meme protocole) : `APEX_SHADOWS=0` 3,18 ms / 314 i/s ;
`APEX_SHADOW_QUALITY=low APEX_SHADOW_RES=512` 4,23 ms / 236 i/s ;
`APEX_AA=msaa4` 6,15 ms / 163 i/s ; `APEX_SHADOW_BAKE=1` 7,28 ms / 137 i/s
(camera mobile : le bake est reinvalide chaque frame) ; `APEX_AA=off`
5,52 ms / 181 i/s (passage unique, bruit machine). Les jeux tiennent tous le
budget de 16,6 ms a 60 fps en 640×360.

`ApexPbr`, meme machine, `APEX_AA=off` : **98,72 ms** avec normal map,
**83,35 ms** avec `APEX_NORMALMAP=0` ; le normal map coute ≈15,4 ms (≈15,6 %)
et FXAA ≈1,6 ms (≈1,6 %). En 1280×720, `ApexPbr` tourne a ~10 i/s :
c'est une scene de reference lourde, pas une scene de jeu.

Même bench pour la profondeur, sur `Renderbud Drive` lors de la campagne profondeur
(machine plus chargée) : **f32 17,16 ms / 58 i/s**, **u16 (`APEX_DEPTH16=1`)
16,80 ms / 59 i/s**. L'écart est dans le bruit de la machine (passages jusqu'à
31 ms pendant la campagne) ; le gain du mode u16 est surtout la mémoire :
0,44 Mio au lieu de 0,88 en 640×360, 1,8 au lieu de 3,5 en 1280×720. Images de
contrôle dans `docs/depth-compare.png` (route/herbe, murs coplanaires avec et
sans offset, scène de 1 km en f32 et u16).

Images AA : `docs/aa-drive.png` (les quatre modes sur Renderbud Drive), `docs/aa-roof.png`
(toit de voiture vu de près en 1280×720, zoom ×2 : l'escalier disparaît en MSAA
4×, FXAA lisse les mêmes arêtes pour ~3,6 % de coût) et `docs/aa-slow.png`
(caméra en orbite lente, FXAA et MSAA 4× à deux images rapprochées : aucun
autre artefact, pas de scintillement avec le mouvement lent).

Une frame à 60 fps dispose de 16,6 ms. Avec le PBR complet, les trois jeux et
la démo tiennent ce budget en 640×360 sur ce CPU (2,2 à 8,6 ms mesurés), et la
cible de 140–160 i/s est tenue pour `Renderbud Drive` ; `ApexPbr` 720p reste une
scène de référence lourde (~10 i/s). `APEX_PROFILE=1` imprime les mêmes
compteurs, avec le temps de chaque phase (les pixels comptés dépassent un peu
l'écran, parce que l'herbe sous la route est encore dessinée).

**Scène de stress (17 décembre 2026).** `ApexStress` (`src/tools/StressScene.cpp`)
cuit trois modèles procéduraux avec des LOD v4 par clustering de sommets
(1 472/868/252, 1 280/616/136 et 2 480/912/252 triangles), dessine 31 instances
(50 384 triangles de base) avec 32 lumières (16 évaluées par pixel) et une caméra
en orbite. Le renderer choisit le LOD par taille projetée, élague par boîte
englobante à 8 coins et fusionne les dessins opaques identiques en commandes
instanciées ; le bench imprime la ligne `[bench]` et une ligne de compteurs
`[render]`. Mesuré avec `APEX_OFFSCREEN=1 APEX_BENCH=200` : CPU 640×360, ombres
off, AA off, médiane de 3 passages **25,31 ms / 40 i/s** (cible ≥60 i/s manquée ;
50 384 triangles de base → 8 035 dessinés, LOD 2/16/5/0, 8 boîtes éliminées,
24 dessins → 9 commandes). GPU D3D11 (Intel HD Graphics 5500, intégré) 1080p,
250 000 triangles de base (`APEX_STRESS_MULT=5`) : médiane **100,08 ms / 10 i/s**
(cible 60 i/s manquée) ; la scène 50k tourne à 69,48 ms / 14 i/s. Protocole
complet, compteurs et limites : `docs/stress.md` ; captures : `docs/stress.png`
et `docs/stress_gpu.png`. Capture : `APEX_OFFSCREEN=1 APEX_SHOT=bmp
./build/ApexStress.exe`.

**Ce que le moteur ne fait pas.** Une frame de jeu triple A, c'est des millions de
triangles, plusieurs gigaoctets de textures et des milliers de shaders : il faut un
GPU et sa mémoire. Un rastraiseur CPU avec 12 à 48 Mio d'arène, un petit buffer
de lumières et aucun shader compilé ne peut pas rendre cela à 60 fps, quelle que
soit la résolution. Renderbud vise les scènes petites et stylisées : quelques
milliers de triangles, huit textures procédurales de 64 pixels avec leurs normal
maps, jusqu'à 16 lumières évaluées par pixel. Dans ce budget il est petit
(arène de 12 à 48 Mio, zéro allocation par frame), déterministe et démarre en
quelques millisecondes. Il tient 452–465 i/s sur la scène plateforme, 117 à
213 i/s sur l'aim trainer, la conduite et la démo avec FXAA par défaut, et
~10 i/s sur la scène de référence `ApexPbr` en 1280×720.

### Textures et maillages

Tout est généré au démarrage, pas de fichier, pas de décodeur d'image :
un atlas 256×256 de 4×4 tuiles de 64 pixels (blanc, damier, brique, herbe,
asphalte, métal, cible, bois), son atlas normal tangent-space et leurs chaînes
de mips, puis les maillages bakés (boîte, sphère 24×16, cylindre, quad, coque et
verrière de voiture, piste) plus la caisse cuite optionnelle et les patchs de
Bézier tessellés. Le nombre de répétitions d'une texture est envoyé par draw
(`uvScale` = taille / textureMeters), donc une route de 60 m affiche des texels
carrés au lieu d'étirer une seule image.

### RenderbudShow : tranche verticale jouable

`RenderbudShow` assemble les briques runtime des prompts 31–44 dans un petit
monde jouable : 9 cellules streamées (24 m chacune, 3 props par cellule, rayon
16 m en chargement / 28 m en déchargement) recopiées dans le monde du moteur ; le
héros glTF cuit `assets/runtime_character.apxb` avec squelette, clips
`Idle`/`Walk` et machine à états ; 6 caisses dynamiques à collider boîte sur un
terrain heightfield de 72 m, plus 7 marqueurs de ragdoll squelettique (impulsion
au 8e pas fixe) ; musique procédurale en boucle et pas/balises 3D ; 4 agents de
navigation sur une grille 80×80 ; et une démo réseau UDP loopback
(`APEX_SHOWCASE_NET=0` la désactive). Commandes : `WASD` déplacer, `Shift`
courir, `Ctrl+Maj+Espace` impulsion ragdoll, `Ctrl+Maj+R` réinitialiser les caisses ;
le HUD disparaît après 5 secondes ; sans entrée le héros suit une patrouille
circulaire déterministe. La scène éditable
`scenes/showcase.apex` est livrée avec son sidecar `.rig` et 9 fichiers
`.apexcell` ; `APEX_SHOWCASE_REGEN=1` les régénère, sinon les fichiers existants
sont conservés.

Vérifications sans fenêtre et captures : `APEX_SHOWCASE_SMOKE=1` contrôle
terrain, animation du héros, physique, streaming, navigation, ragdoll, audio et
réseau avant de sortir ; les captures sont `docs/showcase.png` et
`docs/editor_showcase.png`. Sur le portable de test en CPU 640×360 (FXAA,
ombres low 512, `APEX_BENCH=200`, audio nul, hors écran), trois passages donnent
17,07 / 17,08 / 17,81 ms, médiane **17,08 ms / 59 fps** avec environ 2 100
triangles, dessins 29→22, 29 instances, 2 lots et 3–4 cellules chargées. Détail
et limites dans `docs/showcase.md`.

### La couche fenêtre

Trois fichiers plateforme implémentent la même interface `platform::Window` :
`window_win32.cpp` (fenêtre Win32, section DIB 32 bits top-down, blit
`StretchDIBits`, zéro copie pour le mode CPU), `window_x11.cpp` (fenêtre et
entrées X11 pour Linux et la surface Vulkan) et `window_cocoa.mm` (NSWindow,
NSView avec `CAMetalLayer`, clavier, souris, resize et échelle Retina).
`window_offscreen.cpp` garde le tampon hors écran utilisé avec
`APEX_OFFSCREEN=1` et sur les autres systèmes.

### Le mode GPU

`backend_gpu/gpu_backend.cpp` contient trois backends natifs derrière la même
interface `create` / `execute` / `present` / `resize` / `destroy`, alimentée par
le même command buffer que le rastraiseur CPU :

- Direct3D 11 sous Windows (`d3d11.dll` et `d3dcompiler_47.dll` chargés à
  l'exécution) ;
- Vulkan sous Windows et Linux (`vulkan-1.dll` / `libvulkan.so.1` chargés à
  l'exécution) ;
- Metal sous macOS (frameworks Metal, QuartzCore et Cocoa, fichier
  Objective-C++).

Le backend rend les shadow maps en cascades, la passe PBR principale, puis relit
l'image dans le DIB du moteur (0x00RRGGBB, top-down). `present` envoie le DIB à
la swap chain ou au drawable. Le jeu et le moteur ne changent pas. Si aucun
device n'est disponible, ou avec `APEX_GPU=0` ou `APEX_RENDERER=cpu`, si la
création échoue ou si le device est perdu, le moteur revient au rastraiseur CPU.
Autres hooks de test : `APEX_GPU_FAIL=1`, `APEX_GPU_LOST=<frame>`,
`APEX_GPU_LOST_FAIL=1`, `APEX_GPU_RESIZE_AT=<frame>`, et sous Windows
`APEX_GPU_BACKEND=vulkan`.

## Utiliser le moteur

L'API publique tient dans `include/apex/Renderbud.h`. Copie
`src/demo/DemoGame.cpp` pour commencer.

```cpp
#include "apex/Renderbud.h"

class MyScene final : public apex::Game {
public:
    void onStart(apex::Engine &engine) noexcept override {
        engine.camera().lookFrom(apex::Vec3(0.0f, 12.0f, 22.0f),
                                 apex::Vec3(0.0f, 1.0f, 0.0f));
        for (apex::u32 i = 0; i < 64; ++i) {
            const apex::u32 cube = engine.world().spawn(
                apex::Mesh::Box,
                apex::Vec3(static_cast<apex::f32>(i) * 2.0f - 64.0f, 0.5f, 0.0f),
                apex::Vec3(1.0f));
            engine.world().setTexture(cube, apex::Texture::Brick);
            engine.world().setColor(cube, apex::Vec3(0.9f, 0.7f, 0.6f));
        }
    }

    void onFixedUpdate(apex::Engine &engine, apex::f32 dt) noexcept override {
        time_ += dt;
        apex::World &world = engine.world();
        for (apex::u32 i = 1; i < world.count(); ++i) {
            world.setRotationY(i, time_);
        }
    }

private:
    apex::f32 time_ = 0.0f;
};

int main() {
    apex::Config config;
    config.title = "My scene";
    config.renderWidth = 640;   // internal resolution of the rasterizer
    config.renderHeight = 360;
    apex::Engine engine;
    if (!engine.init(config)) return 1;
    MyScene scene;
    const bool ran = engine.run(scene);
    engine.shutdown();
    return ran ? 0 : 1;
}
```

| Élément | Rôle |
| --- | --- |
| `apex::Config` | titre, taille de fenêtre, résolution interne, capacité, taille de l'arène |
| `apex::Game` | `onStart`, `onFixedUpdate`, `onFrame` (interpolation au rythme du rendu), `onOverlay` (HUD), `onShutdown` |
| `apex::Engine` | `init`, `run`, `shutdown`, `quit`, `isKeyDown`, `nextChar`, `setMouseCaptured`, `mouseDelta`, `mousePosition`, `mouseClickPosition`, `isMouseDown`, `mouseClicked`, `world`, `camera`, `setClearColor`, `setStatus`, `setViewport`, `fillRect`, `drawText`, `textWidth`, `fps`, `frameMs`, `arenaUsedBytes` |
| `apex::World` | `spawn(mesh, position, size)`, `setPosition`, `setScale`, `setRotationX/Y/Z`, `setColor`, `setAlbedo`, `setTexture`, `setMaterial`, `setRoughness`, `setMetallic`, `setEmissive`, `clearLights`, `addDirectionalLight`, `addPointLight`, `addSpotLight`, `count` |
| `apex::Camera` | `lookFrom(position, target)`, `setPerspective(fov)`, `setOrthographic(halfHeight)` |
| `apex::Mesh` | `Box`, `Sphere`, `Cylinder`, `Quad`, `CarBody`, `CarCanopy`, `Track`, `Prop` |
| `apex::Texture` | `White`, `Checker`, `Brick`, `Grass`, `Asphalt`, `Metal`, `Target`, `Wood` |
| `apex::Vec2` / `Vec3` / `Mat4` | maths maison : produits, normalisation, `perspective`, `orthographic`, `lookAt` |

Règles dans les rappels :

- `onFixedUpdate` reçoit toujours `1/60` s. Ne lis pas l'horloge : le moteur
  fournit le temps, la simulation reste reproductible.
- `onFrame(engine, frameSeconds, alpha)` est appelé une fois par frame rendue,
  après les pas fixes, avec `alpha` entre l'état précédent et l'état courant :
  c'est là qu'on interpole ou lisse caméra, visée et arme.
- Aucune allocation : pas de `new`, `malloc`, `std::vector` ni `std::string`.
  La capacité est fixée dans `Config`, `spawn()` refuse au-delà.
- Une entité = un maillage, une échelle (1 = une unité), une couleur et une
  texture. On construit un objet complexe en assemblant plusieurs entités.

Pour lier le moteur à un autre projet :

```cmake
add_subdirectory(path/to/Renderbud)
target_link_libraries(MyGame PRIVATE renderbud)
```

## Mémoire et déterminisme

- **Une allocation système au démarrage** : l'arène réserve `Config::arenaBytes`
  (12 Mio par défaut, 48 Mio pour l'éditeur). Le moteur l'élève automatiquement
  si la résolution, le mode AA ou les shadow maps demandent davantage : environ
  22 Mio en 1280×720 avec FXAA et 36 Mio en MSAA 4× (dont ≈8 Mio de données fixes :
  géométrie, atlas couleur et normale avec mips, command buffer, monde), plus les
  plans d'ombre (4 plans f32 = 16 Mio en 1024, rien en `Off`), soit ≈28 Mio à
  640×360 et ≈38 Mio à 1280×720 avec FXAA par défaut. Couleur, profondeur,
  échantillons AA et plans d'ombre sont découpés dans la même arène.
- **Zéro allocation par frame** : la boucle ne fait que des écritures dans des
  tableaux pré-alloués. Le titre est formaté dans un tampon de pile.
- **Structure of Arrays** : une entité = 23 mots de 4 octets (92 octets) répartis
  en tableaux contigus (maillage, texture, couleur, roughness, metallic, émissif,
  positions, échelles, rotations, état précédent). 1024 entités = 92 Kio,
  parcourus en ligne droite.
- **Pas fixe 60 Hz** (`kFixedTimestep = 1/60`), rendu non borné. Le temps mural
  est accumulé puis consommé par tranches exactes, `alpha` interpole l'état
  visuel entre deux pas, et le delta est plafonné à 250 ms.
- **Aucun shader compilé à l'exécution** : il n'y a pas de shader du tout.

## État des vérifications

- Compilation Windows complète (MSYS2 UCRT64, g++ 15.2, CMake 4.2, Ninja) en
  `-O3 -fno-exceptions -fno-rtti -Wall -Wextra -Werror` : zéro erreur, zéro
  avertissement.
- Les exécutables tournent en mode CPU sur la machine de test : en 640×360
  (FXAA par défaut), **30 fps de rendu pour la conduite**, 38 pour l'aim trainer,
  284 pour la plateforme (116 triangles, caméra orthographique) et 29 pour la
  démo ; `ApexPbr` en 1280×720 tourne à ~10 fps. Mesuré par `APEX_BENCH=100`
  (médiane de trois passages), qui saute le blit de fenêtre. Le rastraiseur
  prend 33,3 ms par frame dans la conduite, la construction des commandes
  0,02 ms. Les scènes se capturent sans fenêtre avec
  `APEX_OFFSCREEN=1 APEX_SHOT=out.bmp`.
- Anti-aliasing et profondeur vérifiés : `APEX_AA=off|fxaa|msaa2|msaa4`,
  `APEX_AA=msaa4` avec `APEX_DEPTH16=1`, `APEX_AA=fxaa` avec `APEX_NOBIAS=1` ;
  `ApexGameCheck` (21 règles ok) et `ApexSceneCheck` (`courtyard.apex` ok)
  sortent en 0. Les captures historiques `docs/aa-drive.png`, `aa-roof.png`,
  `aa-slow.png`, `depth-compare.png` datent des campagnes AA/profondeur
  précédentes (avant PBR).
- PBR vérifié : `ApexPbr` en 1280×720 (`docs/pbr-reference.png`) et
  `docs/pbr-normalmap.png` (normal mapping activé à gauche, désactivé à droite
  dans l'éditeur). Comparaison indépendante `packaging/pbr_reference.py` :
  écart global 0,16 % lors de la validation PBR initiale, 0,35 % mesuré à nouveau
  avec `APEX_SHADOW_QUALITY=off` après l'ajout des ombres (même ordre, tous < 5 %).
  Le culling des solides fermés utilise la normale géométrique de face, et le
  filtrage anisotrope normalise par le nombre réel de taps (l'ancien
  `kInvTaps[shift-1]` doublait la texture sur ces pixels).
- Ombres vérifiées : `ApexShadow` en 1280×720 avec voiture sur la piste et
  colline sur l'herbe (`docs/shadows.png`, `docs/shadow-compare.png`), sans acné
  ni peter-panning ; `Low`/`Medium`/`High` et `APEX_SHADOW_BAKE=1` (image identique
  au bit près) contrôlés ; coût 1280×720 mesuré à +23,7 % en `Medium` dynamique
  et +17,8 % en bake (médiane de trois passages, budget +30 % respecté) ;
  `Renderbud Drive` avec ombres et `APEX_DEPTH16=1 APEX_AA=msaa4` contrôlés.
- L'éditeur rend en 1280×720 sans mise à l'échelle (le texte reste net),
  avec FXAA par défaut et le scissor qui ne dessine que le viewport : capture
  `docs/editor.png`, panneaux et barre de titre intacts.
- Mémoire du processus : l'arène réserve 12 Mio pour la conduite et 48 Mio pour
  l'éditeur, une seule allocation découpée au démarrage ; le moteur l'élève
  automatiquement pour 1280×720 (≈22 Mio avec FXAA, ≈36 Mio en MSAA 4×, plus
  16 Mio de plans d'ombre en 1024). Il n'y a aucun `malloc` dans la boucle.
- Éditeur vérifié par envoi de messages, sans toucher au pointeur : un clic à la
  ligne 6 colonne 8 dans le panneau de code, puis `flèche bas`, donnent bien
  `Ligne 7, Col 8` dans la barre d'état (capture d'écran de la fenêtre).
- Éditeur de code vérifié par envoi de messages :
  `RenderbudEditor.exe src/games/Drive.cpp` ouvre `Drive.cpp` dans son onglet, garde la
  scène par défaut dans le viewport (7 entités), `Ctrl+S` réécrit le fichier et
  `F5` lance la compilation (`build ok` dans la barre d'état, `build.log` =
  `ninja: no work to do`).
- Annulation vérifiée par envoi de messages, jamais à la souris : trois lettres
  tapées puis `Ctrl+Z` ramènent `Drive.cpp` à son empreinte SHA-256 d'origine,
  `Ctrl+Y` les remet, et l'historique reste propre à chaque onglet.
- Paires vérifiées : `(` donne `()`, `{` puis `Entrée` puis `x` donnent
  `{\n  x`, `Ctrl+Début` place le curseur en tête du fichier.
- Patchs vérifiés : `APEX_PROFILE=1` imprime `0 tesselles, 2 en cache` sur une
  image immobile, et la capture de la conduite montre les deux collines lisses.
- Icône vérifiée : `ExtractAssociatedIcon` sur `RenderbudDrive.exe` rend bien le
  triangle cyan, les coins de chaque taille sont transparents, et les six
  exécutables sont en sous-système GUI sauf `ApexSceneCheck` (outil console).
- Compilation silencieuse vérifiée : F5 dans l'éditeur écrit
  `ninja: no work to do.` dans `build.log` sans ouvrir de console.
- Installateur vérifié de bout en bout : `--silent --dir=...` pose huit fichiers,
  la clé de registre et trois raccourcis ; l'éditeur installé capture une image ;
  `Uninstall.exe --uninstall --silent` retire le dossier, la clé et les
  raccourcis. La fenêtre animée a été capturée en cours d'installation.
- Règles des jeux vérifiées sans fenêtre : `ApexGameCheck` imprime `ok` sur 21
  règles (buffer de saut, temps de grâce, touche maintenue, série et réaction du
  tir, comptage des tours) et sort en 0. Vider le buffer de saut fait échouer
  trois règles avec le code 1, donc une règle cassée ne passe pas inaperçue.
- Analyseur de scène vérifié sur `scenes/courtyard.apex` : 20 entités, 33
  lignes, 0 ligne invalide, affichées par `ApexSceneCheck` sans fenêtre et
  ouvertes dans l'éditeur par `APEX_SCENE`, sans une seule frappe.
- Double-clic vérifié depuis l'Explorateur : les cinq exécutables restent
  ouverts (aucune DLL manquante, `objdump` ne montre que les DLL système).
- Images vérifiées : `docs/*.png` sortent du tampon du moteur (`APEX_SHOT`) et
  montrent l'herbe, l'asphalte, les briques, les roues, les cibles, les reflets
  du métal, la barre de titre de l'éditeur et le texte coloré du panneau de
  code.
- RenderbudShow vérifié sans fenêtre : le smoke CTest (180 trames, hors écran)
  affiche `ok: cells=4 props=12 hero=animating bodies=26 ragdoll=7 nav=4/4
  audio=null net=connected/2 snapshots steps=106` ; avec `APEX_SHOWCASE_NET=0`
  il affiche `net=off/0`. Bench CPU médian 17,08 ms / 59 fps en 640×360 ; limites
  dans `docs/showcase.md`.
- CTest : `enable_testing()` et 20 tests (19 checkers plus `RenderbudShowSmoke`),
  tous verts localement sous Windows depuis la racine (`ctest --test-dir build
  --output-on-failure`, environ 44 s). `.github/workflows/ci.yml` lance le build
  Release et CTest sous Windows (MSYS2 UCRT64), Linux et macOS ; les jobs Linux
  et macOS n'ont pas été exécutés sur cette machine.
- Showcase dans l'éditeur vérifié sans fenêtre : `ApexEditorCheck` ouvre
  `scenes/showcase.apex`, trouve le terrain et le rig sidecar, modifie la
transform et le nom du héros, sculpte le terrain, sauvegarde et recharge ; la
capture hors écran `docs/editor_showcase.png` montre la scène, la hiérarchie et
la console. L'édition interactive à la souris dans la fenêtre n'a pas été
rejouée.
- Les backends GPU rendent les mêmes scènes et partagent le repli CPU ; le
  rastraiseur CPU reste le chemin de référence quand aucun device natif n'est
  disponible.

## Étape suivante

Prochaines priorités après le prompt 44 (voir `docs/showcase.md`) : brancher le
monde streamé directement sur le rendu et la physique, appliquer le ragdoll au
maillage skiné, lire de vrais sons sur un périphérique audio réel, vérifier la CI
Linux/macOS, et passer RenderbudShow sous 16,6 ms en 640×360.

Étape précédente : valider le chemin Metal sur une machine macOS (trois jeux, parité visuelle avec
la référence CPU, repli), puis : un pool de threads sur les tuiles (les tuiles
sont déjà indépendantes), et un chemin SIMD dédié à l'instanciation côté CPU
(LOD, culling par boîte et batching de commandes sont déjà en place).
