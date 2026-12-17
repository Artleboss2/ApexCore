# Terrain heightmap

Le terrain est une grille de hauteurs flottantes avec des poids de couches, un
maillage par chunks à trois niveaux de détail, un collider heightfield et des
outils de sculpture et de peinture dans l'éditeur.

![Terrain heightmap rendu par le rasteriseur CPU](terrain.png)

## Données et maillage

- `terrain::TerrainDesc` : `size`, `resolution` (2 à 65), `origin`, `layerCount`
  (1 à 4), `material` (`Renderer::TextureId`) et hauteur de base.
- `terrain::Terrain` stocke `heights` (`resolution * resolution` floats),
  `layers` (`resolution * resolution * layerCount` octets, poids 0..255) et un
  numéro de version incrémenté à chaque modification.
- `heightAt(x, z)` interpole bilinéairement les hauteurs aux nœuds ;
  `normalAt(x, z)` calcule la normale par différences finies ; `layerAt(x, z, l)`
  interpole un poids de couche.
- `buildMesh()` génère une fois des chunks de 16 cellules. Chaque chunk possède
  trois plages de maillage (LOD 0, 1, 2) avec positions, normales, UV
  (`worldX * 0.25`, `worldZ * 0.25`), tangentes et indices. Les indices sont
  locaux à la plage du chunk.
- `updateLod(cameraPosition, hysteresis)` choisit le LOD par distance
  horizontale au centre du chunk : seuils 24 m et 56 m, hystérésis 4 m. Le LOD
  ne change qu'après franchissement du seuil plus ou moins l'hystérésis. Cette
  mise à jour ne fait aucune allocation et ne reconstruit pas le maillage.

## Collider heightfield

- `physics::ShapeType::Heightfield` et `Shape::heightfield(resolution, size,
  heights)` décrivent une grille centrée sur le corps statique.
- `Shape::heightAtLocal` et `Shape::heightNormalLocal` interpolent la surface.
- `PhysicsWorld::heightAt(x, z, height, normal, body)` renvoie la surface la plus
  haute parmi les heightfields statiques.
- `RaycastHit` / `raycastStatic` utilisent le même test de rayon par pas avec
  raffinement par dichotomie.
- Le contact simple échantillonne la hauteur sous une sphère, une boîte ou une
  capsule et génère une normale issue du gradient ; le contrôleur de personnage
  et les requêtes `overlap` traitent aussi le heightfield.

## Sauvegarde de scène

Le format texte accepte un bloc `terrain` placé avant les entités :

```
terrain size 24 resolution 17 origin 2 -1 3 material asphalt layers 2
terrain heights <debut> <nombre> <valeurs...>
terrain layer <couche> <debut> <nombre> <poids...>
```

Les hauteurs et les poids sont écrits par paquets de 16 valeurs pour rester
sous la limite de jetons par ligne. Le format binaire `.apxs` ajoute un bloc
terminal `TERR` après l'extension `ASET` ; les anciens lecteurs ignorent les
octets finaux. La référence de matériau est l'identifiant de texture
(`white`, `checker`, `brick`, `grass`, `asphalt`, `metal`, `target`, `wood`).
Le terrain est unique par scène et conservé dans `apex::World`.

## Édition dans l'éditeur

- Le bouton `Terrain` de la barre d'outils crée un terrain par défaut (33x33,
  64 m) ou sélectionne le terrain existant.
- L'inspecteur terrain propose `Monter`, `Baisser`, `Lisser` et `Peindre`, les
  réglages de rayon et de force, le choix de couche de peinture et le matériau.
- Un clic dans le viewport lance un rayon depuis la caméra et applique l'outil
  au point d'impact.
- Chaque création, sculpture, peinture ou changement de matériau passe par
  `TerrainCommand` (avant/après complets) : annuler et rétablir restaurent les
  hauteurs, les couches et le matériau exacts.
- `EditorScene::syncToWorld` et `loadFromWorld` transportent le terrain, donc
  les fichiers de scène l'enregistrent et le rechargent.

## Vérification

- `ApexTerrainCheck` couvre la génération, les hauteurs aux nœuds, les normales,
  les chunks et leurs trois LOD, l'hystérésis, la sculpture/peinture, le
  raycast terrain et physique, le contact d'une sphère dynamique, l'aller-retour
  texte et binaire et une capture CPU dans `docs/terrain.bmp`.
- `ApexEditorCheck` couvre la création, la sélection, les commandes de
  sculpture/peinture/matériau, l'annulation/rétablissement et l'aller-retour de
  scène du terrain.

## Limites

- Un seul terrain par scène, résolution maximale 65 (16 chunks de 16 cellules).
- Le contact heightfield est simple : échantillonnage sous le centre du corps,
  sans maillage de triangles ni pentes latérales détaillées.
- Le rendu utilise une seule texture de matériau ; les poids de couches sont
  stockés, éditables et sauvegardés, mais le mélange multi-textures n'est pas
  encore appliqué par le rasteriseur.
- Le rendu du terrain force le chemin rasteriseur CPU, comme les assets runtime
  avec textures dédiées ; la mise en tampon GPU du maillage terrain n'est pas
  faite.
- L'édition dans l'éditeur applique un pinceau par clic, sans glisser continu.
