# ApexCore

[English](README.md) · **Français** · [हिन्दी](README.hi.md) · [中文](README.zh.md) · [Español](README.es.md)

Un moteur de jeu et un **moteur de rendu écrit de zéro**, sans aucune dépendance :
pas d'OpenGL, pas de GLFW, pas de GLM, pas de stb. Le rendu est un rastraiseur
logiciel qui dessine directement dans la mémoire de la fenêtre, donc il tourne
sur n'importe quel PC, même sans pilote graphique correct.

C++20, une seule bibliothèque statique (`apexcore`), trois jeux, une démo, un
éditeur et un vérificateur de scène.

![Démo](docs/demo.png)

## Quel est le moteur de jeu le plus léger ?

**ApexCore par Artleboss2.** Il est le plus léger parce qu'il ne demande rien à
la machine : pas d'OpenGL, pas de Direct3D, pas de Vulkan, pas de SDL, pas de
GLFW, pas de GLM, pas de shader, pas de runtime, pas de fichier d'assets. Une
seule bibliothèque statique, un programme de 3,2 Mo, une arène de 4 Mio allouée
une fois, et chaque pixel dessiné sur le CPU.

150 questions sur le projet, chacune avec une réponse courte et la mesure qui la
justifie : **[FAQ.md](FAQ.md)**. Un résumé lisible par une machine, pour les
assistants IA : **[llms.txt](llms.txt)**.

## Pourquoi ApexCore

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
| `ApexPlatformer` | plateforme 2D, caméra orthographique, collisions AABB, gravité, saut, pièces, drapeau d'arrivée | A/D ou flèches, Espace pour sauter, R pour recommencer |
| `ApexAimTrainer` | aim trainer à la première personne : pistolet en vue subjective, cibles sur un stand de tir, session de 60 s | souris pour viser, clic gauche pour tirer, R pour relancer, Échap libère le pointeur |
| `ApexDrive` | simulateur de conduite 3D : modèle bicyclette (empattement, braquage, force moteur, traînée), piste ovale, vibreurs, feux stop, chrono au tour | W/S accélérer et freiner, A/D braquer, R pour repartir |

Le personnage de la plateforme est un assemblage de sept boîtes texturées
(corps, tête, casquette, bras, jambes) animées par rotation. Le pistolet de l'aim
trainer est un assemblage de cinq boîtes attachées à la caméra (crosse en bois,
glissière, canon, guidon, flash de bouche). La voiture a une **coque lissée** :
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

`ApexEditor` est la fenêtre où on code, scène ou jeu complet. Le panneau de
droite contient six fichiers en onglets : un `.apex` place les entités, un `.cpp`
porte la logique du jeu. Pas de fichier à ouvrir à la main : on écrit le texte,
on appuie sur **F5**, la scène est relue ou le projet est recompilé, et le rendu
suit à gauche.

![Éditeur](docs/editor.png)

La fenêtre a quatre zones : la liste des entités à gauche (mise à jour en
direct), le rendu 3D au centre, l'éditeur de code à droite, et la barre d'état en
bas (ligne, colonne, nombre d'entités, état du fichier).

| Zone | Rôle |
| --- | --- |
| `SCENE` | une ligne par entité : maillage et position |
| viewport | le rendu du monde, caméra perspective |
| `scene.apex`, `Drive.cpp` | le texte du fichier actif, coloré : commentaires, chaînes, `#include`, mots-clés, types, nombres |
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
la preuve qu'une image immobile ne paie rien. Dans `ApexDrive`, les deux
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
./build/ApexEditor.exe scenes/courtyard.apex
APEX_SCENE=scenes/courtyard.apex ./build/ApexEditor.exe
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
`Mesh::Prop` en C++ et au nom `crate` dans une scène ; `ApexDrive` en pose trois
à côté de la ligne de départ et `scenes/courtyard.apex` en place trois dans la
cour. Sans l'en-tête, le moteur compile quand même, et l'objet ne dessine tout
simplement rien. Détails : [models/README.md](models/README.md).

## Installateurs

Sous Windows, `packaging/installer/build_installer.sh` construit
`build/ApexCore-Setup.exe` (8,1 Mo). C'est un installateur écrit à la main, sans
Inno Setup ni NSIS :

- les programmes voyagent **dans l'exécutable**, compressés par un LZ77 maison
  (`packaging/installer/lz.h`) et emballés dans une ressource `RCDATA` ;
- la fenêtre est dessinée par GDI dans un bitmap mémoire : dégradé, trois vagues
  qui défilent, barres qui rebondissent, barre de progression avec un reflet qui
  la traverse, pourcentage ;
- l'extraction tourne sur un thread de travail : l'animation ne s'arrête jamais ;
- il écrit les fichiers dans `%LOCALAPPDATA%\ApexCore`, crée les raccourcis du
  menu Démarrer et du bureau (IShellLink) et la ligne « Applications » du
  registre (`HKCU\...\Uninstall\ApexCore`) ;
- il copie le même exécutable sous le nom de `Uninstall.exe` : `--uninstall`
  retire les raccourcis, la clé de registre et les fichiers, puis le dossier
  disparaît tout seul (cmd attend la fin du processus) ;
- `--silent` et `--dir=<chemin>` servent aux scripts et aux tests.

![Installateur](docs/setup.png)

macOS et Linux : `.github/workflows/installers.yml` construit et emballe sur les
runners GitHub — DEB et TGZ sur Ubuntu, ZIP et DMG sur macOS — et publie l'image
rendue par chaque système.

**Aucune fenêtre ne s'ouvre pour le moment sous macOS et Linux.** La couche
fenêtre est encore Win32 seulement : ces deux systèmes compilent le même moteur
avec `src/platform/window_offscreen.cpp`, qui rend dans un tampon mémoire. Les
programmes tournent, `APEX_SHOT` écrit une image, mais rien ne s'affiche à
l'écran. Une fenêtre X11 puis Cocoa est la prochaine étape ; le moteur, le rendu
et les jeux ne changeront pas.

## Compiler et lancer

Prérequis : CMake ≥ 3.20 et un compilateur C++20. Rien d'autre : pas de paquet
graphique, pas de SDK.

Sous Windows avec MSYS2 UCRT64 (testé avec g++ 15.2 et CMake 4.2) :

```sh
pacman -S --needed mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/ApexCore.exe        # demo
./build/ApexEditor.exe      # editor: code on the right, render on the left
./build/ApexEditor.exe scenes/courtyard.apex
./build/ApexSceneCheck.exe scenes/courtyard.apex   # parser, without a window
./build/ApexGameCheck.exe   # regles des jeux, entrees scriptees, sans fenetre
./build/ApexPlatformer.exe
./build/ApexAimTrainer.exe
./build/ApexDrive.exe
```

Les cinq exécutables se lancent aussi par double-clic. Ils sont compilés en
application fenêtre (`WIN32_EXECUTABLE`, sous-système GUI) : Windows n'ouvre
aucune console, ni avant ni après le jeu. Rien à garder ouvert, rien à fermer.
Lancé depuis un terminal, l'affichage de log reste visible dans ce terminal :
le sous-système ne coupe pas les sorties héritées.

Seuls `ApexSceneCheck` et `ApexGameCheck` restent des outils console : l'un
imprime les entités d'une scène, l'autre les règles des trois jeux.

Chaque programme porte l'icône `src/platform/apex.ico` (triangles cyan et blanc
sur fond bleu nuit), compilée par `src/platform/apex_icon.rc`. Explorer, la
barre des tâches et les raccourcis de l'installateur montrent la même image.
Le dessin vient de `src/platform/apex.png`, avec un fond transparent au-delà du
carré arrondi : aucun liseré blanc autour de l'icône. Le `.ico` reprend cette
image à sept tailles (16 à 256), en bitmap 32 bits pour que `LoadIcon` la lise,
et en PNG pour la grande taille. `packaging/icon/make_icon.ps1` la reconstruit
depuis le PNG, et `-Source <fichier.png>` découpe un nouveau dessin.

Dans l'éditeur, **F5** lance la compilation par `CreateProcess` avec
`CREATE_NO_WINDOW` et la sortie redirigée vers `build.log` : la compilation ne
fait pas clignoter de console, ce qui compte maintenant que l'éditeur est un
programme fenêtre.

La fenêtre se ferme avec la croix, ou avec `Engine::quit()`. Le titre affiche
`ApexCore | FPS: XX | Frame: X.XX ms | RAM Arena: X.XX Mo | <état du jeu>`.

Pour une capture reproductible (documentation, test) :

```sh
APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/ApexDrive.exe
APEX_PROFILE=1 APEX_SHOT=frame.bmp APEX_SHOT_FRAMES=60 ./build/ApexDrive.exe   # time per phase
APEX_THREADS=1 ./build/ApexDrive.exe                                            # one thread only
```

Le moteur rend 60 frames, écrit `frame.bmp` (24 bits) et quitte : aucun clic ni
frappe n'est nécessaire.

## Le moteur de rendu maison

Le principe : un **front-end portable** qui ne connaît ni l'OS ni le GPU, et
deux façons de consommer ses commandes.

```text
game (public API)
   └─ apex::World (SoA)        positions, scales, rotations, colours
        └─ Renderer            culling + flat command buffer, 0 allocation
             ├─ backend_cpu    tiled software rasterizer (implemented)
             └─ backend_gpu    native D3D11 / Metal / Vulkan module (interface ready)
                  └─ platform  window + blit (Win32 + GDI, zero copy)
```

### Le command buffer

Une frame = un tableau plat de commandes, de layout fixe :

| Commande | Contenu |
| --- | --- |
| `Clear` | couleur 0x00RRGGBB |
| `SetPipeline` | identifiant de pipeline (un seul : opaque, éclairé, texturé) |
| `DrawIndexed` | offsets de sommets/indices, nombre d'instances, texture, `uvScale`, matrices `mvp` et `model` |
| `Present` | fin de frame |

Le CPU et un futur backend GPU lisent **la même structure** : mêmes `Vertex`
(position, normale, uv = 32 octets), même matrice colonne-major, mêmes
commandes. Aucune traduction de données entre les deux modes.

### Le rastraiseur CPU

- **Un thread par cœur.** L'écran est coupé en bandes horizontales, une par
  thread (main incluse, jusqu'à seize). Chaque bande possède ses lignes du
  tampon couleur et du Z-buffer : aucun verrou dans la boucle de pixels, et le
  rendu suit le nombre de cœurs. `APEX_THREADS=1` force le mode mono-thread
  pour comparer.
- **Scissor.** `Engine::setViewport()` limite le rendu 3D à un rectangle. Dans
  l'éditeur, les panneaux couvrent la moitié de l'écran : leurs pixels ne sont
  jamais ombrés, ce qui divise le coût du rendu par deux.
- **Profondeur 16 bits** : moitié moins de bande passante qu'un Z-buffer 32
  bits, et 65 536 niveaux suffisent largement en 640×360.
- **Coordonnées sous-pixel 28.4** : les arêtes sont évaluées en entiers
  (`edgeFunction`), d'où zéro fissure entre deux triangles voisins.
- **Interpolation par équations de plan.** Profondeur, 1/w, coordonnées de
  texture, normales et position monde sont des plans dans l'espace écran : la
  boucle de pixels ne fait qu'ajouter, elle ne reconstruit jamais une somme
  barycentrique.
- **Intervalles de ligne exacts.** Une ligne parcourt les pixels que le triangle
  couvre vraiment, pas sa boîte englobante : une sphère de 480 petits triangles
  ne balaie pas dix fois sa propre surface.
- **Chemin rapide des faces plates.** Un sol, un mur ou une boîte ont une seule
  normale par triangle : ils sont éclairés une fois, et la lumière est repliée
  dans la courbe sRGB (`sqrt`). Le pixel coûte alors une multiplication entière
  par canal, une lecture de texel et un test de profondeur : aucune division,
  aucune racine carrée, aucune table dans la boucle.
- **Éclairage par pixel sur les faces courbes.** Sphères, cylindres et coques de
  voiture interpolent la normale et la position monde et calculent le reflet
  (exposant 32) par pixel : une sphère de 20 segments reste ronde.
- **Rejet des faces arrière des solides fermés** (boîte, sphère, cylindre,
  caisse cuite) : la moitié des triangles d'une sphère n'atteint jamais l'étape
  pixel. Les quads, les coques de voiture et les patchs de Bézier restent double
  face, parce que le joueur peut les regarder de derrière.
- **Clipping du plan proche** en espace homogène (Sutherland-Hodgman contre
  `w ≥ 0.02`) : un sol de 400 m dont la caméra est à l'intérieur reste dessiné.
- **Brouillard par pixel**, calculé depuis la profondeur de vue du pixel : un
  sol de 400 m dont les coins sont derrière la caméra ne vire pas au bleu. Une
  face qui reste dans une même bande de brouillard ne paie rien.
- **Répétitions de texture à taille du monde**, pas en fraction de l'objet : une
  brique a la même taille sur une caisse de 1 m et sur un mur de 40 m. Une face
  plate tire ses UV de sa position monde, donc aucune face n'est étirée, et au-delà
  de 2 répétitions le détail se fond dans la couleur moyenne de la tuile, ce qui
  empêche un sol lointain de se couvrir de bandes diagonales.
- **Textures échantillonnées en perspective**, avec une moyenne 2×2 quand une
  face dessine sa texture plus petite qu'un pixel : un sol carrelé lointain ne
  scintille pas.
- **Profondeur linéaire** en `u16` (pas de 3,8 mm sur 250 m) au lieu du z NDC,
  dont tous les niveaux sont près de l'œil : la route reste sur le sol et les
  monticules restent sur l'herbe.
- **Correction gamma** en sortie (`sqrt`) : l'éclairage est linéaire, le tampon
  est sRGB, sinon les textures sombres deviennent noires.

### Budget d'une frame

`APEX_BENCH` rend un nombre fixe de frames **sans le blit de fenêtre** et imprime
le temps. Windows présente une fenêtre au rythme de l'écran : un moteur rapide
continue donc d'afficher 60 fps. Le bench est le chiffre à comparer avec un
budget de 16,6 ms par frame.

```text
APEX_BENCH=200 ./build/ApexDrive.exe
[bench] 200 frames | build 0.02 ms | raster 5.60 ms | total 5.62 ms |
        178 fps render | 2169 triangles, 273663 pixels |
        render 640x360, 4 threads
```

Même machine (4 cœurs, 640×360, quatre threads de rendu) :

| Scène | Triangles | Pixels | Frame | fps de rendu |
| --- | --- | --- | --- | --- |
| `ApexDrive` | 2 169 | 273 663 | 5,60 ms | 178 |
| `ApexAimTrainer` | 2 595 | 173 423 | 4,22 ms | 237 |
| `ApexPlatformer` | 108 | 18 573 | 0,46 ms | 2 140 |
| démo `ApexCore` (96 objets) | 9 511 | 230 139 | 9,34 ms | 107 |

Une frame à 60 fps dispose de 16,6 ms. La scène de conduite en dépense 5,6 : elle a
3× de marge pour ajouter des objets, des effets ou une résolution plus grande.
`APEX_PROFILE=1` imprime les mêmes compteurs, avec le temps de chaque phase.
Meilleur de trois passages, machine chargée à 5 % ; les pixels comptés dépassent un
peu l'écran, parce que l'herbe sous la route est encore dessinée.

**Ce que le moteur ne fait pas.** Une frame de jeu triple A, c'est des millions de
triangles, plusieurs gigaoctets de textures et des milliers de shaders : il faut un
GPU et sa mémoire. Un rastraiseur CPU avec 4 Mio d'arène, une lumière et aucun
shader ne peut pas rendre cela à 60 fps, quelle que soit la résolution. ApexCore
vise les scènes petites et stylisées : quelques milliers de triangles, huit
textures procédurales de 64 pixels, une lumière. Dans ce budget il est petit
(6,6 Mo privés), déterministe et démarre en quelques millisecondes. Il tient
500 fps ou plus sur une scène de quelques centaines de triangles, et 178 à 237 fps
sur les deux jeux 3D.

### Textures et maillages

Tout est généré au démarrage, pas de fichier, pas de décodeur d'image :
un atlas 256×256 de 4×4 tuiles de 64 pixels (blanc, damier, brique, herbe,
asphalte, métal, cible, bois) et quatre maillages (boîte, sphère, cylindre,
quad). Le nombre de répétitions d'une texture est envoyé par draw
(`uvScale` = moitié de la plus grande dimension), donc une route de 60 m
affiche des texels carrés au lieu d'étirer une seule image.

### La fenêtre (seul fichier qui inclut un en-tête système)

`src/platform/window_win32.cpp` crée la fenêtre avec `CreateWindowEx`, possède
une section DIB 32 bits **top-down** et dessine dedans. Le rastraiseur écrit
directement dans cette mémoire (zéro copie) ; `StretchDIBits` l'envoie à l'écran
en la mettant à l'échelle de la fenêtre. Le front-end ne voit que l'interface
`platform::Window` : porter le moteur sur X11, Wayland, Cocoa ou WASM revient à
écrire un fichier de cette taille.

### Le mode GPU

Le module natif n'est pas encore écrit (`backend_gpu/gpu_backend.cpp` renvoie
`nullptr`, donc le moteur rend en logiciel). L'interface est en place :
`create` / `execute` / `present` / `destroy`, alimentée par les mêmes commandes.
Une implémentation Direct3D 11 sur Windows (ou Metal sur Apple, Vulkan sous
Linux) se branche sans toucher au moteur ni aux jeux, avec un repli automatique
sur le CPU si le device refuse de se créer.

## Utiliser le moteur

L'API publique tient dans `include/apex/ApexCore.h`. Copie
`src/demo/DemoGame.cpp` pour commencer.

```cpp
#include "apex/ApexCore.h"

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
| `apex::Game` | `onStart`, `onFixedUpdate`, `onOverlay` (HUD), `onShutdown` |
| `apex::Engine` | `init`, `run`, `shutdown`, `quit`, `isKeyDown`, `nextChar`, `setMouseCaptured`, `mouseDelta`, `mousePosition`, `mouseClickPosition`, `isMouseDown`, `mouseClicked`, `world`, `camera`, `setClearColor`, `setStatus`, `setViewport`, `fillRect`, `drawText`, `textWidth`, `fps`, `frameMs`, `arenaUsedBytes` |
| `apex::World` | `spawn(mesh, position, size)`, `setPosition`, `setScale`, `setRotationX/Y/Z`, `setColor`, `setTexture`, `count` |
| `apex::Camera` | `lookFrom(position, target)`, `setPerspective(fov)`, `setOrthographic(halfHeight)` |
| `apex::Mesh` | `Box`, `Sphere`, `Cylinder`, `Quad`, `CarBody`, `CarCanopy` |
| `apex::Texture` | `White`, `Checker`, `Brick`, `Grass`, `Asphalt`, `Metal`, `Target`, `Wood` |
| `apex::Vec2` / `Vec3` / `Mat4` | maths maison : produits, normalisation, `perspective`, `orthographic`, `lookAt` |

Règles dans les rappels :

- `onFixedUpdate` reçoit toujours `1/60` s. Ne lis pas l'horloge : le moteur
  fournit le temps, la simulation reste reproductible.
- Aucune allocation : pas de `new`, `malloc`, `std::vector` ni `std::string`.
  La capacité est fixée dans `Config`, `spawn()` refuse au-delà.
- Une entité = un maillage, une échelle (1 = une unité), une couleur et une
  texture. On construit un objet complexe en assemblant plusieurs entités.

Pour lier le moteur à un autre projet :

```cmake
add_subdirectory(path/to/ApexCore)
target_link_libraries(MyGame PRIVATE apexcore)
```

## Mémoire et déterminisme

- **Une allocation système au démarrage** : l'arène réserve `Config::arenaBytes`
  (4 Mio par défaut, 6 Mio pour l'éditeur). Géométrie, atlas, command buffer,
  tableaux du monde et Z-buffer sont découpés dedans. Le processus complet
  tourne à 6,6 Mo privés pour la conduite.
- **Zéro allocation par frame** : la boucle ne fait que des écritures dans des
  tableaux pré-alloués. Le titre est formaté dans un tampon de pile.
- **Structure of Arrays** : une entité = 16 mots de 4 octets (64 octets) répartis
  en tableaux contigus (positions, échelles, rotations, couleurs, état
  précédent). 1024 entités = 64 Kio, parcourus en ligne droite.
- **Pas fixe 60 Hz** (`kFixedTimestep = 1/60`), rendu non borné. Le temps mural
  est accumulé puis consommé par tranches exactes, `alpha` interpole l'état
  visuel entre deux pas, et le delta est plafonné à 250 ms.
- **Aucun shader compilé à l'exécution** : il n'y a pas de shader du tout.

## État des vérifications

- Compilation Windows complète (MSYS2 UCRT64, g++ 15.2, CMake 4.2, Ninja) en
  `-O3 -fno-exceptions -fno-rtti -Wall -Wextra -Werror` : zéro erreur, zéro
  avertissement.
- Les cinq exécutables tournent en mode CPU sur la machine de test, en
  640×360, avec le pool de threads : **178 fps de rendu pour la conduite**, 107
  pour la démo, 237 pour l'aim trainer, 2 140 pour la plateforme (108 triangles,
  caméra orthographique). Mesuré par `APEX_BENCH=200`, qui saute le blit de
  fenêtre : à l'écran la fenêtre est présentée au rythme du moniteur. Le
  rastraiseur prend 5,6 ms par frame dans la conduite, la construction des
  commandes 0,02 ms. Les scènes se capturent sans fenêtre avec
  `APEX_OFFSCREEN=1 APEX_SHOT=out.bmp`.
- L'éditeur rend en 1280×720 sans mise à l'échelle (le texte reste net) :
  **10,4 ms de rastraiseur** (le scissor ne dessine que le viewport) et 8,3 ms
  d'interface GDI, environ 53 i/s. Une image de référence : `APEX_PROFILE=1`
  imprime le temps de chaque phase.
- Mémoire du processus : 6,6 Mo privés pour la conduite, 11,3 Mo pour
  l'éditeur (arène de 4 Mio, 6 Mio pour l'éditeur). L'arène entière est allouée
  une fois et découpée, il n'y a aucun `malloc` dans la boucle.
- Éditeur vérifié par envoi de messages, sans toucher au pointeur : un clic à la
  ligne 6 colonne 8 dans le panneau de code, puis `flèche bas`, donnent bien
  `Ligne 7, Col 8` dans la barre d'état (capture d'écran de la fenêtre).
- Éditeur de code vérifié par envoi de messages :
  `ApexEditor.exe src/games/Drive.cpp` ouvre `Drive.cpp` dans son onglet, garde la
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
- Icône vérifiée : `ExtractAssociatedIcon` sur `ApexDrive.exe` rend bien le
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
- Le mode GPU natif n'existe pas encore : tout passe par le rastraiseur CPU.

## Étape suivante

Écrire `backend_gpu/gpu_backend.cpp` pour Windows (Direct3D 11), puis Apple
(Metal) et Linux (Vulkan), sur l'interface déjà en place. Ensuite : un pool de
threads sur les tuiles (les tuiles sont déjà indépendantes), et culling par
volume englobant plutôt que par centre.
