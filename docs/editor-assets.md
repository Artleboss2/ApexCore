# Panneau Asset de l'éditeur

Le panneau `Asset` est un onglet du dock bas de l'éditeur, à côté de `Console`,
`Code` et `Animation`. Il permet de parcourir les sources d'assets du projet,
de les cuire et de placer un modèle cuit dans la scène.

![Panneau Asset avec la crate cuite placee dans le viewport](editor-assets.png)

## Parcours et cuisson

- `Cooker::scanAssets` parcourt récursivement le dossier `assets/` du projet
  (`APEX_EDITOR_PROJECT`, par défaut `.`) et classe chaque source connue en
  `Model`, `Texture` ou `Audio`.
- Chaque ligne affiche le chemin relatif, le type et l'état : `cuit`,
  `obsolete` ou `non cuit`. L'état est comparé au manifeste, au hash de la
  source, aux dépendances et à la présence du produit dans `.apex-cache/`.
- `Rafraichir` relance le scan. `Cuire` cuit l'asset sélectionné. `Tout cuire`
  cuit le dossier complet. Les erreurs de cuisson sont affichées dans la ligne
  d'état en rouge et recopiées dans la console.
- Le scan et la cuisson ne tournent que sur action explicite : la boucle de
  l'éditeur ne fait aucune allocation et ne relit pas le disque par frame. Le
  panneau dessine la liste mise en cache avec des tampons sur la pile.

## Placement et remplacement

- `Placer` exige un modèle `.gltf` ou `.glb`. Si l'asset n'est pas cuit, il est
  cuit d'abord. La commande `PlaceAssetCommand` (« Placer un modele ») crée une
  entité avec `RenderComponent::assetPath` pointant vers le produit `.apxb`,
  la sélectionne et l'ajoute à l'historique. `Annuler` retire l'entité,
  `Retablir` la restaure avec son identifiant et sa référence.
- Dans l'inspecteur, le bouton `Remplacer par l'asset selectionne` applique le
  modèle sélectionné à l'entité active via `ReplaceAssetCommand`
  (« Remplacer asset »), également annulable et rétablissable.
- Les références sont limitées à `scene::kMaxAssetPath` (96 octets) et seuls
  les produits `.apxb` sont acceptés. Le moteur charge ensuite le modèle depuis
  `assetPath` comme un asset runtime.
- La sauvegarde de scène écrit `asset "chemin"` et le rechargement restitue la
  référence, y compris lors de la synchronisation vers `World`.

## API et tests

- `EditorCore` expose `openProject`, `refreshAssets`, `assetCount`, `asset`,
  `cookAsset`, `cookAllAssets`, `placeModelAsset`, `replaceNodeAsset`,
  `assetSourceDir`, `assetCacheDir`, `lastAssetError`, `lastAssetOk`,
  `lastCookedCount` et `lastFailedCount`.
- `ApexEditorCheck` couvre la disposition par défaut avec `PanelId::Asset`, le
  scan d'un projet temporaire (deux modèles et une texture invalide), la cuisson
  d'un fichier et du dossier, l'erreur de cuisson, le placement, l'annulation,
  le rétablissement, le remplacement, la sauvegarde texte avec `asset` et le
  rechargement de la scène et du monde.

## Limites

- La liste n'a pas de défilement : seules les premières lignes visibles sont
  dessinées.
- Le panneau ne crée pas de dossier `assets/` ni de projet ; il faut un projet
  existant avec un dossier `assets/`.
- Un asset en échec de cuisson peut laisser un produit de remplacement dans le
  cache (mode non strict du cooker) ; son état reste signalé comme non cuit.
- La capture `docs/editor-assets.png` a été produite hors écran avec
  `APEX_SHOT` sur un projet temporaire contenant la crate cuite et une scène
  référençant son `.apxb`.
