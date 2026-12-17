# Streaming par cellules

Le monde résident reste limité par `World::kMaxEntities` (16 384 entités) et une
seule arène physique. `StreamingWorld` (`src/scene/streaming.h/.cpp`) charge et
décharge des cellules autour de la caméra pour traverser des mondes beaucoup plus
grands sans garder toutes les entités en mémoire.

## Cellule et formats

Une cellule appartient à une grille 2D XZ et couvre `cellSize` unités dans chaque
direction (`coord = floor(position / cellSize)`). Elle contient au plus
`StreamingConfig::maxCellEntities` entités (plafonné par `World::kMaxEntities`),
un nom de 64 octets et au plus `kMaxCellDependencies` (16) dépendances d'assets
de moins de `kMaxAssetPath` (96) octets chacune.

Deux formats sont lus par `scene::loadCell`, avec le même corps que la scène v2 :

- **Texte** `cell_<x>_<z>.apexcell` :
  `cell "<nom>" grid <gx> <gz> bounds <minX> <minZ> <maxX> <maxZ>`, puis zéro ou
  plusieurs lignes `depends "<chemin>"`, puis le corps de scène v2
  (`scene "<nom>" version 2` et ses entités).
- **Binaire** `cell_<x>_<z>.apexb` : magie `APXC`, `u32` version 1, nom 64 octets,
  `i32 gridX`, `i32 gridZ`, `f32 bounds[4]`, `u32 depCount`, dépendances
  (`u32 longueur` + octets), `u32 sceneBytes`, puis la scène v2 binaire `APXS`.

Les API sont `saveCellText`, `saveCellBinary`, `loadCellText`, `loadCellBinary`
et `loadCell` (dispatch par la magie `APXC`). Le corps v2 est exactement celui de
`saveSceneText` / `saveSceneBinary`, donc les composants, hiérarchies et
limites de scène existants s'appliquent tels quels.

Le chargeur de `StreamingWorld` essaie `cell_<x>_<z>.apexcell` puis
`cell_<x>_<z>.apexb` sous `cellRoot` et vérifie que les coordonnées de grille du
fichier correspondent au nom demandé.

## Dépendances d'assets

Chaque cellule déclare des chemins de dépendances. Sur le thread de chargement :

- une source (`.png`, `.tga`, `.qoi`, `.wav`, `.gltf`, `.glb`) est cuite par
  `assets::Cooker` depuis `assetSourceRoot` vers `cookCacheDir`, puis relue ;
- un asset déjà cuit (ou toute autre extension) est lu sous `assetRoot`
  (`cellRoot` par défaut) ;
- le résultat (octets et hash) est mémorisé dans un cache local au chargeur.

Le thread principal possède une table fixe de 64 handles
(`StreamingAssetHandle` = index + génération) avec comptage de références,
`loadCount`, `reloadCount`, taille et hash. Une dépendance est acquise quand la
cellule est complètement appliquée et libérée quand elle est déchargée ou
rechargée. `acquireAsset` / `releaseAsset` permettent de prendre une référence
externe ; un handle libéré est invalidé par sa génération.

## Thread de chargement et passation

- `StreamingWorld::update(camera)` calcule les cellules dans `loadRadius` ; les
  cellules sorties au-delà de `unloadRadius` sont déchargées (hystérésis si
  `unloadRadius > loadRadius`).
- Les requêtes passent par un anneau SPSC sans verrou (`maxRequests`), le thread
  de chargement lit, cuit et parse les cellules dans son propre monde/arène de
  travail, puis dépose un payload dans un second anneau SPSC
  (`maxCompletions`). Le thread principal ne bloque jamais sur le disque.
- Le thread principal accepte les payloads prêts, puis applique au plus
  `budgetEntitiesPerFrame` entités par frame, dans l'ordre déterministe des
  cellules `(gridZ, gridX)` puis de l'ordre local des entités. Une cellule peut
  donc être appliquée partiellement sur plusieurs frames.
- Quand l'ensemble résident change (cellule ajoutée, retirée, rechargée ou
  partiellement appliquée), `rebuildWorld()` reconstruit le `World` résident
  depuis les cellules triées : les slots et les parents sont identiques quel que
  soit l'ordre d'arrivée des payloads.
- La capacité résidente est `maxResidentEntities`, plafonnée par
  `World::kMaxEntities`. Si le rayon demande plus d'entités que la capacité, les
  premières cellules triées remplissent le plafond et les autres restent en
  attente ou partielles ; elles ne dépassent jamais le plafond. Le déplacement
  de la caméra libère les cellules sorties et débloque les suivantes.
- `waitUntilIdle(camera, maxFrames)` est un utilitaire de test/outil : il appelle
  `update` jusqu'à ce que la file et les applications en cours soient vides.

## Chemin stable sans allocation

En régime stable (aucune cellule ne change, aucun payload en attente),
`update` n'alloue rien : anneaux, table d'états, table d'assets, scratch de tri
et table de parents sont préalloués à `init`. Les payloads et leurs vecteurs ne
sont alloués que sur le thread de chargement et libérés lors du déchargement ;
`rebuildWorld()` n'alloue pas non plus (il réutilise l'arène du monde résident
et les scratchs). Le coût d'une frame stable est donc un parcours de la grille et
des états, sans heap.

Attention : une frame où le monde résident change reste sans allocation heap,
mais `rebuildWorld()` recopie les entités résidentes ; son coût est
proportionnel au nombre d'entités résidentes (pas seulement au budget). Le budget
borne le nombre de nouvelles entités appliquées, pas la reconstruction.

## Limites et disque lent

- **Taille de cellule** : `maxCellEntities` (1024 dans `ApexStreamCheck`) borne
  le monde de travail du chargeur et la taille d'un payload ; une cellule plus
  grande est refusée (`failedLoads`, erreur). `maxCellEntities` ne peut pas
  dépasser `World::kMaxEntities`.
- **Budget** : `budgetEntitiesPerFrame` (256 dans `ApexStreamCheck`) borne les
  entités ajoutées par frame ; une cellule de 1024 entités demande donc au moins
  4 frames pour être complète. Un budget trop petit retarde l'affichage des
  cellules mais ne change jamais l'ordre final.
- **Capacité résidente** : `maxResidentEntities` est plafonné à
  `World::kMaxEntities`. Si le rayon couvre plus que ce plafond, les cellules en
  excédent restent partielles/en attente ; elles peuvent être déchargées avant
  d'avoir été complètes si la caméra repart. Préférer un rayon qui tient dans la
  capacité (par exemple 9 cellules de 1024 entités = 9 216 < 16 384).
- **Cellules suivies** : `maxTrackedCells` borne les états actifs
  (chargement, chargées, manquantes). Au-delà, `skippedCells` est incrémenté et
  la cellule est retentée aux frames suivantes ; les files `maxRequests` et
  `maxCompletions` sont des anneaux bornés (le chargeur attend si la sortie est
  pleine).
- **Disque lent** : le thread principal n'attend jamais le disque. Une cellule
  en cours reste vide (ou partielle) et les cellules déjà résidentes continuent
  d'être rendues ; la caméra peut traverser une zone dont les cellules ne sont
  pas encore prêtes. Un fichier absent est marqué `missing` (pas de nouvelle
  requête tant que la cellule reste suivie) ; une erreur de parse ou de
  dépendance incrémente `failedLoads` et renseigne `lastError`. Un rechargement
  en échec conserve l'ancien contenu résident. `requestReload` et `requestCell`
  permettent de relancer explicitement une cellule.
- **Rechargement** : `requestReload(coord)` relit le fichier de façon
  asynchrone ; l'ancien payload et ses références d'assets sont libérés quand le
  nouveau payload est accepté, puis la nouvelle version est appliquée sous
  budget.
- **Assets** : 64 handles distincts maximum dans une `StreamingWorld` ; les
  dépendances d'une cellule sont limitées à 16 et les chemins à 96 octets.

## Vérification

`ApexStreamCheck` génère 128 cellules (16 × 8, 1024 entités chacune, une
cellule texte et 127 binaires) soit 131 072 entités, déplace la caméra en
serpentin sur les 128 centres, compare l'état résident (slots, noms, transforms,
parents, composants) à un chargement synchrone de référence à chaque point,
vérifie le plafond résident, le budget, le rechargement et les refcounts
d'assets, le round-trip texte/binaire d'une cellule, le pic mémoire, le temps de
chargement et l'absence d'allocation sur 120 frames stables. Un second essai
avec deux budgets différents vérifie l'indépendance à l'ordre d'arrivée.

Commandes :

```
cmake --build build --target ApexStreamCheck ApexSceneV2Check -j 4
./build/ApexStreamCheck.exe
./build/ApexSceneV2Check.exe
```
