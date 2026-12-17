# Navigation déterministe (grille, navmesh simple, A*, agents)

Module `src/nav/navigation.h/.cpp` : navigation sans dépendance tierce, en C++20,
avec grille construite depuis les colliders statiques d'un `PhysicsWorld`,
composantes connexes exportées comme navmesh simple, A* déterministe sur tas
binaire avec lissage par ligne de vue, et agents à capacités fixes avec
séparation locale et évitement d'obstacles sur la grille.

Le monde physique expose deux lectures statiques sans allocation dans
`src/physics/physics_world.*` :

- `raycastStatic(origin, direction, maxDistance, hit, layerMask)` : raycast sur
  les corps `Static` vivants non trigger, dans l'ordre des identifiants ;
- `overlapStatic(shape, position, rotation, layerMask)` : test de chevauchement
  avec les mêmes colliders statiques.

## Grille de navigation

`NavGrid::build(world, NavGridConfig)` échantillonne chaque cellule :

1. un rayon vertical part de `topY` vers `origin.y` au centre XZ de la cellule ;
2. une cellule est bloquée s'il n'y a pas de sol, si la surface touchée est
   au-dessus de `maxSurfaceY` (navigation mono-niveau), ou si la normale est
   plus raide que `maxSlopeDegrees` ;
3. une capsule de clearance (`agentRadius`, hauteur `agentHeight - stepHeight`,
   base à `stepHeight` au-dessus du sol) est testée avec `overlapStatic` ; tout
   obstacle qui la touche bloque la cellule ;
4. les cellules praticables sont `Walkable` (sol plat) ou `Slope` (pente
   autorisée), avec hauteur et normale stockées.

La taille de cellule (`cellSize`), l'origine, les dimensions, la hauteur
d'agent, le rayon de clearance, la pente maximale et le masque de couches sont
configurables. Les cellules sont visitées en ordre ligne-major (`z` puis `x`).

Un déplacement entre cellules voisines utilise 8 directions dans un ordre fixe.
Les diagonales exigent que les deux cellules orthogonales adjacentes soient
praticables (pas de coupe de coin) et l'écart de hauteur est borné par
`maxClimb = max(stepHeight, cellSize * tan(maxSlope) + 0.05)`.

## Navmesh simple

`NavGrid::buildComponents()` parcourt les cellules praticables en ligne-major et
forme les composantes connexes avec le même voisinage 8 directions. Chaque
`NavMesh::Component` contient son identifiant, son nombre de cellules, ses
bornes AABB et l'offset de sa liste dans `NavMesh::cells()` (cellules groupées
par composante, en ordre ligne-major). Chaque cellule praticable stocke l'indice
de sa composante.

Ce navmesh est une décomposition en régions connexes, pas une triangulation
avec portails : il sert à valider la connectivité et à rejeter rapidement une
cible d'une autre composante.

## A* et lissage

`NavWorld::findPath(start, goal, outPoints, maxPoints, outCount)` :

- rejette une cellule de départ ou d'arrivée bloquée, hors grille, ou dans une
  autre composante ;
- exécute A* avec tas binaire indexé (clé `f`, puis indice de cellule pour les
  égalités), diminution de clé sans doublon, heuristique octile, coût diagonal
  `sqrt(2)` et multiplicateur `slopeCostMultiplier` sur les cellules `Slope` ;
- reconstruit le chemin de cellules brutes puis le lisse par line-of-sight
  glouton : depuis le point courant, il garde la cellule la plus lointaine
  joignable en ligne droite (DDA supercover, coins vérifiés, écart de hauteur
  borné) et termine par la cible exacte ;
- renvoie faux et `outCount = 0` si la cible est inatteignable ou si le chemin
  lissé dépasse `maxPoints`.

Les tableaux `gScore`, `fScore`, `cameFrom`, `rawPath`, `nodeState`, `heapPos`
et le tas sont préalloués à la taille de la grille. `findPath` n'alloue pas et
n'est pas réentrant (tampons internes partagés).

## Agents, requêtes et pas fixe

`NavWorld::build()` fixe les capacités :

- `maxAgents` : nombre maximum d'agents (`addAgent` renvoie
  `kInvalidNavAgent` au-delà) ;
- `maxPathPoints` : nombre maximum de points par chemin ;
- `maxPendingRequests` : taille de l'anneau FIFO des demandes de chemin ;
- `maxRequestsPerStep` : demandes traitées au plus par pas ;
- `separationIterations`, `separationWeight`, `neighborMargin`,
  `waypointTolerance`, `slopeCostMultiplier`.

`requestPath(agent, target)` place la demande dans l'anneau sans allouer et
marque l'agent en attente. `removeAgent` annule ses demandes en compactant
l'anneau via un tampon scratch préalloué. Chaque `step(dt)` :

1. traite jusqu'à `maxRequestsPerStep` demandes en FIFO ; le résultat
   (`lastRequestSucceeded`, `pathCount`, `pathIndex`) est stocké sur l'agent ;
2. calcule la vitesse préférée vers le prochain point du chemin ;
3. calcule la séparation locale par paires (vitesse répulsive dans
   `neighborMargin`, puis correction de position itérative pour empêcher le
   chevauchement) ;
4. déplace les agents avec `tryMove` : si la cellule visée est bloquée ou hors
   grille, il tente le glissement sur X puis sur Z, sinon il reste sur place
   (évitement d'obstacles local) ;
5. recalcule la vitesse finale bornée.

Toutes les boucles suivent l'ordre des slots/identifiants et l'ordre des
paires `(i, j)` : une exécution est déterministe, bit à bit, pour une même
configuration. `step`, `requestPath` et `findPath` n'allouent pas en régime
établi (compteur global `operator new` dans `ApexNavCheck`).

## Vérification

Commande :

```
cmake --build build --target ApexNavCheck -j 4
./build/ApexNavCheck.exe
```

Scénarios couverts : grille + composantes + deux îles inatteignables, pente
douce praticable et pente raide bloquée, couloir avec obstacle et contournement
lissé, cible bloquée/hors grille, file de demandes, capacité maximale d'agents,
suppression/compaction, agent qui atteint sa cible en évitant l'obstacle, zéro
allocation sur `requestPath` + `step`, 256 agents autour d'un obstacle sans
chevauchement, déterminisme bit à bit sur deux exécutions, temps de
construction et de requête.

Mesures et limites chiffrées : voir `baseline.txt` section 9.

## Limites

- Navigation mono-niveau : les surfaces au-dessus de `maxSurfaceY` sont
  bloquées ; pas d'escaliers multi-étages, saut, lien hors grille ni agents
  volants.
- Le navmesh est une liste de composantes connexes sans polygones, portails ni
  découpage fin ; une seule couche de cellules.
- La clearance est testée au centre de chaque cellule avec une capsule ; un
  collider plus fin que la maille peut être manqué si `cellSize` et
  `agentRadius` sont mal dimensionnés. Les colliders `Mesh` statiques sont
  testés par AABB pour le chevauchement de clearance.
- Les obstacles dynamiques ne modifient pas la grille après construction ; seul
  le mouvement local reste borné aux cellules praticables.
- La séparation agent-agent est en O(N²) par itération ; `maxAgents` et
  `separationIterations` doivent être dimensionnés en conséquence.
- Les requêtes et `findPath` partagent les mêmes tampons A* : pas d'appel
  concurrent depuis plusieurs threads.
- Un chemin lissé plus long que `maxPathPoints` échoue ; une demande traitée
  écrase le chemin précédent de l'agent.
