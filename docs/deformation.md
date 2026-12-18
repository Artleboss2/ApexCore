# Poids et deformation (Renderbud 17/12/2026)

## Poids des corps

La masse des corps rigides est en kilogrammes (`BodyDesc::mass`, `Body::mass()`,
`PhysicsWorld::bodyMass`, `PhysicsWorld::setBodyMass`). L'impulsion du solveur
utilise l'inverse de la masse : un corps lourd bouge moins qu'un corps leger.

Constantes publiques (`include/apex/Renderbud.h`) :

| Constante | Valeur |
| --- | --- |
| `apex::physics::kMassCrateKg` | 10 kg (caisse en bois) |
| `apex::physics::kMassCarKg` | 1000 kg (voiture, une tonne) |
| `apex::physics::kMassCharacterKg` | 75 kg (personnage) |

Le `CharacterController` pousse les corps dynamiques selon le rapport de poids :
une caisse de 10 kg est poussee (environ 88 % du deplacement), une voiture de
1000 kg bloque le personnage (seuil : plus de 4 fois le poids du personnage).
Les caisses de `RenderbudShow` utilisent 10 kg.

## Systeme de deformation

`src/physics/deformation.h` et `deformation.cpp` exposent le modele :

- `evaluateImpact(impact, surface, config)` : regle pure et deterministe.
  - sous `scratchSpeed` (0.8 m/s) : aucune marque ;
  - energie = 0.5 * masse * vitesse^2, divisee par la durete de la surface ;
  - moins de `bumpEnergy` (8 J) : **rayure** (profondeur 0.002 m max) ;
  - entre `bumpEnergy` et `dentEnergy` (80 J) : **bosse** ;
  - au-dessus de `dentEnergy` : **bosse profonde / enfoncement** (5 cm max,
    plus la surface est dure, moins elle se deforme).
- `DeformationSystem` : stocke les marques par corps (64 max par defaut),
  accumule les degats (`damage(body)`) et peut etre branche sur le monde :
  `PhysicsWorld::setDeformation(&system)`. Chaque sous-pas du solveur lui envoie
  les contacts resolus ; les contacts au repos (environ g*dt) restent sous le
  seuil et ne marquent rien.
- `RenderbudShow` branche un `DeformationSystem` sur son monde physique et
  rend chaque marque visible : plaque sombre pour une rayure, plaque claire en
  relief pour une bosse, plaque tres sombre pour un enfoncement. Les marques
  posees sur une caisse suivent la caisse quand elle roule ou bascule ; celles
  du sol restent en place. Le demo de depart marque quelques caisses et le sol
  devant le heros, puis chaque choc physique reel ajoute ses propres marques
  (96 plaques visibles au maximum).

## Python

Le dossier `Renderbud/` a la racine (et dans le dossier d'installation Windows)
est un paquet Python sans dependance, jumeau du modele C++ :

```python
from Renderbud import deformation

mark = deformation.evaluate_impact(
    deformation.DeformationImpact(speed=1.4, mass=deformation.CRATE_MASS_KG),
    deformation.SurfaceMaterial(hardness=1.0),
)
print(mark.type, mark.depth)   # bump ...

system = deformation.DeformationSystem()
system.apply(1, deformation.DeformationImpact(speed=1.0, mass=deformation.CAR_MASS_KG))
print(system.marks(1)[0].type)  # dent
```

Les constantes `CRATE_MASS_KG`, `CAR_MASS_KG` et `CHARACTER_MASS_KG` suivent
celles du moteur.
