# RenderbudShow — tranche verticale, CTest et audit final

Date : **17 décembre 2026**. Poste de test : Windows, Git Bash MSYS2, GCC Release
`-O3 -fno-exceptions -fno-rtti -Wall -Wextra -Werror`, Ninja, 4 threads CPU.
Commit et push effectués le 17 décembre 2026 sur main.

## 1. Ce que fait RenderbudShow

`RenderbudShow` (`src/showcase/ShowcaseMain.cpp`, `ShowcaseContent.*`) assemble
les briques des prompts 31 à 43 dans une seule scène jouable :

- **Monde à cellules streamées** : 9 cellules (`scenes/showcase_cells/cell_-1_-1`
  à `cell_1_1`, 24 m de côté, 3 props et une dépendance cuite chacune) chargées
  par `scene::StreamingWorld` sur son thread de chargement, avec rayon 16 m et
  déchargement à 28 m. Le contenu résident est recopié dans le monde du moteur
  quand l'ensemble des cellules change ; le HUD affiche cellules chargées,
  actives, en chargement, props et cellules déchargées.
- **Héros glTF cuit** : `assets/runtime_character.apxb` (squelette, peau et clips
  `Idle`/`Walk`) est spawné par `Engine::spawnAnimatedModel` et
  piloté par une machine à états `idle ↔ walk` (déclencheurs `walk` et `stop`,
  crossfades 0,18 s / 0,22 s). Sans clavier le héros suit une patrouille circulaire
  déterministe ; `WASD` le contrôle, `Shift` accélère.
- **Physique** : 6 caisses `assets/runtime_crate.apxb` avec colliders dynamiques
  (boîte 0,4 m, masse 4 kg) qui tombent sur le terrain heightfield, plus les
  colliders statiques des cellules. Un **ragdoll** à 7 corps (squelette du héros,
  `buildRagdoll`) est créé au 8e pas fixe (`stepCount_ == 8`) avec une impulsion
  sur le torse ; ses
  articulations sont visibles par 7 sphères orange. `Space` applique une nouvelle
  impulsion, `R` remet les caisses en place.
- **Audio** : musique procédurale bouclée sur le bus `Music` (4 s, accords générés
  en PCM 48 kHz), pas de pied 3D spatialisé sur le héros, impact 3D au ragdoll et
  deux balises 3D bouclées placées dans la scène, le tout via `audio::Audio`
  (WASAPI/ALSA/CoreAudio, repli backend nul).
- **Navigation** : grille `NavWorld` 80×80 (cellules de 0,5 m) construite sur un
  `PhysicsWorld` statique avec 4 obstacles, 4 agents colorés avec demandes A*,
  lissage et séparation ; les agents visibles suivent le terrain.
- **Réseau loopback** : `NetServer` UDP sur `127.0.0.1` (port éphémère) et un
  `Connection` client dans le même processus ; le client se connecte, envoie un
  message fiable `hello`, le serveur diffuse ses snapshots et le client compte
  les snapshots reçus. `APEX_SHOWCASE_NET=0` désactive la démo.
- **HUD** : compteurs streaming, animation, physique, ragdoll, navigation, audio,
  réseau, FPS et mode de rendu.

### Contenu généré

`scenes/showcase.apex` (terrain 72 m, résolution 33, 2 couches, héros, 4 props,
soleil et lampe), `scenes/showcase.apex.rig` (sidecar de rig du héros : squelette,
2 clips, 2 états, 2 transitions) et `scenes/showcase_cells/*.apexcell` sont générés
par `ensureShowcaseContent()` s'ils manquent. `APEX_SHOWCASE_REGEN=1` les
régénère. Les fichiers existants ne sont jamais écrasés par le jeu, pour garder
les modifications faites dans l'éditeur.

## 2. Commandes

```sh
cmake --build build -j 4
ctest --test-dir build --output-on-failure

# Bench CPU 640x360 (FXAA, ombres low 512, audio nul, hors écran)
APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_GPU=0 APEX_AUDIO=0 ./build/RenderbudShow.exe

# Smoke sans fenêtre avec auto-vérifications (utilisé par CTest)
APEX_OFFSCREEN=1 APEX_BENCH=180 APEX_SHOWCASE_SMOKE=1 APEX_AUDIO=0 APEX_GPU=0 \
  ./build/RenderbudShow.exe

# Sans réseau loopback
APEX_SHOWCASE_NET=0 APEX_OFFSCREEN=1 APEX_BENCH=60 ./build/RenderbudShow.exe

# Captures
APEX_OFFSCREEN=1 APEX_AUDIO=0 APEX_GPU=0 APEX_SHOT=bmp APEX_SHOT_FRAMES=90 \
  ./build/RenderbudShow.exe
APEX_OFFSCREEN=1 APEX_AUDIO=0 APEX_GPU=0 APEX_SHOT=docs/editor_showcase.bmp \
  APEX_SHOT_FRAMES=12 APEX_EDITOR_LAYOUT="$TEMP/apex_editor_layout_showcase.cfg" \
  ./build/RenderbudEditor.exe scenes/showcase.apex
```

## 3. Résultats mesurés

### Bench RenderbudShow, CPU 640×360

Trois passages, `APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_GPU=0 APEX_AUDIO=0`,
FXAA, ombres `low` 512 (2 cascades), 4 threads :

| Passage | Total | fps affiché | Triangles | Compteurs `[render]` |
| --- | --- | --- | --- | --- |
| 1 | 17,07 ms | 59 | 2 103 | draws 29→22, instances 29, lots 2, culledBoxes 14, LOD 6/0/0/0 |
| 2 | 17,08 ms | 59 | 2 107 | idem |
| 3 | 17,81 ms | 56 | 2 133 | idem |
| **Médiane** | **17,08 ms** | **59** | **2 107** | cellules chargées 4 / 3 / 3 |

Le rendu tient 56–59 fps de rendu en 640×360 sur ce CPU ; la cible 60 fps n'est
pas atteinte de peu en médiane (59 fps), et les chiffres ne sont pas arrondis.

**Optimisation du 17/12/2026 (après revue)** : ombres désactivées par défaut dans
RenderbudShow (`APEX_SHADOW_QUALITY=low|medium|high` les rallume), résolution
d'ombre 256 px, deux lampes ponctuelles au lieu de trois, et culling Hi-Z sauté
sous 48 commandes de dessin. Mesures locales dans les mêmes conditions :
11,43–12,35 ms (81–87 fps) avec les ombres coupées, contre 15,85–17,79 ms
(56–63 fps) avec la config précédente ; sur une machine chargée (navigateur et
outils actifs), le même binaire mesure 22 ms (45 fps). La collision du héros
utilise désormais le contrôleur capsule (terrain, props streamés, caisses
dynamiques et ragdoll) et le smoke vérifie `collision=1`.
Un contrôle final identique après mise à jour des docs donne 17,42 ms / 57 fps
(2 106 triangles) : la variance d'un passage à l'autre est d'environ 0,3 ms.

Réseau loopback : `net loopback started on 127.0.0.1:<port>`, puis
`net loopback connected`. Ragdoll : 7 joints, 26 corps physiques au total.
Streaming initial : 2 à 4 cellules chargées, 6 à 12 entités, 1 handle d'asset.

### Smoke CTest

`APEX_OFFSCREEN=1 APEX_BENCH=180 APEX_SHOWCASE_SMOKE=1 APEX_AUDIO=0 APEX_GPU=0` :

```text
[showcase] streaming: 4 cells loaded, 12 entities, 1 asset handles
[showcase] net loopback started on 127.0.0.1:...
[showcase] net loopback connected
[showcase] ragdoll: 7 joints, 26 bodies
[showcase-smoke] ok: cells=4 props=12 hero=animating bodies=26 ragdoll=7
                  nav=4/4 audio=null net=connected/2 snapshots steps=106
```

Avec `APEX_SHOWCASE_NET=0` : `net=off/0`, sortie 0 également.

### CTest

`enable_testing()` et 20 tests sont déclarés dans `CMakeLists.txt`, exécutés
depuis la racine du dépôt : `ApexToolsCheck`, `ApexAssetCheck`,
`ApexAnimationCheck`, `ApexPhysicsCheck`, `ApexScriptCheck`, `ApexUiCheck`,
`ApexGameCheck`, `ApexSceneCheck` (`scenes/courtyard.apex`), `ApexSceneV2Check`,
`ApexEditorCheck`, `ApexRuntimeAssetCheck`, `ApexRuntimeAnimCheck`,
`ApexServicesCheck`, `ApexStreamCheck`, `ApexSimCheck`, `ApexNavCheck`,
`ApexNetCheck`, `ApexMaterialCheck`, `ApexTerrainCheck`, `RenderbudShowSmoke`.

Résultat local Windows : **20/20 verts**, temps total 43,7 s (Stream ≈ 18 s,
Sim ≈ 15 s, ShowcaseSmoke ≈ 3,4 s ; 48 s au premier passage).

Écart corrigé pendant l'ajout de CTest : `ApexSceneV2Check` plaçait un
`scene::CommandBuffer` de 8 192 commandes (≈ 2 Mio) sur la pile Windows par défaut
de 1 Mio et tombait en débordement de pile (`0xC00000FD`) ; il est maintenant en
stockage statique dans le test, sans modifier le moteur.

### Renderbud Editor : ouverture, édition, sauvegarde/rechargement

- `ApexEditorCheck` contient `testShowcaseScene()` : ouverture de
  `scenes/showcase.apex`, présence du terrain 33×33, nœud `hero` référençant
  `assets/runtime_character.apxb`, rig chargé depuis le sidecar (2 clips,
  2 états, 2 transitions), édition de la position du héros, renommage, élévation
  du terrain au pinceau, sauvegarde dans un fichier temporaire avec son sidecar
  `.rig`, rechargement et vérification que la transform, le terrain et le rig
  persistent. Test vert.
- `RenderbudEditor.exe scenes/showcase.apex` en hors écran ouvre la scène : la barre
  de titre, la hiérarchie (`hero`, `marker_west`, `marker_east`, `crate_floor`,
  `crate_stack`, `sun`, `lamp_spawn`), le viewport 3D (terrain, héros importé,
  piliers, caisses) et la console (`scene chargee: showcase.apex`) sont visibles
  sur `docs/editor_showcase.png`.
- L'édition interactive à la souris dans la fenêtre n'a pas été rejouée dans ce
  lot ; elle passe par les mêmes commandes que le test headless.

## 4. Documentation, CI et captures

- `CMakeLists.txt` : cible `RenderbudShow`, `enable_testing()`, 20 `add_test`.
- `.github/workflows/ci.yml` (nouveau) : build Release + `ctest` sur Windows
  (MSYS2 UCRT64, GCC/Ninja), Linux (GCC, en-têtes Vulkan) et macOS (Clang/Ninja).
  `.github/workflows/installers.yml` lance aussi `ctest` sur Linux et macOS.
- `docs/showcase.png` (640×360, trame 90) et `docs/editor_showcase.png`
  (1280×720, 12 trames) ont été relues après conversion BMP → PNG.
- `README.md`, `README.fr.md`, `FAQ.md`, `llms.txt`, `baseline.txt` et `PLAN.md`
  sont mis à jour avec les chiffres et les limites ci-dessous.

## 5. Audit final : ce qui marche, ce qui manque, hors-périmètre, priorités

### Ce qui marche (vérifié)

- Les 19 checkers historiques et le smoke `RenderbudShow` passent sous CTest
  (20/20), build complet Release sans avertissement.
- Build complet de toutes les cibles (jeux, éditeur, outils, PBR, ombres, stress,
  showcase) : code 0.
- RenderbudShow s'exécute hors écran avec et sans réseau (`APEX_SHOWCASE_NET=0`),
  avec auto-vérifications : terrain, héros animé, streaming, physique, ragdoll,
  navigation, audio, réseau.
- Le rendu CPU hors écran de la scène complète tient 56–59 fps en 640×360
  (médiane 17,08 ms) avec FXAA et ombres basses.
- L'éditeur ouvre la scène, son rig et son terrain ; le test headless édite le
  héros et le terrain, sauvegarde et recharge.
- Captures relues et cohérentes : `docs/showcase.png`, `docs/editor_showcase.png`.

### Ce qui manque ou reste faible (chiffré)

- **Audio** : les essais headless utilisent le backend nul (`audio: null`) et
  `APEX_AUDIO=0` ; aucune écoute sur un vrai périphérique n'a été faite dans ce
  lot. La musique est procédurale, pas un WAV cuit chargé par `RenderbudShow`.
- **Ragdoll** : 7 corps et contraintes simulent et s'affichent en marqueurs, mais
  la pose lue par `readRagdollPose` n'est pas réappliquée au maillage skiné du
  héros ; le personnage reste animé pendant que le ragdoll tombe à côté.
- **Streaming** : seulement 9 cellules / 27 props ; la copie vers `Engine::world`
  est manuelle à chaque changement d'ensemble résident. Le chemin « zéro
  allocation par frame » n'a pas été remesuré dans RenderbudShow (il l'est dans
  `ApexStreamCheck`).
- **Réseau** : boucle locale dans le même processus uniquement ; pas de joueur
  distant, pas d'interpolation ni de réconciliation dans RenderbudShow. Le test
  vérifie la connexion UDP et 2 snapshots reçus sur 180 trames.
- **Éditeur** : ouverture et édition vérifiées par le core headless et une
  capture ; pas de session GUI interactive rejouée.
- **CI** : le workflow Windows/Linux/macOS est écrit, mais seules les commandes
  Windows ont été exécutées sur ce poste ; Linux et macOS ne sont pas vérifiés
  ici.
- **Performance** : 59 fps médian (56 au pire passage) en 640×360 avec ombres
  basses ; la barre des 60 fps n'est pas franchie. Les ombres medium et la
  résolution 1280×720 ne sont pas mesurées pour RenderbudShow.
- **Déterminisme** : les mises à jour réseau (temps mural, sockets) et le
  chargement asynchrone rendent une partie de la scène non déterministe, même si
  le pas fixe, la patrouille du héros et les agents le sont.

### Hors-périmètre

- Jeu complet, contenu AAA, monde ouvert de grande taille, sauvegarde de partie.
- Streaming de textures, audio long en streaming, occlusion/Doppler avancés.
- Tissu, corps mous, fracturation dynamique généralisée, ragdoll skinné.
- Réseau étendu (relais, NAT, prédiction client, anti-triche), MMO.
- Éditeur multiplateforme complet, débogueur visuel, compilation de shaders.
- Ray tracing, Nanite/Lumen, graphe de shaders, DCC intégré.

### Prochaines priorités

1. Brancher `StreamingWorld` directement dans le rendu et la physique du moteur
   (fin de la copie manuelle), puis mesurer le zéro allocation par frame.
2. Appliquer `readRagdollPose` au maillage skiné et basculer animation → ragdoll
   sur un événement de jeu.
3. Lire de vrais sons cuits `.apxa`/WAV dans RenderbudShow et vérifier la sortie
   audio sur un périphérique réel.
4. Faire tourner la CI sur Linux et macOS, corriger les écarts, et ajouter un
   test d'édition interactif de l'éditeur (ou capture guidée par événements).
5. Pousser RenderbudShow sous 16,6 ms constants (profilage : 29 dessins → 22,
   ombres basses, terrain + 33 entités) et mesurer en 720p et ombres medium.
6. Étendre la démo réseau : second personnage répliqué, interpolation des
   snapshots et test à deux processus.

**Aucun commit, aucun push.**
