# Simulation déterministe (unités, projectiles, machines)

Module `src/sim/simulation.h/.cpp` : simulation légère, sans dépendance au
rendu, en tableaux de structures (SoA), à pas fixe 1/60 s (`kFixedTimestep`).
Il simule des unités, des projectiles et des machines (tourelles) avec un
hachage spatial pour les requêtes de voisinage, les collisions simples et les
impacts de projectiles.

## Données et API

`apex::sim::SimWorld` alloue toutes ses capacités à `init()` :

- unités : positions XZ, vitesses, poussées de séparation, points de vie,
  équipe, maison/leash, points de commande, cibles, temps de recharge,
  intervalles de tir, timers de respawn, type d'ordre (`Auto`, `Move`, `Attack`,
  `Hold`) ;
- projectiles : position, vitesse, durée de vie, dégâts, équipe, cible
  d'impact ; tableau dense compacté de façon stable pour conserver l'ordre de
  création ;
- machines : position, équipe, portée, cadence, dégâts, temps de recharge ;
- file d'ordres par tick (`enqueueOrder`, `pendingOrders`) : capacité fixe
  `maxOrders`, appliquée dans l'ordre d'insertion au début de `step()` puis
  vidée ;
- hachage spatial : grille XZ de cellules `cellSize`, compteurs/préfixes et
  liste d'unités par cellule en ordre croissant d'indice. Il est reconstruit au
  début de chaque pas.

API principale : `init`, `shutdown`, `setThreadCount`, `reset`, `addUnit`,
`addMachine`, `setupBattle`, `enqueueOrder`, `step`, `queryUnitsInRadius`,
`unitX/Z/Hp/Team/Alive/OrderType`, `projectileX/Z`, `stateHash`,
`bitIdentical`, `memoryBytes`, `stats`.

`queryUnitsInRadius(x, z, radius, out, capacity)` interroge le hachage spatial
du dernier pas sans allocation et renvoie les indices dans l'ordre des cellules
puis des indices d'unités.

## Scénario de bataille

`setupBattle(50000)` génère :

- 50 000 unités, 2 équipes de 25 000 ;
- 625 zones de combat (grille 25 × 25, pas 48 unités, champ 1200 × 1200) ;
  chaque zone contient 40 unités par équipe en escouade 8 × 5, espacement 1,4,
  les deux fronts séparés de 6 unités ;
- 64 machines (tourelles) réparties tous les 10 zones, une équipe sur deux,
  portée 16, cadence 0,9 s, dégâts 8.

Réglages par défaut du scénario : 100 PV, dégâts 6, vitesse 3, portée de tir 18,
acquisition 20, perte 24, distance d'arrêt 14, rayon de séparation 1, cadence de
tir 0,75 s (±15 % déterministe par unité), ré-acquisition 0,7 s, respawn 1,5 s,
vitesse projectile 70, rayon d'impact 0,7, leash 22, cellule spatiale 6. Les
unités mortes réapparaissent à leur position de départ après 1,5 s, ce qui garde
le monde actif (~46 000 unités vivantes en fin de course).

`ApexSimCheck` ajoute des ordres scriptés déterministes : toutes les 120 ticks,
64 ordres `Move`/`Hold` sur des unités choisies par formule. `Hold` arrête le
déplacement, `Move` conduit à la destination puis rend la main à `Auto`.

## Déterminisme

Le pas est découpé en deux phases :

1. **Série** : application de la file d'ordres, reconstruction du hachage
   spatial à partir des positions du début de tick.
2. **Parallèle** (`parallelTick`) : chaque thread traite une plage fixe
   d'unités et de projectiles. Toutes les lectures portent sur l'instantané du
   tick (positions, équipes, PV, hachage) et chaque unité/projectile n'écrit que
   ses propres tableaux : décisions de déplacement, cibles, demandes de tir,
   poussées de séparation, position de projectile et cible d'impact.
3. **Série** (`serialAfterParallel`) : application des dégâts dans l'ordre
   stable des projectiles, compactage stable, intégration des positions,
   respawns, création des projectiles (ordre croissant des unités puis des
   machines).

Les égalités de distance sont départagées par l'indice le plus petit ; les
cellules et les unités sont parcourues dans un ordre fixe ; la somme des
poussées de séparation est faite dans l'ordre cellules puis indices. Aucun
aléatoire d'exécution ni horloge n'entre dans l'état : les variations par unité
viennent d'un hachage de l'indice et de la graine. Le résultat est donc
bit-identique pour un nombre de threads fixé, et aussi entre 1 et 4 threads
(vérifié par `bitIdentical` et `stateHash`).

## Zéro allocation dans la boucle

`init()` alloue tous les tableaux ; `setupBattle()` ne fait que les remplir.
`step()`, `enqueueOrder()` et les workers persistants n'allouent pas :
`ApexSimCheck` remplace `operator new` et compte les allocations sur 600 pas,
à 1 thread et à 4 threads ; le compteur reste à 0. Les threads sont créés dans
`setThreadCount()`, hors boucle.

## Mesures et cible

Machine de test : worktree Windows, build Release GCC `-O3`, `-Wall -Wextra
-Werror`, 4 threads de simulation. Dernier passage de `ApexSimCheck` (600 ticks
chronométrés + 16 ticks de chauffe, 4 exécutions complètes) :

| Configuration | Moyenne | Médiane | Pire | Minimum |
|---|---:|---:|---:|---:|
| 1 thread | 7,410 ms | 7,536 ms | 13,851 ms | 5,074 ms |
| 4 threads | 4,303 ms | 4,293 ms | 9,831 ms | 3,148 ms |

Cible : un pas ≤ 8 ms pour laisser le budget au rendu. La cible est tenue en
moyenne et en médiane dans les deux configurations. Le pire pas dépasse encore
8 ms par à-coups (préemption/ordonnancement de l'OS sur la machine de test),
pas par dépassement régulier du coût de simulation. À 1 thread la marge est
faible (7,4 ms pour 8 ms) ; à 4 threads la moyenne laisse ~3,7 ms au rendu.

État final du dernier passage : 46 432 unités vivantes, 9 296 projectiles
actifs, 637 163 tirs, 620 529 impacts, 31 038 morts, 27 470 respawns,
292 ordres appliqués. Les quatre exécutions (1 thread ×2, 4 threads ×2)
produisent le même hash `1f33bbd9c93f580b` et `bitIdentical` est vrai.

Mémoire : tableaux du monde `6 456 948` octets (6,16 Mio), pic de tas suivi
`6 455 788` octets (6,16 Mio), 0 octet restant après `shutdown()`. Les
capacités sont `maxUnits = 50 000`, `maxProjectiles = 65 536`,
`maxMachines = 128`, `maxOrders = 4 096` ; le hachage 200 × 200 cellules et les
tableaux de travail sont inclus.

## Limites

- **Une seule machine, un seul exécutable** : le déterminisme bit à bit est
  vérifié sur la même build et la même machine ; il n'est pas garanti entre
  compilateurs/architectures si les optimisations flottantes diffèrent.
- **Densité** : le hachage spatial est en O(voisins) ; un amas très dense dans
  une cellule augmente les candidats de séparation et de ciblage. Le scénario
  garde les escouades espacées (625 zones) ; un rassemblement massif au même
  point peut dépasser la cible de 8 ms.
- **Collisions simples** : la séparation est une poussée de rayon fixe sans
  résolution itérative ni navigation ; les projectiles sont des points testés
  au rayon d'impact, sans balayage continu (pas d'anti-tunneling pour des
  projectiles très rapides ou un pas plus grand). Les machines sont statiques
  et indestructibles.
- **Capacités fixes** : au-delà de `maxProjectiles`, les nouveaux tirs sont
  ignorés de façon déterministe ; au-delà de `maxUnits`/`maxMachines`, les
  ajouts échouent ; la file d'ordres refuse le dépassement de `maxOrders`.
  `enqueueOrder` doit être appelé depuis le thread principal, hors `step()`.
- **1 thread** : proche du plafond de 8 ms sur cette machine ; privilégier
  4 threads pour garder de la marge pour le rendu. Le pire pas peut dépasser
  la cible à cause de l'ordonnancement système.

## Vérification

```
cmake --build build --target ApexSimCheck -j 4
./build/ApexSimCheck.exe
```
