# Animation squelettique et machine à états dans l'éditeur

Le panneau `Animation` a maintenant trois modes : `Noeuds` (clips de
transformation historiques), `Squelette` (rig, os, pistes et clés) et `Etats`
(machine à états simple). Le rig est importé depuis un modèle glTF cuit
(`.apxb`) via la bibliothèque d'animation existante (`importGltfAnimation`,
`Skeleton`, `AnimationClip`, `StateMachine`).

![Panneau Animation en mode Squelette avec le rig animé dans le viewport](editor-rig.png)

## Format `.apexrig`

Le format texte versionné `apexrig 1` est défini dans
`src/animation/rig_asset.h/.cpp` :

```text
apexrig 1
skeleton "rig"
joint 0 "Root" parent -1
bind 0 1 0 0 0 0 1 1 1 1
ibm 1 0 0 0 0 1 0 0 0 0 1 0 0 0 0 1
clip "Walk" duration 1 loop 1
track 1 rot linear 5
key 0 0 0 0 1
event 0.25 "footstep"
state "Idle" clip 0 loop 1 speed 1
transition 0 1 duration 0.2 exit 0 0 trigger "walk"
initial 0
```

- `joint`, `bind` et `ibm` décrivent le squelette, la pose de liaison et les
  matrices inverses.
- `clip`, `track`, `key` et `event` décrivent les clips, les pistes
  position/rotation/échelle (linéaire, pas à pas ou spline cubique) et les
  événements.
- `state`, `transition` et `initial` décrivent la machine à états : clip
  associé, boucle, vitesse, source (`any` accepté), destination, durée de
  fondu, sortie temporelle et déclencheur.
- `saveRigAsset` / `loadRigAsset` écrivent et relisent le fichier ;
  `buildRigFromImported` construit un rig depuis `ImportedAnimation` avec un
  état par clip et une transition `0 -> 1` déclenchée par `walk` quand deux
  clips existent.
- `EditorCore::importRigForNode` charge le modèle cuit référencé par l'entité,
  importe son skin et ses clips, puis crée une commande annulable
  (`Importer rig`).

## Panneau Animation

### Mode Squelette

- Onglets de clips (`Idle`, `Walk`, ...), liste des os, pistes `Pos`, `Rot`,
  `Scale` et liste des clés avec temps et valeurs.
- `Play`/`Pause`, `Loop`, `+Cle`, `-Cle`, `T-`/`T+` pour déplacer la clé,
  `Comp` pour choisir la composante, `V-`/`V+` pour modifier sa valeur,
  `+Piste`/`-Piste`, `Rig` pour réimporter le rig.
- La timeline permet de lire, mettre en pause et gratter le temps ; les clés
  de la piste sélectionnée y sont marquées.
- L'aperçu dessine le squelette animé (os et articulations) dans le viewport,
  avec l'os sélectionné en jaune. La pose est calculée dans une copie privée :
  l'aperçu ne modifie pas la scène, ne la salit pas, et `Stop`/la fin de
  l'aperçu laisse la pose d'édition intacte.

### Mode Etats

- Liste des états (nom et clip associé) et des transitions (`from -> to`,
  durée de fondu, déclencheur).
- `+Etat`, `-Etat`, `Initial`, `Clip-`/`Clip+`, `Loop`, `Spd-`/`Spd+` pour
  éditer l'état sélectionné.
- `+Trans`, `-Trans`, `From-`/`From+` (dont `any`), `To-`/`To+`,
  `Dur-`/`Dur+` et le champ `Trigger` pour éditer la transition.
- `Machine` démarre l'aperçu de la machine à états, `Trigger` envoie le
  déclencheur de la transition sélectionnée et `Play`/`Pause` contrôle la
  lecture. L'état courant, la transition en cours et sa progression sont
  affichés.

## Commandes et sauvegarde

- Toutes les éditions de rig passent par `RigNodeCommand` : valeur de clé,
  déplacement, ajout, suppression, piste, boucle, état, transition, état
  initial et import. Chaque action est annulable et rétablissable.
- `EditorCore::saveSceneFile` écrit le rig et la machine à états dans un
  fichier sidecar `<scene>.rig` (`apexrigscene 1`, un bloc par entité) ;
  `loadSceneFile` et le rechargement de scène le relisent et le rattachent à
  l'entité par son nom. `saveNodeRig` / `loadNodeRig` permettent aussi
  d'exporter et d'importer un `.apexrig` autonome.
- `ApexEditorCheck` couvre l'import du personnage cuit, le format avec
  événement et transition, l'édition d'une clé, le déplacement, l'ajout et la
  suppression avec undo/redo, les états et transitions, l'aperçu de clip et de
  machine (transition comprise), la sauvegarde/rechargement de la scène avec
  sidecar et le fichier `.apexrig`.

## Limites

- L'aperçu du viewport dessine le squelette en surimpression ; le maillage
  importé reste affiché dans sa pose de liaison par le moteur, sans skinning
  temps réel dans l'éditeur.
- La machine à états reste simple : un clip par état, transitions par
  déclencheur ou sortie temporelle, pas de conditions composées.
- Le sidecar `<scene>.rig` rattache les rigs par nom d'entité ; deux entités
  du même nom partagent le premier rig trouvé.
- Les chemins de modèles cuits sont résolus depuis le répertoire courant,
  comme pour le reste de l'éditeur.
- La capture `docs/editor-rig.png` a été produite hors écran avec `APEX_SHOT`,
  `APEX_EDITOR_IMPORT_RIG=1`, `APEX_EDITOR_ANIM_MODE=skeleton` et
  `APEX_EDITOR_RIG_PREVIEW=1` sur `assets/runtime_character.apxb`.
