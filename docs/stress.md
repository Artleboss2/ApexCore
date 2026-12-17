# ApexStress : LOD, culling par volume et instanciation

Date des mesures : **17 décembre 2026** (poste de test habituel, Windows, Git Bash MSYS2,
GCC Release `-O3 -Wall -Wextra -Werror`, build Ninja). Aucun commit n'a été fait.

## Ce qui a été ajouté

### Cuiseur et format cuit v4

- `kCookedModelVersion` passe de 3 à 4 ; `kCookerVersion` passe de 2 à 3 pour forcer
  la recuisson des modèles en cache.
- `generateModelLods(ModelData &)` (déclarée dans `src/assets/cooker.h`, implémentée dans
  `src/assets/cooker.cpp`) construit jusqu'à deux niveaux de LOD supplémentaires par
  primitive par **clustering de sommets** : grille spatiale de 12 puis 6 cellules sur le
  côté le plus long de la boîte englobante, sommet fusionné au barycentre (position, UV,
  tangente, normale moyennée puis normalisée), triangles dégénérés supprimés, sommets
  inutilisés compactés. Un niveau n'est gardé que s'il réduit les triangles d'au moins
  25 % et garde au moins 8 triangles.
- Le cuiseur appelle `generateModelLods` pour les modèles sans peau (`model.skins.empty()`).
- Le format `.apxb` v4 écrit, après chaque primitive de base, un compteur de LOD puis
  chaque LOD (nombre de sommets/indices + données). Les fichiers v1, v2 et v3 restent
  lisibles (`version >= 1 && version <= kCookedModelVersion`).
- `MeshPrimitive::lods` porte les niveaux ; `RuntimeAssets` les téléverse dans la même
  région de géométrie partagée et expose chaque niveau comme un `RuntimeDrawPart`
  consécutif (`lodGroup`, `lodLevel`, `lodCount`, `boundsMin`, `boundsMax`).

### Renderer : LOD projeté, culling par boîte, batching

- `Renderer::drawImportedLod` choisit le niveau par **taille projetée à l'écran** : la
  boîte englobante locale est projetée par `viewProjection * model`, et le niveau dépend
  de la fraction d'écran couverte (seuils `kLodScreenSize0 = 0,22` et
  `kLodScreenSize1 = 0,07`). Une boîte en partie derrière l'œil reste en LOD 0.
- Le culling de `Renderer::draw` et de `drawImportedLod` teste les **8 coins** de la boîte
  englobante transformée : rejet seulement si toute la boîte est hors d'un plan
  gauche/droite/bas/haut ou entièrement derrière l'œil. Ce n'est plus un test sur le
  centre seul ; les grands plans de sol restent visibles quand ils couvrent l'écran.
- `Renderer::end()` fusionne les dessins **opaques identiques** (même tranche de
  géométrie, texture, couleur, matériau, flags, UV, offsets) en une commande
  `instanceCount > 1` avec `InstanceTransform` (matrices `mvp` et `model` par instance).
  Les dessins alpha blend/mask ne sont pas fusionnés pour préserver l'ordre.
- `CpuRaster::execute` développe les commandes instanciées en une commande par instance
  avant les passes ombres/occlusion/tuiles. Les backends D3D11, Vulkan et Metal bouclent
  sur les instances avec les mêmes matrices ; D3D11 accepte aussi les modèles importés
  sur son shader (UV d'origine via le flag `kRenderKeepUv`). Les textures runtime, la
  terrain et les backends sans support des UV importés gardent le repli CPU.
- `RenderStats` et une ligne `[render]` en mode bench exposent les compteurs : dessins
  soumis → commandes après batching, instances, lots fusionnés, boîtes éliminées et
  LOD sélectionnés.

### Scène ApexStress

`src/tools/StressScene.cpp`, cible `ApexStress` dans `CMakeLists.txt`.

- 3 modèles procéduraux cuits en v4 avec LOD :
  - `StressSphereA` : 1 472 → 868 → 252 triangles ;
  - `StressTorus` : 1 280 → 616 → 136 triangles ;
  - `StressSphereB` : 2 480 → 912 → 252 triangles.
- 31 instances par défaut (12 + 12 + 7) = **50 384 triangles de base (LOD0)**.
- 32 lumières : 1 directionnelle (clé d'ombre), 15 ponctuelles, 16 projecteurs ; le
  renderer évalue les 16 plus fortes par pixel (`kMaxLights = 16`).
- Sol, caméra en orbite (mouvement horizontal et vertical), matériaux PBR distincts.
- `APEX_STRESS_MULT=5` porte la scène à 155 instances et **251 920 triangles de base**
  pour la cible GPU 250k.
- Par défaut : 640×360, AA désactivé (`Config::antiAliasing = 0`), ombres désactivées
  (`Config::shadowQuality = 0`). `APEX_SHADOW_QUALITY=medium APEX_SHADOW_RES=512`
  active les ombres.

## Commandes de mesure

```sh
# CPU 640x360, défaut (ombres off, AA off)
APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_GPU=0 ./build/ApexStress.exe

# CPU avec ombres (512 px, medium)
APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_GPU=0 \
  APEX_SHADOW_QUALITY=medium APEX_SHADOW_RES=512 ./build/ApexStress.exe

# GPU D3D11 1080p, 50k triangles de base (scène par défaut)
APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_RENDER_WIDTH=1920 APEX_RENDER_HEIGHT=1080 \
  ./build/ApexStress.exe

# GPU D3D11 1080p, ~250k triangles de base
APEX_OFFSCREEN=1 APEX_BENCH=200 APEX_RENDER_WIDTH=1920 APEX_RENDER_HEIGHT=1080 \
  APEX_STRESS_MULT=5 ./build/ApexStress.exe
```

## Résultats mesurés (17/12/2026)

Un seul programme lancé à la fois. Machine : Windows, GPU **Intel(R) HD Graphics 5500**
(GPU intégré, 1 Gio), 4 threads CPU pour le raster logiciel.

### CPU 640×360, défaut (ombres off, AA off)

| Passage | Total | fps affiché | Triangles dessinés | Compteurs `[render]` |
| --- | --- | --- | --- | --- |
| 1 | 25,19 ms | 40 | 8 036 | draws 24→9, instances 24, lots 4, culledBoxes 8, LOD 2/16/5/0 |
| 2 | 25,31 ms | 40 | 8 033 | identique |
| 3 | 25,50 ms | 39 | 8 035 | identique |
| **Médiane** | **25,31 ms** | **40** | **8 035** | 50 384 triangles de base → 8 035 après LOD/culling |

- **Cible CPU ≥ 60 fps à 640×360 pour 50 000 triangles, 16 lumières éclairées et ombres :
  manquée.** Le chiffre réel est **40 fps (25,31 ms médian)** avec les ombres désactivées
  par défaut ; avec `APEX_SHADOW_QUALITY=medium APEX_SHADOW_RES=512` (un passage) :
  **24,86 ms / 40 fps**. Le coût dominant est l'éclairage PBR de 16 lumières par pixel
  sur 194 270 pixels couverts, pas la géométrie (8 035 triangles après LOD).
- LOD actif : sur les 31 instances, 2 en LOD 0, 16 en LOD 1, 5 en LOD 2, 8 éliminées par
  la boîte englobante. Batching actif : 24 dessins soumis → 9 commandes, 4 lots
  fusionnés (instances 24, le sol restant seul).

### GPU D3D11 1080p, 50k triangles de base (défaut, ombres off)

| Passage | Total | fps affiché | Triangles dessinés | Compteurs `[render]` |
| --- | --- | --- | --- | --- |
| 1 | 69,48 ms | 14 | 16 071 | draws 22→8, instances 22, lots 5, culledBoxes 10, LOD 1/13/7/0 |
| 2 | 70,16 ms | 14 | 16 058 | identique |
| 3 | 69,29 ms | 14 | 16 072 | identique |
| **Médiane** | **69,48 ms** | **14** | **16 071** | |

### GPU D3D11 1080p, ~250k triangles de base (`APEX_STRESS_MULT=5`)

| Passage | Total | fps affiché | Triangles dessinés | Compteurs `[render]` |
| --- | --- | --- | --- | --- |
| 1 | 98,58 ms | 10 | 80 261 | draws 111→10, instances 111, lots 9, culledBoxes 45, LOD 10/69/31/0 |
| 2 | 100,08 ms | 10 | 80 639 | draws 112→10, instances 112, lots 9, culledBoxes 44, LOD 11/70/30/0 |
| 3 | 100,76 ms | 10 | 80 843 | draws 109→10, instances 109, lots 9, culledBoxes 47, LOD 11/68/29/0 |
| **Médiane** | **100,08 ms** | **10** | **80 639** | 155 instances, 251 920 triangles de base |

- **Cible GPU ≥ 60 fps en 1080p pour 250 000 triangles : manquée** sur ce matériel.
  Le chiffre réel est **10 fps (100,08 ms médian)** sur le backend D3D11 avec un GPU
  intégré Intel HD Graphics 5500 ; aucun GPU discret n'est disponible sur ce poste.
  La version 50k de la scène donne 14 fps (69,48 ms médian) dans les mêmes conditions.
- LOD et culling sont bien actifs : 109–112 dessins soumis, 44–47 boîtes éliminées,
  155 instances → 10 commandes GPU, 80 639 triangles réellement soumis après LOD.

## Captures

- `docs/stress.png` : capture CPU 640×360 (scène par défaut, AA off, ombres off,
  `APEX_SHOT` à la trame 90).
- `docs/stress_gpu.png` : même scène sur le backend D3D11, 640×360, trame 90, pour
  vérifier la cohérence visuelle du chemin importé GPU.

Les deux images ont été relues après conversion BMP → PNG.

## Limites connues

- Les LOD sont générés par clustering de sommets (pas de préservation topologique) ;
  seuls deux niveaux supplémentaires sont produits, avec des seuils d'écran fixes
  (22 % et 7 %), sans biais par matériau.
- Le culling par boîte teste les plans gauche/droite/bas/haut et le plan arrière de
  l'œil ; le clipping near/far reste fait par le rasterizer.
- Le batching ne fusionne que les dessins opaques strictement identiques ; les dessins
  alpha blend/mask et les matrices d'instance multiples ne sont pas fusionnés.
- Côté CPU, l'instanciation est développée en une commande par instance avant la passe
  de tuiles ; le gain vient du batching des soumissions, pas d'un chemin SIMD dédié.
- Sur GPU, les modèles importés ne sont pris en charge que par D3D11 (UV d'origine) ;
  les textures runtime et la terrain gardent le repli CPU. Les boucles d'instances
  Vulkan et Metal sont compilées mais n'ont pas été exécutées sur ce poste Windows.
- La cible 60 fps n'est pas atteinte sur ce matériel : 40 fps CPU en 640×360 et
  10 fps GPU intégré en 1080p pour 250k triangles. Les chiffres ci-dessus sont les
  mesures réelles sans arrondi favorable.
