# PLAN — Transformer ApexCore en moteur professionnel

**Version du document :** 1.0
**Date :** 15 décembre 2026
**Auteur :** Artleboss2, avec l'assistance de Buffy
**Portée :** renderer CPU, moteur de jeu, éditeur, outils, plateformes, qualité, écosystème
**Horizon :** 18 mois, découpé en cinq phases
**But :** faire d'ApexCore un moteur que l'on peut utiliser en production pour des jeux stylisés, 2D et 3D, sur du matériel sans GPU récent, sans dépendance tierce, avec une qualité d'ingénierie comparable à celle des moteurs professionnels.

---

## Table des matières

1. Résumé exécutif et règles non négociables
2. État de l'art et analyse concurrentielle
3. Diagnostic actuel d'ApexCore
4. Vision produit, personas et indicateurs
5. Architecture cible
6. Renderer CPU professionnel
7. Backends GPU natifs
8. Scène, ECS et contenu
9. Pipeline d'assets et outils
10. Simulation, animation, audio, UI et scripting
11. Éditeur professionnel et expérience développeur
12. Qualité, tests et ingénierie
13. Feuille de route par phases
14. Prompt Pack : les prompts à donner à l'agent
15. Cap AAA : constat, jalons et prompts 31–44
16. Bibliographie et sources

---

## 1. Résumé exécutif et règles non négociables

ApexCore est aujourd'hui un moteur de jeu et un renderer écrits entièrement à la main, en C++20, sans aucune dépendance tierce. Le renderer est un rasteriseur logiciel qui écrit directement dans la mémoire de la fenêtre. Le dépôt contient une bibliothèque statique (`apexcore`), une démo, trois jeux complets (plateforme 2D, aim trainer 3D à la première personne, conduite 3D), un éditeur de scène et de code, deux outils de vérification sans fenêtre, un installeur Windows fait maison et un workflow d'empaquetage Linux/macOS. Le code source fait environ 9 900 lignes réparties sur 45 fichiers, pour une bibliothèque de 3,2 Mo par programme et une arène mémoire de 4 Mio allouée une seule fois.

Le projet a une identité rare et défendable : **le moteur le plus léger, le plus prévisible et le plus portable pour les scènes stylisées**, sans OpenGL, sans Direct3D, sans Vulkan, sans shader, sans runtime, sans fichier d'asset à télécharger. Il tourne sur un vieux portable dont le pilote graphique s'arrête à OpenGL 4.4. Cette contrainte n'est pas une limite honteuse : c'est le produit. Elle impose une discipline (pas d'allocation par frame, pas de compilation de shader au lancement, pas de dépendance qui casse sur une machine ancienne) qui intéresse les développeurs de jeux rétro, les studios indépendants, l'enseignement, l'embarqué, les bornes d'exposition et les machines industrielles.

Mais « léger » ne suffit pas pour être professionnel. Un moteur professionnel se juge sur sept critères :

1. **La stabilité.** Il ne plante pas, ne fuit pas, ne perd pas de données, et une régression est détectée avant la sortie.
2. **La qualité d'image.** Les textures ne scintillent pas, les arêtes ne crèvent pas, les ombres existent, la lumière est cohérente, la couleur est juste.
3. **La performance prévisible.** Un budget de frame est respecté, mesuré, documenté, et les performances ne dépendent pas d'un pilote.
4. **La portabilité réelle.** Windows, Linux et macOS ouvrent une fenêtre, pas seulement un buffer hors écran.
5. **L'outillage.** Un éditeur, un pipeline d'assets, un profileur, un débogueur, une CLI, des templates de projet.
6. **La documentation et le support.** Une API stable, des tutoriels, des exemples, un guide de migration, un canal de retour.
7. **La communauté et la distribution.** Des releases reproductibles, des paquets signés, une licence claire, des contributions acceptées.

Le plan qui suit transforme ApexCore sur ces sept axes sans renier ses trois règles fondatrices :

- **Zéro dépendance tierce au runtime.** Aucune bibliothèque externe n'est liée dans les binaires. On utilise uniquement les API du système (Win32, X11, Wayland, Cocoa, WASAPI, ALSA, CoreAudio, D3D11, Vulkan, Metal). Les outils de développement peuvent être optionnels et hors du dépôt, mais le moteur ne les exige jamais.
- **Le CPU est le mode par défaut, pas un mode de secours.** Le rasteriseur logiciel reste complet et testé. Le GPU est une accélération optionnelle, avec parité visuelle vérifiée.
- **Tout est prévisible.** Une arène allouée au démarrage, zéro allocation par frame, pas de shader compilé au lancement, pas de garbage collector, simulation à pas fixe, rendu déterministe à nombre de threads donné.

### Ce que « professionnel » veut dire concrètement

À la fin de ce plan, ApexCore doit pouvoir affirmer, avec des preuves mesurées :

- 60 images par seconde à 1280×720 sur le portable de référence (i5-5300U, 4 cœurs, Intel HD 5500) avec 50 000 triangles, 32 lumières et des ombres, en mode CPU.
- Un démarrage en moins de 100 ms, une mémoire privée inférieure à 32 Mo pour une scène de jeu typique, un binaire inférieur à 6 Mo.
- Une fenêtre native sur Windows, Linux (X11 et Wayland) et macOS (Cocoa), avec clavier, souris, manette, audio et presse-papiers.
- Un éditeur qui ouvre un projet, édite une scène, lance le jeu, profile une frame, importe un modèle glTF et une texture PNG, et exporte un paquet autonome.
- Une suite de tests qui couvre le rasteriseur par images de référence, le parseur de scène par fuzzing, la physique par scénarios déterministes, l'API par tests de contrat, et la performance par benchmarks comparés.
- Une release signée par plateforme, un journal de changements, une politique de version sémantique et un guide de contribution.

### Les cinq décisions structurantes

1. **Garder le zéro-dépendance comme marque, pas comme dogme.** On n'ajoute pas de bibliothèque au runtime. On peut ajouter des outils de développement optionnels (par exemple un compilateur de shaders hors ligne) tant qu'ils ne sont pas nécessaires pour compiler ou exécuter le moteur.
2. **Séparer le renderer du moteur.** Le renderer devient un module avec une API stable, un format de commandes versionné et des backends interchangeables. Le moteur ne connaît ni le CPU ni le GPU.
3. **Passer d'une liste plate d'entités à une scène hiérarchique.** On garde la structure de tableaux (SoA) pour la performance, mais on ajoute une hiérarchie, des composants, des prefabs et un format de scène versionné.
4. **Construire l'outillage avant les fonctionnalités spectaculaires.** Un moteur sans éditeur, sans profileur et sans tests n'est pas professionnel, même s'il rend de belles images.
5. **Mesurer chaque promesse.** Aucune affirmation de performance ou de qualité ne va dans la documentation sans une commande reproductible et un résultat daté.

### Comment utiliser ce document

Ce document est un plan d'exécution, pas un manifeste. Chaque section décrit un état cible, les fichiers concernés, les tâches, les critères d'acceptation et les risques. La section 14 contient des prompts prêts à être donnés à un agent de codage (ou à un développeur) pour exécuter chaque chantier. Les prompts sont volontairement autosuffisants : ils rappellent le contexte, les contraintes, les fichiers à modifier, les tests à écrire et la définition de « terminé ». Un prompt ne doit jamais être exécuté sans avoir lu la section correspondante du plan.

La règle de progression est simple : **on ne passe pas à la phase suivante tant que les critères de sortie de la phase courante ne sont pas tous verts.** Une phase peut être découpée en lots plus petits, mais un lot ne se termine que par un build propre, des tests verts, une capture vérifiée et une mise à jour de la documentation.

---

## 2. État de l'art et analyse concurrentielle

### 2.1 Les moteurs généralistes

**Godot** est le concurrent open source le plus proche par l'esprit. Son architecture de rendu documente trois méthodes : Forward+ (éclairage groupé par clusters, adapté au desktop), Mobile (éclairage par sommet et par pixel, plus économe) et Compatibility (OpenGL). Godot utilise des shadow maps avec PCF et, en Forward+, des ombres douces PCSS, des cascades directionnelles, du depth of field, du SSAO, du SSR et un pipeline de post-traitement complet. Son éditeur est intégré, son langage GDScript est accessible, et son écosystème est vaste. Godot est cependant dépendant d'OpenGL ou de Vulkan, ce qui le rend vulnérable aux vieux pilotes et aux machines sans GPU correct. Son binaire et son éditeur sont lourds comparés à ApexCore.

**Unity** propose deux pipelines principaux : URP (Universal) et HDRP (High Definition). La comparaison officielle des fonctionnalités liste HDR, MSAA, FXAA, SMAA, TAA, mipmaps, shadow cascades, contact shadows, depth of field, motion vectors, decals, reflection probes, etc. Unity est un moteur complet, avec un asset store, un éditeur mature, du scripting C#, du networking et un pipeline d'assets industrialisé. Sa complexité, ses coûts de licence et sa dépendance à un runtime .NET sont à l'opposé de la philosophie d'ApexCore.

**Unreal Engine** est la référence AAA : rendu différé, depth prepass, shadow maps cascadées, Lumen, Nanite, texture streaming, shaders compilés, éditeur Blueprint. Il exige un GPU récent et des gigaoctets de mémoire. ApexCore ne peut pas et ne doit pas concurrencer Unreal sur ce terrain. En revanche, Unreal montre les briques indispensables à un moteur professionnel : un depth prepass pour éviter l'overdraw, un pipeline d'assets avec cache, un éditeur avec undo/redo, un profileur intégré, des tests de rendu par images de référence.

**Bevy** est un moteur Rust data-driven, construit autour d'un ECS, d'un render graph modulaire et d'un pipeline de plugins. Il montre l'intérêt d'une architecture composable : chaque fonctionnalité est un plugin, le render graph se décrit comme un graphe, et les systèmes sont parallélisés. Bevy est encore jeune sur l'outillage et l'éditeur, mais son architecture est une excellente référence pour la modularité d'ApexCore.

**O3DE** (Open 3D Engine) est un moteur complet sponsorisé par la Linux Foundation. Il documente un pipeline d'assets source → produit, avec des étapes de traitement, un cache et des formats runtime optimisés. Il propose un éditeur, de la physique, du networking, du scripting Python et un système de plugins. O3DE est lourd, mais son pipeline d'assets est un modèle à étudier.

**raylib**, **Defold**, **GameMaker** et **Hob2D** occupent le créneau du moteur léger ou 2D. raylib est une bibliothèque de rendu simple, très populaire pour l'enseignement ; Defold est un moteur 2D/3D léger avec Lua et un éditeur ; GameMaker est orienté 2D et accessibilité ; Hob2D est un moteur C++ 2D avec Box2D et Lua. Leur point commun : une boucle de création courte, une documentation claire, des templates. Leur limite : peu de 3D moderne, peu de contrôle bas niveau, et souvent une dépendance à OpenGL ou à une bibliothèque externe.

### 2.2 Les rasteriseurs logiciels

**WARP** (Windows Advanced Rasterization Platform) est le rasteriseur logiciel de Microsoft. Il compile du bytecode HLSL en code SSE2/SSE4.1/AVX/AVX2/AVX-512/ARM64, utilise un pool de threads et un rendu différé pour remplir les cœurs. Il prouve qu'un rasteriseur logiciel peut être rapide et compatible, mais il est lié à Direct3D et à Windows.

**Mesa llvmpipe** est le rasteriseur logiciel de référence sur Linux. Il utilise LLVM pour compiler des shaders en code natif, un découpage en tuiles et du multithreading. Il est la preuve qu'un backend logiciel peut être conforme à OpenGL et suffisamment rapide pour du rendu hors écran.

**Vello CPU** (Linebender) est un renderer 2D vectoriel optimisé pour le multithreading et le SIMD, avec une architecture en « sparse strips ». Il montre qu'un renderer CPU moderne peut battre de nombreux renderers existants sur des charges 2D, et que le SIMD et le multithreading sont des leviers majeurs.

**tiny-software-renderer** est un projet pédagogique et professionnel qui implémente un rasteriseur tuilé avec binning 64×64, règle top-left, clipping homogène, shading SIMD par quads 2×2, shadow mapping, normal mapping et matériaux PBR. Il documente des choix concrets : coordonnées 24.8, test de règle de remplissage, déterminisme bit-à-bit quel que soit le nombre de threads, et un gain de 2,2 à 2,4× par cœur grâce au SIMD.

**Intel Masked Occlusion Culling (MOC)** est une bibliothèque d'occlusion culling logicielle qui rasterise des occluders dans un buffer de profondeur hiérarchique et teste les boîtes englobantes. Intel annonce jusqu'à 8× de gain sur des scènes complexes. C'est une brique directement applicable à ApexCore.

**L'étude comparative de rasterisation logicielle** (Frolov et al., 2020) mesure l'impact du framebuffer tuilé : un framebuffer linéaire classique est nettement plus lent qu'un framebuffer tuilé, et un découpage en tuiles 64×64 puis 4×4 donne les meilleurs résultats. Elle confirme que le choix des tuiles et de la localité mémoire est plus important que le micro-optimisation du pixel shader.

### 2.3 Tableau comparatif synthétique

| Critère | ApexCore (aujourd'hui) | Godot | Unity | Unreal | Bevy | raylib |
| --- | --- | --- | --- | --- | --- | --- |
| Dépendances runtime | Aucune | OpenGL/Vulkan | .NET, moteur natif | DirectX/Vulkan, moteur natif | wgpu, Rust | OpenGL |
| Rendu CPU complet | Oui | Non | Non | Non | Non | Non |
| Fenêtre native Windows | Oui | Oui | Oui | Oui | Oui | Oui |
| Fenêtre native Linux/macOS | Non (hors écran) | Oui | Oui | Oui | Oui | Oui |
| Éditeur intégré | Basique (Win32) | Oui | Oui | Oui | En cours | Non |
| Scripting | C++ uniquement | GDScript, C# | C# | Blueprint, C++ | Rust | C/C++ |
| Pipeline d'assets | Bake maison (STL) | Import complet | Import complet | Import complet | Import glTF | Manuel |
| Physique | Maison, par jeu | Intégrée | Intégrée | Intégrée | Plugins | Non |
| Audio | Non | Oui | Oui | Oui | Plugins | Oui |
| Ombres | Non | Oui | Oui | Oui | Oui | Non |
| Mipmaps/filtrage | Non (fondu approx.) | Oui | Oui | Oui | Oui | Oui |
| Tests de rendu | Non | Oui | Oui | Oui | Oui | Partiel |
| Poids | 3,2 Mo, 4 Mio d'arène | ~100 Mo | ~10 Go | ~50 Go | ~50 Mo | ~2 Mo |
| Cible | Scènes stylisées, vieux PC | Généraliste | Généraliste | AAA | Généraliste | 2D/enseignement |

### 2.4 Leçons à retenir

1. **Le filtrage de texture n'est pas un détail.** Mipmaps, filtrage bilinéaire, trilinéaire et anisotrope sont la base d'une image propre. Un simple fondu vers la couleur moyenne ne remplace pas une chaîne de mipmaps.
2. **La couleur linéaire et le tone mapping sont obligatoires.** Un rendu qui fait `sqrt` à la sortie et additionne des couleurs sRGB ne peut pas être physiquement correct. Il faut un buffer HDR linéaire, un tone mapping (ACES ou équivalent) et une conversion sRGB exacte.
3. **L'anti-aliasing est attendu.** MSAA, SSAA, FXAA, SMAA ou TAA : sans anti-aliasing, les arêtes crèvent et le moteur paraît amateur, même à 60 fps.
4. **Les ombres et l'éclairage multiple font la différence perçue.** Une seule lumière directionnelle et pas d'ombre donnent une image plate. Des shadow maps cascadées, un éclairage par zones et un ambient occlusion simple suffisent à changer la perception.
5. **Le pipeline d'assets est un produit.** Import, validation, cache, hot reload, formats versionnés, erreurs claires : c'est ce qui fait gagner du temps aux développeurs.
6. **L'éditeur est le visage du moteur.** Un éditeur lent, instable ou incomplet fait fuir les utilisateurs, même si le runtime est excellent.
7. **Les tests de rendu sont indispensables.** Des images de référence, une comparaison tolérante au bruit, et une CI qui échoue sur une régression visuelle.
8. **La portabilité est un engagement, pas une intention.** Une fenêtre native sur les trois systèmes, des paquets signés, des instructions d'installation testées.

### 2.5 Positionnement recommandé

ApexCore ne doit pas essayer d'être « Unreal en plus léger ». Il doit être **le moteur de référence pour les jeux stylisés qui doivent tourner partout, sans pilote graphique récent, avec un comportement déterministe et une base de code lisible**. Les marchés prioritaires :

- **Jeux rétro et stylisés** : plates-formes 2D, FPS low-poly, jeux de course arcade, visual novels 3D, jeux d'exposition.
- **Éducation et recherche** : un moteur que les étudiants peuvent lire en entier, modifier et comprendre, sans boîte noire.
- **Embarqué et industriel** : bornes, simulateurs, interfaces 3D sur des machines sans GPU, environnements verrouillés.
- **Prototypage rapide** : un binaire de 3 Mo, un démarrage instantané, un éditeur simple, un cycle de build court.

Le message marketing doit rester factuel : « le moteur le plus léger qui rend de la 3D sans GPU », « zéro dépendance, zéro pilote, zéro installation », « déterministe et lisible ». Il ne doit jamais promettre du AAA, du ray tracing ou des mondes ouverts de plusieurs kilomètres.

---

## 3. Diagnostic actuel d'ApexCore

### 3.1 Ce qui existe et fonctionne

- **Bibliothèque `apexcore`** : arène mémoire, monde en structure de tableaux, caméra, mathématiques maison, renderer front-end, rasteriseur CPU, patches de Bézier, couche fenêtre Win32, couche hors écran Linux/macOS.
- **Rasteriseur CPU** : tuiles 32×32, profondeur linéaire 16 bits, coordonnées 28.4, clipping près, interpolation par équations de plan, remplissage exact des lignes, éclairage plat entier, éclairage Phong par pixel sur les surfaces courbes, fog par pixel, correction gamma approximative, culling des faces arrière, culling de vue.
- **Jeux** : plateforme 2D avec collisions AABB, aim trainer avec pistolet et cibles, conduite avec modèle de bicyclette, piste ovale, vibreurs, chrono de tour.
- **Éditeur** : onglets de fichiers, coloration syntaxique, édition au clavier, undo/redo, build F5, saut à l'erreur F4, viewport 3D, liste d'entités.
- **Outils** : `ApexSceneCheck` (parseur de scène sans fenêtre), `ApexGameCheck` (règles de jeu scriptées), captures `APEX_SHOT`, bench `APEX_BENCH`, profile `APEX_PROFILE`, mode `APEX_OFFSCREEN`.
- **Distribution** : installeur Windows maison, paquets CPack, workflow GitHub pour Linux/macOS, release v1.1.0.

### 3.2 Mesures de référence

Les mesures historiques (avant les corrections de cette passe) étaient : conduite 5,60 ms / 178 fps, aim trainer 4,22 ms / 237 fps, plateforme 0,46 ms / 2 140 fps, démo 9,34 ms / 107 fps, sur un i5-5300U à 4 threads, en 640×360, machine à 5 % de charge. Après les corrections, au 15 décembre 2026, machine à 16–25 % de charge : conduite 7,45 ms / 134 fps, aim trainer 4,98 ms / 200 fps, plateforme 0,56 ms / 1 730 fps, démo 12,05 ms / 83 fps. Un A/B intercalé entre l'ancien et le nouveau binaire donne la conduite à 7,45 contre 7,43 ms : le raster corrigé n'est pas plus lent, le reste de l'écart vient de la charge machine. Ces chiffres doivent être remesurés après chaque changement de renderer et documentés avec la charge machine.

La mémoire est maîtrisée : arène de 4 Mio (6 Mio pour l'éditeur), 6,6 Mo privés pour la conduite, 11,3 Mo pour l'éditeur. Le démarrage est de quelques millisecondes. Le binaire fait 3,2 Mo par programme, 8,2 Mo pour l'installeur.

### 3.3 Dettes et limites

**Renderer**

- Pas de mipmaps, pas de filtrage bilinéaire, pas d'anisotrope. Le fondu vers la couleur moyenne est une approximation qui masque le scintillement mais détruit le détail.
- Pas d'anti-aliasing. Les arêtes des objets et des ombres crèvent.
- Pas d'ombres, une seule lumière directionnelle codée en dur, pas de matériaux PBR, pas de normal maps, pas de transparence, pas de skybox, pas de post-traitement.
- Profondeur 16 bits linéaire sur 250 m, avec un biais spécifique à la route. C'est un contournement, pas une solution générale.
- Couleur : éclairage linéaire mais courbe de transfert approximée par `sqrt`, pas de tone mapping, pas de HDR.
- Remplissage : pas de règle top-left avant cette passe, pas de clipping lointain ni de guard-band avant cette passe. Ces points viennent d'être corrigés, mais il reste du travail sur la robustesse (précision, cas limites, tests).
- Performance : pas de SIMD large, pas de binning par tuiles, pas d'occlusion culling, pas d'early-Z, pas de tri des commandes, pas d'instancing réel.
- Culling de vue approximatif (sphère englobante, marge), pas de culling hiérarchique.

**Plateformes**

- Fenêtre native uniquement sur Windows (Win32 + GDI). Linux et macOS compilent et rendent hors écran, mais n'ouvrent aucune fenêtre.
- Pas de manette, pas d'audio, pas de presse-papiers, pas de drag-and-drop, pas de DPI-aware complet, pas de mode plein écran robuste.
- L'éditeur dépend de GDI, de `comdlg32` et de `CreateProcess` : il n'est pas portable.

**Moteur**

- Liste plate d'entités, pas de hiérarchie, pas de composants, pas de prefabs, pas de scène versionnée au-delà du format `.apex` minimal.
- Pas de physique générale, pas d'animation squelettique, pas de navigation, pas de networking, pas d'UI toolkit, pas de scripting.
- Pas de hot reload du code de jeu (l'éditeur relance un build, mais le jeu en cours ne se met pas à jour).
- Pas de gestion d'assets à l'exécution : tout est cuit dans le binaire.

**Qualité**

- Tests limités à deux exécutables de vérification ; pas de tests unitaires, pas d'images de référence, pas de fuzzing, pas de sanitizers, pas de CI Windows.
- Documentation abondante mais parfois obsolète (version, nombre de pièces du pistolet, UV en espace monde, mesures).
- Pas de politique de version sémantique formalisée, pas de journal de changements, pas de guide de contribution.

### 3.4 Corrections de cette passe

Cette passe corrige les bugs connus suivants :

1. **Voiture sous la piste** : la piste est à 6 cm au-dessus de l'herbe, les roues touchaient le sol. Toute la voiture est surélevée de 6 cm.
2. **Interpolation des rotations** : seules les positions et la rotation Y étaient interpolées entre deux pas fixes. Les rotations X et Z sont maintenant interpolées, ce qui supprime les sauts visuels.
3. **Règle top-left et snapping** : la couverture et l'interpolation utilisent désormais les mêmes coordonnées 28.4, et une arête partagée n'est plus ombrée deux fois.
4. **Clipping du volume de vue** : clipping contre les six plans, avec guard-band latéral, au lieu du seul plan proche.
5. **Profondeur** : portée nommée `kDepthFar`, alignée sur `Camera::farPlane`, clamp avant conversion en `u16`.
6. **Culling de vue** : marge portée au rayon complet, plus de rejet d'un objet au bord de l'écran.
7. **Documentation** : version, description du pistolet, UV en espace objet, mesures et captures à jour.

### 3.5 Risques

- **Dispersion.** Vouloir tout faire (GPU, physique, audio, scripting, éditeur, réseau) en même temps est le risque numéro un. La feuille de route doit imposer un ordre et des critères de sortie.
- **Complexité du zéro-dépendance.** Chaque backend natif (Vulkan, Metal, Cocoa, WASAPI) est un gros morceau. Il faut accepter que le CPU reste le mode de référence et que le GPU soit optionnel.
- **Performance du CPU.** Un rasteriseur logiciel a un plafond. Les objectifs doivent être réalistes : 50 000 triangles à 720p sur un vieux portable, pas 5 millions.
- **Maintenance multiplateforme.** Trois systèmes, trois couches fenêtre, trois backends audio, trois backends GPU : la matrice de test explose. La CI et les images de référence sont la seule parade.
- **Documentation qui dérive.** Chaque changement doit mettre à jour les cinq README, la FAQ, `llms.txt` et les captures. Un script de vérification doit détecter les chiffres obsolètes.
- **Attentes des utilisateurs.** Le mot « moteur » attire des attentes de AAA. Le positionnement doit être explicite dès la page d'accueil.

### 3.6 Ce qu'il ne faut pas casser

- L'API publique compacte (`include/apex/ApexCore.h`) et la boucle de jeu simple (`onStart`, `onFixedUpdate`, `onOverlay`, `onShutdown`).
- Le déterminisme du pas fixe à 60 Hz et l'absence d'allocation par frame.
- La lisibilité du code : pas de templates exotiques, pas de macros opaques, pas de dépendance cachée.
- Le mode hors écran (`APEX_OFFSCREEN`) et les captures (`APEX_SHOT`), qui sont la base des tests visuels.
- Les trois jeux comme démonstrations vivantes : ils doivent continuer à tourner après chaque changement d'architecture.

---

## 4. Vision produit, personas et indicateurs

### 4.1 La vision en une phrase

**ApexCore est le moteur de jeu le plus léger et le plus prévisible pour créer des jeux stylisés qui tournent partout, même sans pilote graphique récent, avec une base de code que l'on peut lire, comprendre et modifier entièrement.**

### 4.2 Les quatre personas

**Le développeur indépendant solo.** Il fait un jeu 2D ou 3D stylisé, veut un binaire léger, un démarrage instantané, un éditeur simple et des builds rapides. Il n'a pas besoin de Lumen ou de Nanite ; il a besoin d'un moteur qui ne le ralentit pas et qui ne casse pas sur la machine d'un joueur.

**L'enseignant et l'étudiant.** Ils veulent comprendre comment fonctionne un moteur, du rasteriseur au game loop. Ils lisent le code, modifient un shader, ajoutent une fonctionnalité. ApexCore doit rester lisible, documenté et sans boîte noire.

**L'intégrateur industriel.** Il livre une borne, un simulateur ou une interface 3D sur une machine verrouillée, sans GPU récent, parfois sans accès Internet. Il a besoin d'un binaire autonome, déterministe, sans dépendance, avec un support clair et une licence prévisible.

**Le créateur de jeux rétro.** Il veut une esthétique low-poly ou pixel art, un contrôle total sur le rendu, des outils simples et une communauté active. Il ne veut pas d'un moteur de 50 Go pour faire un jeu de 50 Mo.

### 4.3 Les indicateurs clés

| Indicateur | Cible phase 1 | Cible phase 4 |
| --- | --- | --- |
| Frame CPU 1280×720, 50k triangles, 32 lumières, ombres | 60 fps sur i5-5300U | 60 fps avec 100k triangles |
| Démarrage à froid | < 100 ms | < 50 ms |
| Mémoire privée scène typique | < 32 Mo | < 24 Mo |
| Taille d'un binaire de jeu | < 6 Mo | < 5 Mo |
| Temps de build complet | < 60 s sur 4 cœurs | < 30 s |
| Couverture des tests du rasteriseur | 60 % des chemins, 12 images de référence | 80 %, 40 images |
| Tests de scène et de physique | 100 scénarios déterministes | 500 scénarios |
| Plateformes avec fenêtre native | Windows | Windows, Linux, macOS |
| API publique | 1,0 stable, documentée | 2,0 avec guide de migration |
| Temps du premier projet | < 5 min | < 2 min |

### 4.4 Les principes produit

1. **La simplicité est une fonctionnalité.** Chaque ajout doit être justifié par un cas d'usage réel. Un moteur que l'on comprend est un moteur que l'on adopte.
2. **Le déterminisme est un contrat.** Même build, mêmes entrées, mêmes résultats. Pas de dépendance à l'horloge murale, pas d'itération sur un conteneur non ordonné, pas de garbage collector.
3. **Le CPU d'abord.** Le mode CPU doit rester complet, testé et utilisé par défaut. Le GPU est une option, pas une condition.
4. **La portabilité par conception.** Aucune API système ne doit fuiter dans le cœur du moteur. Chaque plateforme implémente une interface étroite.
5. **La mesure avant la promesse.** Toute affirmation de performance ou de qualité est accompagnée d'une commande et d'un résultat.
6. **La documentation fait partie du produit.** Un changement sans documentation n'est pas terminé.
7. **La compatibilité ascendante.** Une API publiée ne casse pas sans cycle de dépréciation et guide de migration.

---

## 5. Architecture cible

### 5.1 Vue d'ensemble

L'architecture cible sépare clairement cinq couches :

```text
┌──────────────────────────────────────────────────────────────┐
│ Outils : éditeur, CLI, profileur, importateurs, templates    │
├──────────────────────────────────────────────────────────────┤
│ Jeux / projets : API publique, scripting, scènes, assets     │
├──────────────────────────────────────────────────────────────┤
│ Moteur : monde, scène, physique, animation, audio, UI, jobs  │
├──────────────────────────────────────────────────────────────┤
│ Renderer : front-end, command buffer, backends CPU/GPU       │
├──────────────────────────────────────────────────────────────┤
│ Plateforme : fenêtre, entrées, fichiers, threads, audio OS   │
└──────────────────────────────────────────────────────────────┘
```

Chaque couche ne dépend que de la couche inférieure. Le renderer ne connaît pas le jeu ; le moteur ne connaît pas le système d'exploitation ; la plateforme ne connaît ni le renderer ni le jeu.

### 5.2 Arborescence cible

```text
apexcore/
  include/apex/            API publique versionnée
  src/core/                arène, maths, temps, jobs, log, config
  src/platform/            win32, x11, wayland, cocoa, offscreen
  src/renderer/            front-end, command buffer, matériaux, meshes
  src/backend_cpu/         rasteriseur, filtrage, ombres, post-process
  src/backend_d3d11/       backend Windows
  src/backend_vulkan/      backend Linux/Windows
  src/backend_metal/       backend macOS
  src/scene/               monde, hiérarchie, composants, prefabs
  src/assets/              import, cache, formats, hot reload
  src/physics/             collisions, rigid bodies, character controller
  src/animation/           clips, squelettes, state machines
  src/audio/               mixer, spatialisation, backends OS
  src/ui/                  layout, widgets, texte SDF
  src/script/              VM bytecode, bindings, hot reload
  src/editor/              éditeur, panneaux, gizmos, profiler
  src/tools/               CLI, bake, validation, benchmarks
  tests/                   unitaires, images de référence, scénarios
  samples/                 projets d'exemple
  docs/                    guides, référence API, tutoriels
```

### 5.3 L'API publique

L'API actuelle (`apex::Engine`, `apex::World`, `apex::Camera`, `apex::Game`) reste la porte d'entrée. Elle est complétée, pas remplacée :

- `apex::Engine` : cycle de vie, boucle, entrées, audio, assets, scène, renderer.
- `apex::World` : entités, composants, hiérarchie, requêtes.
- `apex::Renderer` : matériaux, lumières, post-process, paramètres de qualité.
- `apex::Assets` : chargement, hot reload, handles typés.
- `apex::Physics` : monde physique, colliders, requêtes.
- `apex::Audio` : sons, mixeurs, bus, spatialisation.
- `apex::UI` : contexte immédiat, widgets, layout.
- `apex::Script` : chargement de modules, appels, hot reload.

Règle : toute structure exposée est POD, versionnée et documentée. Les handles sont des entiers générationnels, pas des pointeurs. Les erreurs sont des codes et des messages, pas des exceptions (le moteur est compilé sans exceptions).

### 5.4 Le renderer front-end

Le front-end transforme la scène en un flux de commandes. Le format actuel (`Clear`, `SetPipeline`, `DrawIndexed`, `Present`) est remplacé par un format versionné :

```cpp
struct RenderCommand {
    u32 type;          // Clear, SetViewport, SetPipeline, Draw, Dispatch, Present
    u32 pipeline;      // matériau + état
    u32 mesh;          // handle de mesh
    u32 instanceCount;
    u32 firstInstance;
    u32 indexCount;
    u32 firstIndex;
    u32 firstVertex;
    u32 textureCount;
    u32 texture[8];
    f32 mvp[16];
    f32 model[16];
    f32 parameters[16]; // roughness, metallic, tint, uv scale, etc.
};
```

Le command buffer est un tableau plat, alloué une fois, réutilisé chaque frame. Il est indépendant du backend. Un backend peut le consommer directement (CPU) ou le traduire en appels natifs (D3D11, Vulkan, Metal).

### 5.5 Le système de matériaux

Un matériau décrit :

- une texture albédo, une texture normale, une texture roughness/metallic, une texture émissive ;
- des facteurs (couleur, roughness, metallic, émissivité) ;
- un modèle d'éclairage (unlit, Lambert, Blinn-Phong, PBR Cook-Torrance) ;
- un mode de rendu (opaque, alpha test, transparent, additif) ;
- des paramètres de filtrage (mip bias, anisotropie).

Les matériaux sont des données, pas du code. Le backend CPU les interprète ; le backend GPU les traduit en pipelines. Un matériau peut être instancié par entité avec des paramètres différents.


### 5.6 Le système de jobs

Le moteur a besoin de parallélisme au-delà du rendu : physique, animation, assets, audio. Un pool de jobs simple suffit :

```cpp
class JobSystem {
public:
    void init(u32 workerCount);
    void shutdown();
    JobHandle submit(JobFunction fn, void *data);
    void wait(JobHandle handle);
    void parallelFor(u32 count, u32 grain, ParallelForFn fn, void *data);
};
```

Contraintes : pas d'allocation par job, pas de dépendance circulaire, ordonnancement déterministe pour les systèmes qui doivent l'être. Le renderer utilise le même pool pour les bandes et les tuiles.

### 5.7 La mémoire

L'arène actuelle reste la base. On ajoute :

- des arènes par sous-système (renderer, scène, assets, audio) pour isoler les pics ;
- un allocateur linéaire par frame pour les données temporaires ;
- des handles générationnels pour les ressources ;
- un mode « budget » qui journalise les allocations et échoue en test si une frame alloue.

Règle : aucune allocation dans la boucle de jeu. Les chargements d'assets allouent dans une arène dédiée, jamais dans l'arène de frame.

### 5.8 La scène et l'ECS

On garde la structure de tableaux pour les composants chauds (transform, render, collider), et on ajoute :

- une hiérarchie parent/enfant avec transforms locaux et mondiaux ;
- des composants typés enregistrés au démarrage ;
- des requêtes (`for_each<Transform, Render>`) ;
- des prefabs et des scènes versionnées ;
- un système d'événements (collision, trigger, destruction).

L'ECS n'est pas un dogme : les jeux peuvent continuer à utiliser `World::spawn` pour des entités simples. L'ECS est la couche qui permet aux outils et aux systèmes génériques de fonctionner.

### 5.9 La plateforme

L'interface `platform::Window` est étendue :

- création de fenêtre, plein écran, DPI, redimensionnement ;
- clavier, souris, manette, tactile ;
- presse-papiers, drag-and-drop, boîtes de dialogue ;
- fichiers (lecture, écriture, watch) ;
- threads, mutex, atomic, timer haute résolution ;
- audio (WASAPI, ALSA/PipeWire, CoreAudio) ;
- chemins et répertoires utilisateur.

Chaque plateforme implémente cette interface dans un fichier ou un petit module. Le reste du moteur ne voit que l'interface.

### 5.10 Le pipeline d'assets

Le pipeline suit le modèle source → produit :

```text
assets/source/            assets/cooked/
  model.gltf      ──►       model.apxb
  texture.png     ──►       texture.apxt
  scene.apex      ──►       scene.apxs
  audio.wav       ──►       audio.apxa
```

Le cuiseur est un outil en ligne de commande (`apex cook`). Il valide, optimise, génère les mipmaps, compresse, et écrit un manifeste avec des hash. Le runtime charge les produits, jamais les sources. Le hot reload surveille les sources et recuit uniquement ce qui a changé.

### 5.11 Le scripting

Deux niveaux :

1. **C++** : API publique, recompilation rapide, hot reload de module dynamique en développement.
2. **ApexScript** : un langage maison, bytecode, déterministe, sans garbage collector, avec des types simples (int, float, bool, string, vec3, handle). Il sert aux comportements de jeu, aux dialogues, aux UI et aux événements de scène.

Le bytecode est versionné, validé au chargement, et peut être exécuté en sandbox (pas d'accès fichier ou réseau sans permission). Le hot reload remplace les fonctions sans perdre l'état des instances.

### 5.12 L'éditeur

L'éditeur devient une application multiplateforme :

- panneaux dockables : hiérarchie, inspecteur, assets, console, profiler, viewport, code ;
- gizmos de translation, rotation, échelle ;
- undo/redo par commandes, avec coalescence des drags ;
- play-in-editor avec processus séparé et live link ;
- import d'assets par glisser-déposer ;
- build et export en un clic ;
- thèmes, raccourcis configurables, palette de commandes.

L'éditeur utilise la même API publique que les jeux. Il ne triche pas avec des chemins internes.

### 5.13 Les outils

- `apex new` : crée un projet depuis un template.
- `apex build` : compile le jeu et cuit les assets.
- `apex run` : lance le jeu.
- `apex cook` : cuit les assets.
- `apex check` : valide scènes, assets et scripts.
- `apex bench` : mesure les performances et compare à une baseline.
- `apex shot` : capture une image de référence.
- `apex profile` : ouvre une trace de frame.

Tous les outils sont des binaires autonomes, sans dépendance, et fonctionnent sur les trois plateformes.

---

## 6. Renderer CPU professionnel

### 6.1 Objectifs et pipeline cible

Le renderer CPU doit produire une image propre, cohérente et rapide sur un matériel sans GPU récent. Le pipeline cible, par frame :

```text
1. Culling (frustum, occlusion, portails éventuels)
2. Depth prepass (optionnel, pour les scènes denses)
3. Shadow pass (cascades directionnelles + lumières locales)
4. G-buffer ou forward+ selon le mode
5. Éclairage PBR (direct + ambiant + IBL simple)
6. Transparence (tri arrière-avant)
7. Post-process (SSAO, bloom, tonemap, AA, dithering)
8. Présentation (blit, scaling, gamma)
```

Le mode par défaut reste le forward rendering avec depth prepass optionnel. Le G-buffer n'est activé que si le nombre de lumières ou les effets le justifient. Le renderer doit pouvoir tourner en 640×360, 1280×720 et 1920×1080 avec des budgets documentés.

### 6.2 Colorimétrie : linéaire, HDR, tone mapping

Aujourd'hui, le renderer éclaire en linéaire mais écrit dans un buffer 8 bits avec une courbe `sqrt` approximative. La cible :

- **Buffer de couleur flottant** (`f32` par canal) ou `u16` half-float pour les scènes HDR. En CPU, un buffer `f32` de 1280×720 coûte 14,7 Mo ; c'est acceptable. Pour les machines limitées, un mode `u16` half-float divise par deux.
- **Éclairage et textures en linéaire.** Les textures sources sont converties en linéaire au chargement (sRGB → linéaire), les mipmaps sont générées en linéaire, et le filtrage se fait en linéaire.
- **Tone mapping** : courbe ACES filmique (Narkowicz ou ACES 2), avec exposition réglable. Le tone mapping est appliqué en fin de pipeline, avant la conversion sRGB.
- **Conversion sRGB exacte** : table de 1024 entrées ou formule par morceaux, pas un `sqrt`.
- **Dithering** : bruit ordonné ou blue noise avant la quantification 8 bits, pour éviter le banding dans les dégradés.
- **Bloom** : seuil, downsampling, flou gaussien séparable, composition additive. Coût maîtrisé par un downsampling 1/4 et 1/8.
- **Exposition automatique** (optionnelle) : histogramme ou moyenne log, adaptation temporelle lente.

Critère d'acceptation : une mire de dégradé gris ne montre aucun banding, une sphère métallique montre un reflet continu, et une capture comparée à une référence Blender/Cycles (même scène simple) ne diffère pas de plus de 5 % en luminance moyenne.

### 6.3 Textures et filtrage

La chaîne de texture cible :

- **Mipmaps** générées au chargement, en linéaire, avec filtre de boîte ou Kaiser pour les textures de couleur.
- **Filtrage bilinéaire** en magnification, **trilinéaire** en minification, **anisotrope** (2× à 16×) pour les sols et les routes vus en angle rasant.
- **Sélection du niveau de mip** par dérivées d'UV par pixel (`du/dx`, `dv/dx`, `du/dy`, `dv/dy`), avec biais réglable.
- **Adressage** : repeat, clamp, mirror, border.
- **Formats** : R8, RG8, RGBA8, R16F, RGBA16F, RGBA32F, plus un format compressé maison (BC1-like) pour les gros assets.
- **Atlas** : les tuiles procédurales restent, mais les textures importées ont leur propre ressource et leur propre chaîne de mipmaps.
- **Anisotropie** : échantillonnage le long de l'axe majeur, nombre d'échantillons adaptatif selon l'angle et la distance.

Le fondu vers la couleur moyenne actuel est supprimé. Il est remplacé par les mipmaps et le filtrage. Le test de non-régression : une route vue à 5° au-dessus de l'horizon ne montre ni moiré ni scintillement, et une texture de brique reste nette à 2 m comme à 40 m.

### 6.4 Profondeur et précision

La profondeur 16 bits linéaire sur 250 m donne 3,8 mm de précision, suffisante pour les scènes actuelles, mais fragile pour les grandes scènes et les surfaces coplanaires. La cible :

- **Depth buffer 32 bits flottant** (`f32`) en mode haute précision, avec test inversé (`reverse-Z`) pour améliorer la distribution.
- **Depth buffer 24 bits** en mode économe, avec `reverse-Z`.
- **Plage dynamique** dérivée de la caméra (`near`, `far`), pas d'une constante codée en dur.
- **Biais de profondeur par matériau** (polygon offset) au lieu d'un biais spécifique à la route.
- **Précision des coordonnées** : 28.4 reste, mais les positions écran sont calculées en `f64` si nécessaire pour les très grands triangles, ou découpées par le guard-band.
- **Tests** : une route à 6 cm au-dessus de l'herbe, vue à 5° et à 200 m, ne clignote pas ; deux murs coplanaires ne se combattent pas ; une scène de 1 km reste stable.

Le depth prepass est activé pour les scènes denses : il remplit la profondeur sans shading, puis le pass principal teste avant d'éclairer. Sur CPU, le gain dépend de la complexité des pixels ; il est mesuré, pas supposé.

### 6.5 Anti-aliasing

Trois niveaux, du moins cher au plus cher :

1. **FXAA** en post-process, 1 passe, très bon marché. Il lisse les arêtes mais floute les détails fins. Il est activé par défaut sur les machines faibles.
2. **MSAA 2× ou 4×** dans le rasteriseur : plusieurs échantillons par pixel, résolution des couleurs et de la profondeur. Le coût est proportionnel au nombre d'échantillons et à la couverture. Il donne des arêtes nettes et stables.
3. **TAA** : jitter de la projection, buffer d'historique, reprojection par motion vectors, clamp de couleur pour éviter le ghosting. Il donne le meilleur résultat sur les scènes animées, mais il est complexe et peut baver.

La stratégie recommandée : FXAA par défaut, MSAA 4× en option « qualité », TAA en option « cinématique » après stabilisation des motion vectors. Un mode SSAA (rendu à 1,5× ou 2× puis downscale) sert aux captures de référence.

Critère d'acceptation : une arête de toit vue de près ne montre pas d'escalier visible à 1280×720 avec MSAA 4× ; une caméra en mouvement lent ne montre pas de scintillement avec TAA ; le coût de chaque mode est mesuré et documenté.

### 6.6 Éclairage PBR

Le modèle cible est Cook-Torrance avec distribution GGX, géométrie Smith-Schlick et Fresnel-Schlick :

- **Albédo** linéaire, **roughness**, **metallic**, **émissif**, **occlusion ambiante**.
- **Lumières** : directionnelle (soleil/lune), ponctuelles, spots, zones rectangulaires simples. Un maximum configurable (32 en CPU, 256 en GPU) avec un buffer de lumières trié par influence.
- **Éclairage ambiant** : ciel + sol (deux couleurs), plus un terme d'occlusion ambiante (SSAO ou AO cuite).
- **IBL simple** : une cubemap de ciel préfiltrée par niveau de roughness, ou une approximation analytique pour les scènes sans ciel.
- **Normal mapping** : tangentes générées au chargement, espace tangent par triangle.
- **Émissif** : contribution directe, plus bloom.
- **Fog** : exponentiel ou linéaire, par pixel, avec couleur de ciel.

Le modèle doit être validé par une scène de référence : sphères de roughness 0,05 à 1,0, métal et diélectrique, comparées à une référence Filament ou Blender. L'écart de luminance moyenne doit rester sous 5 %, et l'écart de teinte sous 3 %.

### 6.7 Ombres

- **Directionnelle** : shadow maps cascadées (2 à 4 cascades), séparation logarithmique ou hybride, stabilisation par texel snapping, PCF 3×3 ou 5×5, PCSS optionnel.
- **Ponctuelles** : cube shadow map ou shadow map omnidirectionnelle, 6 faces, PCF.
- **Spots** : shadow map perspective, PCF.
- **Biais** : pente + normal offset, réglage par scène, pas de biais global codé en dur.
- **Résolution** : 1024 ou 2048 par cascade, configurable. En CPU, 1024 est un bon compromis.
- **Cache** : les ombres statiques peuvent être cuites et réutilisées ; les ombres dynamiques sont recalculées chaque frame ou à fréquence réduite.

Critère d'acceptation : une voiture projette une ombre nette sur la piste, une colline projette une ombre douce sur l'herbe, aucun peter-panning ni acne visible, et le coût mesuré reste sous 30 % du budget de frame en mode CPU 720p.

### 6.8 Transparence, ciel et post-process

- **Transparence** : tri arrière-avant par centre de triangle, blending prémultiplié, pas d'écriture de profondeur (ou écriture optionnelle pour les surfaces opaques). Les particules utilisent un buffer séparé et un tri par distance approximatif.
- **Ciel** : gradient analytique, cubemap ou skybox procédurale. Le ciel doit contribuer à l'éclairage ambiant.
- **Post-process** : SSAO (ou HBAO simplifié), bloom, tonemap, AA, dithering, vignette optionnelle, color grading LUT. Chaque effet a un coût mesuré et peut être désactivé.
- **Debug views** : albédo, normales, profondeur, roughness, metallic, overdraw, wireframe, compteurs de triangles et de pixels.

### 6.9 Performance CPU

Les leviers, dans l'ordre d'impact :

1. **SIMD** : traiter les pixels par quads 2×2 avec SSE2/AVX2/NEON, vectoriser le shading, le filtrage et les ombres. Objectif : 2× par cœur sur les scènes remplies.
2. **Tuiles et binning** : découper l'écran en tuiles 64×64, biner les triangles par tuile, traiter chaque tuile par un thread. Objectif : meilleure localité, moins de locks, déterminisme par tuile.
3. **Occlusion culling** : rasteriser les occluders dans un buffer Hi-Z, tester les boîtes englobantes. Objectif : 2× à 4× sur les scènes urbaines.
4. **Early-Z** : depth prepass ou test précoce dans le pixel loop. Objectif : réduire le shading des pixels cachés.
5. **Tri des commandes** : opaque de l'avant vers l'arrière, transparent de l'arrière vers l'avant, matériaux regroupés.
6. **Instancing** : un draw pour plusieurs instances du même mesh, avec un buffer de transforms.
7. **LOD** : meshes et patches, distances de bascule avec hystérésis.
8. **Compression de textures** : moins de bande passante, meilleure cache.
9. **Multithreading** : pool de jobs, bandes ou tuiles, équilibrage dynamique.
10. **Profilage** : compteurs par phase, par matériau, par tuile ; trace exportable.

Objectif mesuré : 50 000 triangles, 32 lumières, ombres, 1280×720, 60 fps sur i5-5300U. Si l'objectif n'est pas atteint, on réduit la résolution interne, on désactive des effets, ou on documente la limite. On ne triche pas avec les chiffres.

### 6.10 Command buffer et matériaux

Le command buffer actuel est minimal. La cible :

- commandes versionnées avec un champ `version` en tête de frame ;
- pipelines explicites (opaque, alpha test, transparent, additif, UI, debug) ;
- matériaux par handle, avec paramètres par instance ;
- textures par handle, avec binding de 8 textures maximum par draw ;
- viewport, scissor, cible de rendu, clear ;
- passes nommées (shadow, depth, opaque, transparent, post) ;
- compteurs de draw calls, triangles, pixels, overdraw.

Le front-end construit le buffer en une passe, sans allocation. Le backend CPU le consomme ; le backend GPU le traduit. Un outil `apex trace` peut sérialiser le buffer pour le débogage.

### 6.11 Tests et critères d'acceptation du renderer

- **Images de référence** : 40 scènes (géométrie, textures, éclairage, ombres, transparence, post-process), capturées en mode CPU déterministe, comparées avec une tolérance par canal.
- **Tests unitaires** : clipping, règle top-left, interpolation perspective, mip selection, filtrage, tone mapping, matrices.
- **Tests de performance** : 4 scènes de bench, 200 frames, médiane et 95e percentile, comparaison à une baseline versionnée.
- **Tests de robustesse** : scènes avec triangles dégénérés, coordonnées extrêmes, textures 1×1, lumières à l'infini, caméra dans la géométrie.
- **Critères de sortie** : aucune régression visuelle au-delà de la tolérance, aucune régression de performance au-delà de 5 %, build `-Werror` propre, documentation à jour.

---

## 7. Backends GPU natifs

### 7.1 Pourquoi et comment

Le CPU reste le mode de référence, mais un backend GPU est nécessaire pour les scènes plus lourdes et pour les utilisateurs qui ont une carte récente. La contrainte zéro-dépendance impose d'utiliser les API système, pas de bibliothèque tierce :

- **Windows** : Direct3D 11 (large compatibilité) puis Direct3D 12 (optionnel).
- **Linux** : Vulkan (via le loader système) et éventuellement OpenGL 4.5 en secours.
- **macOS** : Metal.
- **Web** : WebGL2/WebGPU plus tard, si le projet vise le navigateur.

Le backend est un module compilé conditionnellement. Si l'API n'est pas disponible ou si la création échoue, le moteur bascule sur le CPU sans changer l'API du jeu.

### 7.2 Interface

```cpp
struct GpuBackend {
    const char *name;
    bool (*create)(void *nativeWindow, u32 width, u32 height, const GpuConfig &);
    void (*execute)(const RenderCommand *commands, u32 count);
    void (*present)();
    void (*resize)(u32 width, u32 height);
    void (*destroy)();
};
```

Le backend reçoit le même command buffer que le CPU. Il possède ses ressources (buffers, textures, pipelines, render targets) et un cache de pipelines par matériau. Il expose des statistiques (draw calls, triangles, mémoire GPU) et des erreurs lisibles.

### 7.3 Parité visuelle

La parité CPU/GPU est vérifiée par les mêmes scènes de référence, avec une tolérance plus large (les rasterizers ne sont pas identiques au bit près). Un test échoue si l'écart de luminance moyenne dépasse 3 % ou si une différence structurelle apparaît (ombre manquante, texture absente).

### 7.4 Sélection et fallback

Au démarrage, le moteur :

1. lit la configuration (`renderer = auto|cpu|gpu`) ;
2. essaie de créer le backend GPU ;
3. vérifie une frame de test (pas de device perdu, pas d'erreur de validation) ;
4. bascule sur le CPU en cas d'échec, avec un message clair et un log.

Le mode CPU doit rester disponible même quand le GPU fonctionne, pour le débogage et les captures de référence.

### 7.5 Critères de sortie

- Une fenêtre GPU sur Windows (D3D11), Linux (Vulkan) et macOS (Metal).
- Les trois jeux tournent sur les trois backends.
- Les images de référence passent avec la tolérance définie.
- Le fallback CPU est testé en désactivant le GPU.
- Les performances GPU sont mesurées et documentées, sans promesse de parité de vitesse avec les moteurs AAA.

---

## 8. Scène, ECS et contenu

### 8.1 Le modèle de scène

Une scène est un graphe d'entités. Chaque entité possède :

- un identifiant générationnel stable ;
- un nom ;
- un parent et une liste d'enfants ;
- un transform local (position, rotation quaternion, échelle) ;
- un transform mondial calculé ;
- des composants optionnels : mesh, matériau, collider, rigid body, lumière, caméra, audio source, script, UI.

Le format de scène est texte, lisible, versionné :

```text
scene "courtyard" version 2
entity 1 "ground" parent 0
  transform position 0 0 0 rotation 0 0 0 1 scale 44 1 44
  mesh quad material asphalt
entity 2 "crate" parent 0
  transform position 2 0.6 3 rotation 0 0 0 1 scale 1.2 1.2 1.2
  mesh prop material wood
  collider box
```

Le parseur est strict, avec des messages d'erreur `fichier:ligne:colonne`. Un mode binaire cuit (`apxs`) est généré pour le runtime.

### 8.2 L'ECS

L'ECS cible est archétypal, avec des tables denses par ensemble de composants :

- `Entity` : `{ index, generation }`.
- `World` : registre des archétypes, tables de composants, requêtes.
- `System` : fonction qui itère sur une requête.
- `CommandBuffer` : mutations structurelles différées (création, destruction, ajout/retrait de composant) pour éviter d'invalider les itérations.
- `Events` : files typées, double-buffer, consommation déterministe.

Les composants chauds (transform, render, collider) sont stockés en SoA. Les composants froids (nom, script, UI) peuvent être stockés en AoS ou dans un magasin séparé.

### 8.3 Hiérarchie et transforms

Les transforms locaux sont des quaternions + position + échelle. Le transform mondial est calculé une fois par frame, en parcourant le graphe en largeur, avec un cache et un dirty flag. Les entités statiques ne recalculent pas leur matrice. Les entités dynamiques sont marquées et mises à jour.

### 8.4 Prefabs et instanciation

Un prefab est une entité sérialisée avec ses enfants et ses composants. L'instanciation copie le prefab, remappe les identifiants et applique des overrides (position, matériau, script). Les prefabs peuvent être imbriqués. Un prefab modifié se propage aux instances qui n'ont pas d'override.

### 8.5 Streaming et mondes

Pour les scènes plus grandes, le monde est découpé en cellules :

- chargement à la volée autour de la caméra ;
- déchargement des cellules lointaines ;
- priorités de chargement (visibilité, distance, script) ;
- transitions sans blocage (chargement asynchrone, placeholder).

Le streaming est optionnel pour les petits jeux, mais l'architecture doit le permettre dès le départ.

### 8.6 Sauvegarde et compatibilité

Le format de scène est versionné. Un outil de migration convertit les anciennes scènes. Les sauvegardes sont atomiques (écriture dans un fichier temporaire, puis renommage). Un mode « autosave » écrit toutes les N secondes et conserve les dernières versions.

### 8.7 Critères de sortie

- Une scène de 10 000 entités se charge en moins d'une seconde et se sauvegarde sans perte.
- La hiérarchie, les prefabs et les overrides fonctionnent dans l'éditeur et au runtime.
- Le format est documenté, versionné et validé par des tests de round-trip.
- Les trois jeux utilisent le nouveau modèle sans régression visuelle ou de gameplay.

---

## 9. Pipeline d'assets et outils

### 9.1 Les formats source

ApexCore doit importer les formats que les créateurs utilisent réellement, sans dépendance tierce :

- **Textures** : PNG (décodeur zlib + filtres), TGA, BMP, QOI (très simple et rapide), HDR Radiance pour les ciels.
- **Modèles** : glTF 2.0 (texte et binaire), STL, OBJ. glTF est le format pivot : il couvre meshes, matériaux, textures, animations, squelettes et scènes.
- **Audio** : WAV PCM, puis Ogg Vorbis ou un codec maison simple.
- **Scènes** : `.apex` texte, puis `.apxs` binaire cuit.
- **Polices** : TTF/OTF via un rasterizer maison ou une conversion hors ligne en atlas SDF.

Chaque importateur est un module testé, avec des fichiers d'exemple et des cas d'erreur. Un fichier corrompu ne doit jamais planter : il produit un message clair et un asset de remplacement.

### 9.2 Le cuiseur

Le cuiseur (`apex cook`) transforme les sources en produits :

```text
source ──► validation ──► conversion ──► optimisation ──► écriture ──► manifeste
```

- **Validation** : structure, tailles, formats, références manquantes.
- **Conversion** : linéarisation des couleurs, génération de mipmaps, tangentes, normales, compression.
- **Optimisation** : fusion de meshes statiques, tri des indices pour la cache, suppression des doublons, LOD.
- **Écriture** : format binaire aligné, endianness fixe, version en tête.
- **Manifeste** : hash source, hash produit, date, version du cuiseur, dépendances.

Le cuiseur est incrémental : il ne recuit que ce qui a changé, en suivant les dépendances. Il peut tourner en parallèle sur plusieurs fichiers.

### 9.3 Le cache et le hot reload

Le cache stocke les produits dans `.apex-cache/`. Au démarrage, le runtime vérifie le manifeste et charge les produits. En développement, un watcher surveille les sources et déclenche un recuit ; le runtime recharge l'asset sans redémarrer. Les références sont des handles, pas des pointeurs, donc le rechargement ne casse pas les utilisateurs.

### 9.4 Les erreurs et la validation

Chaque erreur d'asset a un code, un fichier, une ligne et un message. Le cuiseur peut être lancé en mode `--strict` : la moindre erreur fait échouer le build. Un rapport HTML ou texte liste les assets, leurs tailles, leurs dépendances et les avertissements.

### 9.5 La CLI

La CLI `apex` est le point d'entrée des outils :

```text
apex new <name> [--template 2d|3d|empty]
apex build [--release] [--target windows|linux|macos]
apex run [--profile] [--renderer cpu|gpu]
apex cook [--watch] [--strict]
apex check [--scenes] [--assets] [--scripts]
apex bench [--baseline file] [--frames 200]
apex shot <scene> <output.png>
apex package [--installer] [--zip]
```

Chaque commande a une aide, un code de sortie et une sortie lisible par machine (`--json`). La CLI est testée sur les trois plateformes.

### 9.6 Les templates de projet

Trois templates au minimum :

- **2D** : scène, sprite, caméra orthographique, contrôles, HUD.
- **3D** : scène, mesh, lumière, caméra perspective, physique simple.
- **Vide** : juste la boucle et la fenêtre.

Un template contient un `CMakeLists.txt`, un `main.cpp`, une scène, un README et une configuration de build. `apex new` copie le template, remplace le nom et vérifie que le projet compile.

### 9.7 La documentation

- **Référence API** générée depuis les en-têtes, avec exemples.
- **Guides** : premier projet, scène, matériaux, assets, scripting, physique, audio, UI, rendu, packaging.
- **Tutoriels** : un jeu 2D complet, un jeu 3D complet, un outil d'éditeur.
- **Notes de version** et guide de migration.
- **FAQ** mise à jour automatiquement à partir des tests et des mesures.

### 9.8 Critères de sortie

- Un projet créé par `apex new` compile et tourne sur les trois plateformes.
- Un modèle glTF avec textures et animation s'importe et s'affiche correctement.
- Une texture PNG est cuite avec mipmaps et se filtre correctement.
- Le hot reload d'une texture et d'un script fonctionne sans redémarrer.
- La CLI et les templates sont documentés et testés.

---

## 10. Simulation, animation, audio, UI et scripting

### 10.1 Physique

La physique cible est un moteur déterministe, à pas fixe, avec :

- **Colliders** : boîte, sphère, capsule, mesh statique, plan.
- **Rigid bodies** : masse, inertie, friction, restitution, damping.
- **Contraintes** : distance, hinge, slider, fixed.
- **Requêtes** : raycast, sphere cast, overlap, shapecast.
- **Character controller** : capsule, pentes, marches, gravité, saut.
- **Triggers** : événements enter/stay/exit.
- **Broadphase** : grille spatiale ou BVH, mise à jour incrémentale.
- **Narrowphase** : GJK/EPA ou SAT pour les convexes, avec contacts persistants.
- **Solveur** : itératif, ordre déterministe, nombre d'itérations configurable.

La physique doit être testée par des scénarios reproductibles : chute libre, empilement, rampe, collision à grande vitesse, tunneling. Les résultats doivent être identiques à nombre de threads fixé.

### 10.2 Animation

- **Clips** : keyframes de position, rotation, échelle, couleurs, UV.
- **Squelettes** : jusqu'à 64 os par personnage, skinning CPU avec SIMD.
- **Blending** : interpolation linéaire, additive, layers, masques.
- **State machines** : états, transitions, conditions, paramètres.
- **Root motion** : extraction et application.
- **Événements** : déclenchement de sons, particules, dégâts.
- **IK** : two-bone simple pour les jambes et les mains.

L'animation doit être importable depuis glTF et éditable dans l'éditeur (timeline simple).

### 10.3 Audio

- **Backends** : WASAPI (Windows), ALSA/PipeWire (Linux), CoreAudio (macOS). Un backend null pour les tests.
- **Mixeur** : bus (master, musique, effets, voix, UI), volumes, mute, solo, effets (filtre, réverbération simple, delay).
- **Sources** : 2D, 3D spatialisées (atténuation, panning, Doppler simple), streaming pour la musique.
- **Formats** : WAV PCM au départ, puis un codec compressé maison.
- **Latence** : buffer configurable, 10 à 40 ms selon la plateforme.
- **Thread** : un thread audio dédié, communication sans lock avec le jeu via un ring buffer.

Critère d'acceptation : un son 3D se déplace correctement autour de la caméra, le mixeur ne clippe pas, et le jeu ne bloque pas quand l'audio change de périphérique.

### 10.4 UI

- **Mode immédiat** : l'interface est décrite chaque frame, l'état persistant est stocké par identifiant.
- **Layout** : flexbox simplifié (ligne, colonne, grow, shrink, padding, gap, alignement).
- **Widgets** : bouton, label, champ texte, slider, checkbox, dropdown, liste, onglets, fenêtre, menu contextuel.
- **Texte** : atlas SDF, rendu net à toutes les tailles, support Unicode de base, alignement, wrapping.
- **Entrées** : clavier, souris, manette, focus, navigation, raccourcis.
- **Thèmes** : couleurs, tailles, polices, icônes.
- **Accessibilité** : contraste, taille de police, navigation clavier, labels.

L'UI doit servir à la fois aux jeux (HUD, menus) et à l'éditeur (panneaux, inspecteur). Elle est rendue par le même renderer, avec un pipeline dédié.

### 10.5 Scripting

**ApexScript** : langage simple, typé dynamiquement ou statiquement (choisir), compilé en bytecode.

- Syntaxe proche de C/JS : variables, fonctions, conditions, boucles, tables, modules.
- Types : int, float, bool, string, vec2, vec3, handle, table.
- Pas de GC : arène par module, références comptées ou handles.
- API : accès au monde, aux entités, aux composants, aux entrées, à l'audio, à l'UI.
- Hot reload : remplacement de module, conservation de l'état des instances.
- Sandbox : permissions par module (fichier, réseau, temps).
- Débogage : points d'arrêt, inspection, trace d'exécution.

Le bytecode est versionné et validé. Un script invalide ne plante pas le moteur : il produit une erreur localisée et un état sûr.

### 10.6 Réseau (optionnel, phase 4)

Le réseau n'est pas prioritaire, mais l'architecture doit le permettre :

- transport UDP fiable ou non, sérialisation binaire ;
- snapshots, interpolation, prédiction, reconciliation ;
- lockstep déterministe pour les jeux qui le nécessitent ;
- serveur dédié headless.

Le réseau est un module optionnel, pas une dépendance du cœur.

### 10.7 Critères de sortie

- Un personnage avec capsule, saut et pentes se déplace sans traverser le décor.
- Une animation squelettique importée joue et se blend correctement.
- Un son 3D se spatialise et le mixeur fonctionne.
- Un menu construit avec l'UI répond à la souris et au clavier.
- Un script ApexScript se recharge à chaud sans perdre l'état.

---

## 11. Éditeur professionnel et expérience développeur

### 11.1 La couche fenêtre multiplateforme

Avant l'éditeur, il faut une fenêtre native partout :

- **Windows** : Win32 + GDI (existant), puis D3D11 pour le blit GPU.
- **Linux** : X11 d'abord (large compatibilité), Wayland ensuite (xdg-shell, libdecor si disponible), avec un fallback X11.
- **macOS** : Cocoa (NSWindow, NSView, CAMetalLayer ou NSBitmapImageRep pour le blit CPU).

Chaque couche gère : création, redimensionnement, DPI, plein écran, clavier, souris, manette, presse-papiers, drag-and-drop, fichiers, dialogues. Les tests d'intégration ouvrent une fenêtre, envoient des événements et vérifient les réponses.

### 11.2 L'interface de l'éditeur

L'éditeur cible reprend les standards des outils professionnels :

- **Docking** : panneaux déplaçables, onglets, layouts sauvegardés.
- **Hiérarchie** : arbre de scène, recherche, filtres, multi-sélection.
- **Inspecteur** : composants, propriétés, édition directe, undo/redo.
- **Viewport** : caméra libre, gizmos, grille, snap, modes de rendu (lit, unlit, wireframe, normales, profondeur).
- **Assets** : navigateur, import, prévisualisation, dépendances.
- **Console** : logs, filtres, recherche, liens vers le code.
- **Profiler** : frame graph, temps par système, compteurs, capture.
- **Code** : éditeur intégré ou ouverture dans VS Code, coloration, erreurs.
- **Play** : lancement du jeu, pause, step, hot reload, retour à l'édition.

### 11.3 Undo/redo

Chaque action est une commande :

```cpp
struct Command {
    virtual void apply(World &) = 0;
    virtual void undo(World &) = 0;
    virtual const char *name() const = 0;
};
```

Les drags sont coalescés : un déplacement de gizmo produit une seule commande à la fin du drag. L'historique est limité (par exemple 200 entrées) et sauvegardé avec la scène. Les commandes couvrent : création, suppression, transformation, propriété, parenté, matériau, prefab, asset.

### 11.4 Play-in-editor

Le jeu tourne dans un processus séparé ou dans un monde isolé. L'éditeur envoie les commandes (play, pause, step, stop) et reçoit l'état (entités, stats, logs). Le hot reload recharge les scripts et les assets sans perdre la session. Le retour à l'édition restaure l'état exact de la scène.

### 11.5 Expérience développeur

- **Build rapide** : compilation incrémentale, linking rapide, pas de template lourd.
- **Messages clairs** : erreurs avec fichier, ligne, colonne, code, suggestion.
- **Templates** : projet 2D, 3D, vide.
- **Exemples** : trois jeux complets, un éditeur, des scènes de démonstration.
- **Documentation** : recherche, navigation, exemples copiables.
- **Communauté** : forum, Discord, GitHub Discussions, guide de contribution, code de conduite.
- **Support** : politique de versions, correctifs de sécurité, canal de bug report.

### 11.6 Critères de sortie

- L'éditeur ouvre un projet, édite une scène, lance le jeu et revient sans perte.
- Undo/redo couvre toutes les actions de scène.
- Les panneaux sont dockables et les layouts sont sauvegardés.
- L'éditeur fonctionne sur Windows, Linux et macOS.
- Un nouveau développeur crée un projet et lance un jeu en moins de cinq minutes.

---

## 12. Qualité, tests et ingénierie

### 12.1 La pyramide de tests

1. **Tests unitaires** : maths, arène, monde, parseurs, rasteriseur (fonctions pures), physique, animation, audio (backend null), scripting.
2. **Tests d'intégration** : chargement de scène, cuisson d'assets, boucle de jeu, sauvegarde/rechargement, hot reload.
3. **Tests de rendu** : images de référence, comparaison tolérante, tests de non-régression visuelle.
4. **Tests de performance** : benchmarks, médianes, percentiles, comparaison à une baseline.
5. **Tests de robustesse** : fuzzing des parseurs, entrées aléatoires, scènes corrompues, ressources manquantes.
6. **Tests de plateforme** : fenêtre, entrées, audio, fichiers, packaging, sur les trois systèmes.

### 12.2 Les outils

- **Sanitizers** : ASan, UBSan, TSan en CI, sur les tests unitaires et d'intégration.
- **Fuzzing** : libFuzzer ou un fuzzer maison pour les parseurs de scène, glTF, PNG, script.
- **Images de référence** : stockées par plateforme et par backend, avec une tolérance configurable.
- **Benchmarks** : `apex bench`, baseline versionnée, rapport HTML, comparaison automatique.
- **Couverture** : gcov/llvm-cov, objectif 70 % sur le cœur, 50 % sur les backends.
- **Analyse statique** : clang-tidy, cppcheck, warnings `-Wall -Wextra -Werror`.
- **Revue** : checklist de PR, un fichier par commit, messages clairs, tests obligatoires.

### 12.3 La CI

Trois jobs minimum :

- **Windows** : MSVC et MinGW, build Release et Debug, tests, captures.
- **Linux** : GCC et Clang, build Release et Debug, tests, sanitizers, paquets DEB/TGZ.
- **macOS** : Clang, build Release, tests, DMG/ZIP.

Chaque job publie les artefacts (binaires, images, rapports) et échoue sur : build cassé, test rouge, régression d'image, régression de performance au-delà du seuil, warning.

### 12.4 La politique de version

- **SemVer** : majeur pour les ruptures d'API, mineur pour les fonctionnalités, patch pour les correctifs.
- **Branches** : `main` stable, branches de fonctionnalité, tags de release.
- **Journal de changements** : `CHANGELOG.md` tenu à jour, avec les mesures et les migrations.
- **Dépréciation** : une API dépréciée reste au moins un cycle mineur, avec un avertissement de compilation.
- **Support** : la dernière version mineure est supportée ; les correctifs de sécurité sont rétroportés.

### 12.5 La documentation comme test

Les chiffres des README, de la FAQ et de `llms.txt` sont vérifiés par un script : il lit les mesures du dernier bench, compare avec les valeurs documentées et échoue si l'écart dépasse 10 %. Les captures sont régénérées par un script et comparées aux images de référence. Une documentation qui ment est un bug.

### 12.6 Critères de sortie

- Tous les tests passent sur les trois plateformes.
- Les sanitizers ne signalent rien sur les tests.
- Le fuzzing tourne au moins une heure sans crash.
- Les images de référence sont stables.
- Les benchmarks sont reproductibles à 5 % près.
- La documentation est à jour et vérifiée automatiquement.

---

## 13. Feuille de route par phases

### Phase 0 — Stabilisation et vérité (2 semaines)

**Objectif :** un état de référence fiable, mesuré et documenté.

- Corriger les bugs connus (fait dans cette passe).
- Remesurer les performances, mettre à jour les cinq README, la FAQ, `llms.txt` et les captures.
- Ajouter un script de vérification des chiffres documentés.
- Ajouter les tests unitaires de base (maths, arène, monde, parseur).
- Mettre en place la CI Windows minimale (build + tests).
- Figer une baseline de performance versionnée.

**Sortie :** build propre, tests verts, documentation cohérente, baseline enregistrée.

### Phase 1 — Renderer crédible (6 semaines)

**Objectif :** une image qui n'a plus honte à côté d'un moteur moderne.

- Colorimétrie linéaire, buffer HDR, tone mapping ACES, sRGB exact, dithering.
- Mipmaps, filtrage bilinéaire/trilinéaire, anisotrope.
- Depth 32 bits flottant ou 24 bits reverse-Z, biais par matériau.
- Anti-aliasing : FXAA puis MSAA 4×.
- Éclairage PBR Cook-Torrance, lumières multiples, normal mapping.
- Ombres cascadées + PCF.
- Post-process : bloom, SSAO simple, debug views.
- Images de référence et tests de performance.

**Sortie :** 40 images de référence, 60 fps à 720p sur la scène de référence, documentation du renderer à jour.

### Phase 2 — Plateformes et éditeur (8 semaines)

**Objectif :** une fenêtre native partout et un éditeur utilisable.

- Fenêtre X11 puis Wayland, fenêtre Cocoa.
- Entrées complètes (clavier, souris, manette), presse-papiers, drag-and-drop.
- Audio WASAPI/ALSA/CoreAudio, mixeur.
- UI immédiate, texte SDF, widgets.
- Éditeur : docking, hiérarchie, inspecteur, gizmos, undo/redo, play-in-editor.
- Templates de projet et CLI `apex new/build/run`.

**Sortie :** les trois jeux tournent sur les trois plateformes, l'éditeur édite et lance un projet, un nouveau venu crée un jeu en cinq minutes.

### Phase 3 — Assets, scène et scripting (8 semaines)

**Objectif :** un pipeline de contenu complet.

- Import PNG/TGA/QOI, glTF, WAV.
- Cuiseur incrémental, cache, manifeste, hot reload.
- Scène hiérarchique versionnée, prefabs, overrides.
- ECS archétypal, requêtes, événements.
- Physique déterministe, character controller.
- Animation squelettique, state machines.
- ApexScript : bytecode, bindings, hot reload, sandbox.

**Sortie :** un projet importe un modèle glTF animé, une texture, un son, les place dans une scène, les scripte et les recharge à chaud.

### Phase 4 — GPU, réseau et écosystème (12 semaines)

**Objectif :** élargir la portée sans casser le cœur.

- Backend D3D11, Vulkan, Metal.
- Parité visuelle CPU/GPU, fallback testé.
- Réseau optionnel (transport, snapshots, lockstep).
- Marketplace de templates et de plugins (optionnel).
- Documentation publique, tutoriels, exemples.
- Releases signées, installeurs, paquets.

**Sortie :** trois backends, trois plateformes, une release publique, une documentation complète, une communauté naissante.

### Jalons et critères de sortie globaux

| Jalon | Critère |
| --- | --- |
| M0 | Baseline mesurée, docs à jour, CI verte |
| M1 | 40 images de référence, PBR + ombres + AA, 60 fps 720p |
| M2 | Fenêtres natives 3 OS, éditeur utilisable, templates |
| M3 | glTF + textures + audio + scripting + physique |
| M4 | GPU 3 API, release publique, documentation complète |

### Risques et parades

| Risque | Probabilité | Impact | Parade |
| --- | --- | --- | --- |
| Dispersion des chantiers | Haute | Haut | Une phase à la fois, critères de sortie stricts |
| Performance CPU insuffisante | Moyenne | Haut | SIMD, tuiles, occlusion, résolution adaptative |
| Complexité des backends natifs | Haute | Moyen | CPU d'abord, GPU optionnel, fallback |
| Dérive de la documentation | Haute | Moyen | Script de vérification, docs générées |
| Manque de tests | Moyenne | Haut | CI obligatoire, images de référence, fuzzing |
| Surcharge de la CI | Moyenne | Moyen | Jobs parallèles, cache, runners dédiés |
| Attentes irréalistes | Moyenne | Moyen | Positionnement clair, communication factuelle |

### Ce qui fera la différence

1. **La cohérence.** Un moteur qui fait peu mais bien vaut mieux qu'un moteur qui fait tout à moitié.
2. **La preuve.** Des chiffres, des captures, des tests, des releases reproductibles.
3. **La lisibilité.** Un code que l'on peut lire en entier, une documentation qui explique le pourquoi.
4. **La communauté.** Des exemples, des templates, un canal de support, une gouvernance claire.
5. **La constance.** Un rythme de release régulier, des correctifs rapides, une feuille de route publique.

---

## 14. Prompt Pack : les prompts à donner à l'agent

Les prompts ci-dessous sont conçus pour être copiés tels quels. Chacun suppose que l'agent a lu la section correspondante du plan. Ils respectent les règles du projet : zéro dépendance tierce, C++20, `-Wall -Wextra -Werror`, pas d'allocation par frame, pas de commit sans demande, documentation mise à jour, vérification par build, tests et captures.

### Prompt 1 — Vérifier et figer l'état de référence

```text
Contexte : ApexCore, moteur C++20 sans dépendance, renderer CPU.
Objectif : figer un état de référence fiable après les corrections récentes.
Tâches :
1. Build propre : cmake --build build --clean-first -j4, zéro warning.
2. Exécuter ApexGameCheck et ApexSceneCheck, vérifier les codes de sortie.
3. Capturer Renderbud Drive, Renderbud Aim Trainer, Renderbud Platformer, ApexCore et Renderbud Editor avec APEX_OFFSCREEN=1 et APEX_SHOT.
4. Mesurer APEX_BENCH=200 sur les quatre scènes, trois passages, noter la charge machine.
5. Écrire les résultats dans un fichier baseline.txt daté.
Contraintes : ne pas modifier le code sauf un bug bloquant ; ne pas commiter.
Critères : build vert, tests verts, captures présentes, baseline écrite.
```

### Prompt 2 — Colorimétrie HDR et tone mapping

```text
Contexte : le renderer écrit en 8 bits avec une courbe sqrt approximative.
Objectif : passer à un pipeline linéaire HDR avec tone mapping.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h, src/core/engine.cpp, src/renderer/renderer.h.
Tâches :
1. Ajouter un buffer de couleur f32 (ou u16 half) alloué dans l'arène.
2. Convertir les textures en linéaire au chargement, générer les mipmaps en linéaire.
3. Appliquer un tone mapping ACES (Narkowicz) avec exposition réglable.
4. Remplacer sqrt par une conversion sRGB exacte (table 1024).
5. Ajouter un dithering ordonné avant la quantification 8 bits.
6. Ajouter un mode de debug pour visualiser le buffer linéaire.
Contraintes : zéro allocation par frame, zéro dépendance, -Werror.
Tests : mire de dégradé sans banding, sphère métallique continue, capture comparée.
Critères : images de référence mises à jour, bench sans régression > 10 %.
```

### Prompt 3 — Mipmaps et filtrage de texture

```text
Contexte : textures 64x64 procédurales, échantillonnage nearest, fondu vers la moyenne.
Objectif : mipmaps, filtrage bilinéaire, trilinéaire et anisotrope.
Fichiers : src/renderer/mesh.cpp, src/backend_cpu/cpu_raster.cpp, cpu_raster.h.
Tâches :
1. Générer une chaîne de mipmaps par texture, en linéaire.
2. Calculer les dérivées d'UV par pixel et choisir le niveau de mip.
3. Implémenter le filtrage bilinéaire et trilinéaire.
4. Ajouter l'anisotropie 2x à 16x pour les surfaces rasantes.
5. Supprimer le fondu vers la couleur moyenne et le boxFilter actuel.
6. Ajouter un biais de mip configurable par matériau.
Tests : route à 5° sans moiré, brique nette à 2 m et 40 m, capture avant/après.
Critères : aucune régression visuelle, coût mesuré < 15 % sur Renderbud Drive.
```

### Prompt 4 — Profondeur 32 bits et biais par matériau

```text
Contexte : profondeur u16 linéaire sur 250 m, biais spécifique à la route.
Objectif : profondeur robuste et biais générique.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h, src/renderer/renderer.h, src/core/camera.h.
Tâches :
1. Ajouter un depth buffer f32 (ou u32 reverse-Z) alloué dans l'arène.
2. Dériver near/far de la caméra, supprimer la constante 250.
3. Ajouter un polygon offset par matériau (facteur + unités).
4. Supprimer le biais codé en dur pour MeshId::Track.
5. Tester route/herbe, murs coplanaires, scène de 1 km.
Contraintes : mode u16 conservé en option basse mémoire.
Critères : aucun z-fighting visible, bench documenté, images de référence à jour.
```

### Prompt 5 — Anti-aliasing FXAA puis MSAA

```text
Contexte : aucune anti-aliasing, arêtes crénelées.
Objectif : FXAA par défaut, MSAA 4x en option.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h, src/core/engine.cpp.
Tâches :
1. Ajouter une passe FXAA en post-process (luminance, edges, blend).
2. Ajouter un mode MSAA 2x/4x avec résolution des échantillons.
3. Exposer un réglage qualité (off, fxaa, msaa2, msaa4).
4. Mesurer le coût de chaque mode sur les quatre scènes.
Tests : toit vu de près, caméra lente, captures comparées.
Critères : pas d'escalier visible en MSAA 4x, coût FXAA < 5 %, docs à jour.
```

### Prompt 6 — Éclairage PBR Cook-Torrance

```text
Contexte : éclairage Lambert/Phong, une seule lumière directionnelle.
Objectif : PBR GGX avec lumières multiples.
Fichiers : src/backend_cpu/cpu_raster.cpp, src/renderer/renderer.h, src/renderer/mesh.h, src/core/world.h.
Tâches :
1. Ajouter albédo, roughness, metallic, émissif par matériau.
2. Implémenter D_GGX, G_Smith, F_Schlick.
3. Ajouter un buffer de lumières (directionnelle, ponctuelles, spots) trié par influence.
4. Ajouter un terme ambiant ciel/sol et une occlusion simple.
5. Ajouter le normal mapping (tangentes générées au chargement).
6. Scène de référence : sphères roughness 0.05 à 1.0, métal et diélectrique.
Tests : comparaison à une référence Filament/Blender, écart < 5 % luminance.
Critères : captures validées, coût mesuré, documentation du modèle.
```

### Prompt 7 — Ombres cascadées

```text
Contexte : aucune ombre.
Objectif : shadow maps cascadées pour la lumière directionnelle, PCF.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h, src/renderer/renderer.h, src/core/camera.h.
Tâches :
1. Ajouter une passe shadow (depth only) avec 2 à 4 cascades.
2. Calculer les matrices de lumière et la sélection de cascade par pixel.
3. Ajouter PCF 3x3/5x5, biais pente + normal offset.
4. Ajouter un mode statique cuit pour les scènes immobiles.
5. Exposer résolution et qualité.
Tests : voiture sur la piste, colline sur l'herbe, pas d'acne ni peter-panning.
Critères : coût < 30 % du budget 720p, captures validées.
```

### Prompt 8 — Post-process et debug views

```text
Contexte : pas de post-process.
Objectif : bloom, SSAO simple, debug views.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h, src/core/engine.cpp.
Tâches :
1. Bloom : seuil, downsample 1/4 et 1/8, flou séparable, composition.
2. SSAO : échantillons en hémisphère, buffer de profondeur, flou.
3. Debug views : albédo, normales, profondeur, roughness, overdraw, wireframe.
4. Réglages qualité et activation par scène.
Tests : captures avant/après, coût mesuré.
Critères : effets désactivables, aucun artefact majeur, docs à jour.
```

### Prompt 9 — SIMD et quads 2×2

```text
Contexte : pixel loop scalaire, SSE2 utilisé seulement pour rcp.
Objectif : shading par quads 2x2 avec SSE2/AVX2.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h.
Tâches :
1. Introduire un type Vec4f portable (SSE2, AVX2, NEON, fallback scalaire).
2. Traiter les pixels par quads 2x2 dans rasterizeSpan.
3. Vectoriser le filtrage, le depth test et le shading plat.
4. Garder un chemin scalaire pour les cas non alignés.
5. Mesurer le gain par cœur sur les quatre scènes.
Contraintes : résultat identique au scalaire à 1 ULP près, pas de dépendance.
Critères : gain >= 1,5x sur les scènes remplies, tests de non-régression.
```

### Prompt 10 — Tuiles 64×64 et binning

```text
Contexte : bandes horizontales par thread, pas de binning.
Objectif : tuiles 64x64 et binning des triangles.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h.
Tâches :
1. Découper l'écran en tuiles 64x64.
2. Biner chaque triangle dans les tuiles qu'il couvre.
3. Traiter chaque tuile par un thread, dans l'ordre de soumission.
4. Garantir un résultat identique quel que soit le nombre de threads.
5. Mesurer le gain et la mémoire supplémentaire.
Critères : déterminisme bit-à-bit, gain >= 1,3x sur les scènes denses, tests.
```

### Prompt 11 — Occlusion culling Hi-Z

```text
Contexte : culling de frustum seulement.
Objectif : occlusion culling logiciel avec Hi-Z.
Fichiers : src/backend_cpu/cpu_raster.cpp, cpu_raster.h, src/renderer/renderer.cpp.
Tâches :
1. Rasteriser les occluders dans un buffer de profondeur basse résolution.
2. Construire une hiérarchie Hi-Z.
3. Tester les boîtes englobantes des occludees.
4. Exposer un mode debug et des compteurs.
5. Mesurer sur une scène urbaine de test.
Critères : gain >= 2x sur la scène de test, aucun objet visible manquant.
```

### Prompt 12 — Backend Direct3D 11

```text
Contexte : backend GPU absent, interface prête.
Objectif : backend D3D11 Windows.
Fichiers : src/backend_gpu/gpu_backend.cpp, gpu_backend.h, src/platform/window_win32.cpp.
Tâches :
1. Créer le device, le swap chain et les render targets.
2. Traduire les commandes en draws, buffers et textures.
3. Compiler des shaders HLSL simples (VS/PS) pour les matériaux.
4. Gérer le resize, le device perdu et le fallback CPU.
5. Tester les trois jeux et les images de référence.
Critères : fenêtre GPU stable, parité visuelle à 3 %, fallback testé.
```

### Prompt 13 — Backend Vulkan

```text
Contexte : backend GPU D3D11 existant, Linux sans fenêtre native.
Objectif : backend Vulkan Linux/Windows.
Fichiers : src/backend_gpu/gpu_backend.cpp, gpu_backend.h, src/platform/window_x11.cpp.
Tâches :
1. Instance, device, swap chain, render pass, pipelines.
2. Buffers, textures, descriptors, command buffers.
3. Synchronisation, resize, validation layers en debug.
4. Fallback CPU si Vulkan absent.
5. Tests sur Linux et Windows.
Critères : trois jeux stables, validation sans erreur, parité visuelle.
```

### Prompt 14 — Backend Metal

```text
Contexte : backend GPU D3D11/Vulkan, macOS sans fenêtre native.
Objectif : backend Metal et fenêtre Cocoa.
Fichiers : src/backend_gpu/gpu_backend.cpp, gpu_backend.h, src/platform/window_cocoa.mm.
Tâches :
1. NSWindow, NSView, CAMetalLayer.
2. Device, command queue, pipelines, buffers, textures.
3. Traduction des commandes, synchronisation, resize.
4. Fallback CPU.
5. Tests sur macOS.
Critères : trois jeux stables, parité visuelle, fallback testé.
```

### Prompt 15 — Fenêtre X11

```text
Contexte : Linux compile en hors écran seulement.
Objectif : fenêtre X11 native.
Fichiers : src/platform/window_x11.cpp, window.h, CMakeLists.txt.
Tâches :
1. Ouvrir un display, créer une fenêtre, choisir un visual 32 bits.
2. Créer un buffer partagé (XImage ou SHM) et blitter.
3. Gérer les événements clavier, souris, resize, close.
4. Gérer le DPI et le plein écran.
5. Tester ApexCore, Renderbud Drive, Renderbud Editor.
Critères : fenêtre stable, entrées correctes, pas de fuite, fallback offscreen.
```

### Prompt 16 — Fenêtre Wayland

```text
Contexte : fenêtre X11 existante.
Objectif : fenêtre Wayland native avec fallback X11.
Fichiers : src/platform/window_wayland.cpp, window.h, CMakeLists.txt.
Tâches :
1. Connexion au compositor, xdg-shell, surface, buffer partagé.
2. Entrées clavier/souris, resize, close, DPI.
3. Gestion du frame callback et du blit.
4. Détection automatique Wayland/X11.
5. Tests sur GNOME/KDE.
Critères : fenêtre stable, entrées correctes, fallback X11, pas de fuite.
```

### Prompt 17 — Audio WASAPI/ALSA/CoreAudio

```text
Contexte : aucun audio.
Objectif : backend audio natif et mixeur.
Fichiers : src/audio/audio.h, src/audio/audio.cpp, src/platform/audio_win32.cpp, audio_linux.cpp, audio_macos.cpp.
Tâches :
1. Interface AudioBackend (open, write, close, latency).
2. WASAPI partagé, ALSA/PipeWire, CoreAudio.
3. Mixeur : bus, volumes, mute, effets simples.
4. Sources 2D/3D, atténuation, panning.
5. Thread audio et ring buffer sans lock.
Tests : son 3D, changement de périphérique, pas de clic.
Critères : latence < 40 ms, pas de blocage du jeu, fallback null.
```

### Prompt 18 — UI immédiate et texte SDF

```text
Contexte : HUD dessiné par GDI, pas d'UI portable.
Objectif : UI immédiate, layout flexbox, texte SDF.
Fichiers : src/ui/ui.h, ui.cpp, src/backend_cpu/cpu_raster.cpp.
Tâches :
1. Contexte UI, IDs stables, état persistant.
2. Layout ligne/colonne, grow/shrink, padding, gap.
3. Widgets : bouton, label, champ, slider, checkbox, liste, onglets.
4. Atlas SDF pour la police, rendu net.
5. Entrées clavier/souris/manette, focus.
Tests : menu complet, navigation clavier, captures.
Critères : UI utilisable dans les jeux et l'éditeur, pas de fuite.
```

### Prompt 19 — Scène hiérarchique et ECS

```text
Contexte : liste plate d'entités.
Objectif : hiérarchie, composants, prefabs, scènes versionnées.
Fichiers : src/core/world.h, world.cpp, src/scene/*.
Tâches :
1. Entity générationnel, parent/enfant, transforms locaux/mondiaux.
2. Composants typés, requêtes, command buffer.
3. Prefabs, overrides, instanciation.
4. Format .apex v2 texte + .apxs binaire.
5. Migration des trois jeux.
Tests : round-trip, 10 000 entités, hiérarchie, prefabs.
Critères : jeux sans régression, scène sauvegardée/rechargée à l'identique.
```

### Prompt 20 — Pipeline d'assets et glTF

```text
Contexte : meshes cuits dans le binaire, pas d'import.
Objectif : import PNG/TGA/QOI, glTF, WAV, cuiseur incrémental.
Fichiers : src/assets/*, src/tools/cook.cpp, CMakeLists.txt.
Tâches :
1. Décodeurs PNG (zlib), TGA, QOI, WAV.
2. Parseur glTF 2.0 (JSON + buffers), meshes, matériaux, textures, animations.
3. Cuiseur : validation, mipmaps, tangentes, cache, manifeste.
4. Hot reload des assets.
5. CLI apex cook.
Tests : modèle glTF animé, texture PNG, son WAV, fichier corrompu.
Critères : import fiable, cache incrémental, erreurs claires.
```

### Prompt 21 — Physique déterministe

```text
Contexte : physique maison par jeu.
Objectif : physique 2D/3D déterministe.
Fichiers : src/physics/*.
Tâches :
1. Colliders boîte, sphère, capsule, mesh statique.
2. Rigid bodies, contraintes, solveur itératif.
3. Broadphase grille/BVH, narrowphase GJK/EPA.
4. Character controller, raycasts, triggers.
5. Tests de scénarios reproductibles.
Critères : déterminisme à threads fixés, pas de tunneling, jeux migrés.
```

### Prompt 22 — Animation squelettique

```text
Contexte : animation par rotation d'entités.
Objectif : clips, squelettes, blending, state machines.
Fichiers : src/animation/*.
Tâches :
1. Clips de keyframes, interpolation.
2. Squelettes, skinning CPU SIMD.
3. Blending, layers, masques.
4. State machines, événements, root motion.
5. Import glTF.
Tests : personnage animé, transitions, capture.
Critères : 60 fps avec 50 personnages, pas de popping.
```

### Prompt 23 — ApexScript

```text
Contexte : gameplay en C++ uniquement.
Objectif : langage bytecode, bindings, hot reload.
Fichiers : src/script/*.
Tâches :
1. Lexer, parser, compilateur bytecode.
2. VM déterministe, types simples, tables.
3. Bindings monde, entités, entrées, audio, UI.
4. Hot reload, sandbox, erreurs localisées.
5. Tests unitaires et exemples.
Critères : script de gameplay complet, rechargement sans perte d'état.
```

### Prompt 24 — Éditeur : docking, inspecteur, gizmos

```text
Contexte : éditeur Win32 basique.
Objectif : éditeur multiplateforme utilisable.
Fichiers : src/editor/*, src/ui/*.
Tâches :
1. Docking, onglets, layouts sauvegardés.
2. Hiérarchie, inspecteur, multi-sélection.
3. Gizmos translation/rotation/échelle, snap.
4. Undo/redo par commandes.
5. Play-in-editor, hot reload.
Tests : édition de scène, sauvegarde, retour play/edit.
Critères : éditeur stable sur 3 OS, actions couvertes par undo.
```

### Prompt 25 — CLI, templates et packaging

```text
Contexte : build manuel, pas de CLI ni de templates.
Objectif : apex new/build/run/cook/check/bench/shot/package.
Fichiers : src/tools/*, templates/*, packaging/*.
Tâches :
1. Parser d'arguments, aide, codes de sortie, --json.
2. Templates 2D, 3D, vide.
3. Packaging Windows (ZIP + installeur), Linux (DEB/TGZ), macOS (ZIP/DMG).
4. Vérification post-build : le projet template compile et tourne.
Tests : apex new puis build puis run sur les trois OS.
Critères : parcours complet en moins de 5 minutes, docs à jour.
```

### Prompt 26 — Tests, CI et images de référence

```text
Contexte : les checkers existants (ApexToolsCheck, ApexGameCheck, ApexSceneCheck, ApexSceneV2Check, ApexEditorCheck, ApexUiCheck, ApexAnimationCheck, ApexScriptCheck, ApexPhysicsCheck, ApexAssetCheck) et CTest sont la base ; la CI n'est pas complète.
Objectif : pyramide de tests verte sur 3 OS et images de référence tolérantes.
Fichiers : tests/*, src/**/*Check.cpp, .github/workflows/*, CMakeLists.txt, tools/check_docs.py.
Tâches :
1. Partir des checkers existants + CTest : ajouter les tests crosshair (pixels centraux, contour), saut atteignable (apex et portée de chaque plateforme Platformer et template 2D), collisions Drive (caisse, vibreur, bord, glissement, perte de vitesse, pas de traversée), interpolation caméra (onFrame, alpha) et cible Drive 140–160 fps.
2. Images de référence CPU et comparaison tolérante (seuil par pixels différents) pour Aim, Drive, Platformer et l'éditeur.
3. CI Windows MSYS2, Linux et macOS : build Release -Wall -Wextra -Werror, CTest, sanitizers, fuzzing du parseur de scène.
4. Rapport de vérification publié (artefacts : résultats CTest, captures, bench).
Critères : CI verte sur les trois OS, régression visuelle ou règle cassée détectée, rapport publié.
```

### Prompt 27 — Vérification de la documentation

```text
Contexte : README, FAQ et llms.txt contiennent des chiffres et des descriptions qui dérivent ; la version passe de v1.2.0 à v1.3.0.
Objectif : une documentation vérifiée automatiquement.
Fichiers : README*.md, FAQ.md, llms.txt, baseline.txt, tools/check_docs.py.
Tâches :
1. Extraire les mesures du dernier bench (ms et fps).
2. Comparer avec les valeurs documentées dans README, FAQ et llms.txt (tolérance 10 %).
3. Vérifier la version (v1.2.0 -> v1.3.0), les 10 nœuds du pistolet, les UV, les captures docs/ et les fichiers templates/.
4. Échouer avec un message clair si une valeur est obsolète.
5. Intégrer le script au build et à la CI.
Critères : script vert, docs cohérentes avec le bench, captures régénérées.
```

### Prompt 28 — Release et distribution

```text
Contexte : release v1.2.0 publiée comme base (assets Windows/Linux/macOS) ; la prochaine release est v1.3.0.
Objectif : release v1.3.0 reproductible et signée (signature optionnelle).
Fichiers : CMakeLists.txt, CHANGELOG.md, packaging/*, .github/workflows/*, docs/.
Tâches :
1. Version SemVer v1.3.0 et CHANGELOG (correctifs gameplay, onFrame, éditeur Code + animations, perf Drive).
2. Builds reproductibles (SOURCE_DATE_EPOCH, ordre déterministe, hash).
3. Paquets Windows ZIP + Setup avec raccourcis Renderbud et Renderbud Aim Trainer, Linux DEB/TGZ, macOS ZIP/DMG, SHA256SUMS.
4. Signature optionnelle et notes de version avec captures.
5. Publication GitHub Releases avec assets, sommes de contrôle et captures.
Critères : release installable sur les trois OS, hash vérifiables, notes claires.
```

### Prompt 29 — Audit de performance

```text
Contexte : Renderbud Drive mesuré à ~4,7 ms / 210 fps en 640×360, 4 threads, Release ; objectif ≥140 fps (140–160) à 640×360 CPU 4 threads.
Objectif : tenir la cible Drive et ≥60 fps pour les autres jeux, documenter les limites.
Fichiers : src/backend_cpu/*, src/core/engine.cpp, src/games/Drive.cpp, src/games/game_logic.*, tools/bench.cpp, baseline.txt.
Tâches :
1. Profiler par phase (build, ombres, shading, FXAA, overlay, présentation), par matériau et par tuile via APEX_PROFILE=1 et apex bench.
2. Mesurer la matrice ombres/AA/PBR sur Drive : défaut, APEX_SHADOWS=0, APEX_SHADOW_QUALITY=low + APEX_SHADOW_RES=512, APEX_AA=off, APEX_AA=msaa4, APEX_SHADOW_BAKE=1.
3. Optimiser les postes dominants (bake/cache ombres statiques, shading PBR/ombres, overdraw du sol, qualité par défaut de Drive) sans régression visuelle ; SIMD/tuiles/occlusion/early-Z/LOD si utiles.
4. Documenter les gains et les limites ; mettre à jour baseline.txt et les docs.
Critères : Drive ≥140 fps (140–160) à 640×360 CPU 4 threads ; autres jeux ≥60 fps ; limites documentées avec mesures ; baseline à jour.
```

### Prompt 30 — Audit final et plan de suite

```text
Contexte : fin du lot correctifs gameplay, smoothness, éditeur Code + animations et perf Drive.
Objectif : audit final et priorités de la suite.
Tâches :
1. Vérifier crosshair Aim, collisions Drive (caisse/vibreur/bord), saut Platformer et template 2D, smoothness interpolé (onFrame + alpha), Drive 140–160 fps.
2. Vérifier l'éditeur : panneau Code C++ (onglets .cpp/.apex/.apexscript, édition, coloration, Ctrl+S, undo/redo, F5 build + erreurs) et panneau Animation (clips, timeline, clés, play/pause/boucle/scrub, aperçu viewport, commandes annulables, sauvegarde/rechargement .apex v2 ; édition squelettique glTF complète hors lot, module existant conservé).
3. Vérifier tests verts sur les trois OS, docs vérifiées (tools/check_docs.py), release v1.3.0 avec hashes.
4. Lister les écarts et les risques, proposer les priorités de la phase suivante (skinning squelette glTF, backend GPU/Vulkan, etc.).
5. Ne rien commiter sans demande.
Critères : rapport clair, écarts assumés, prochaine étape définie.
```

---

## 15. Cap AAA : constat, jalons et prompts 31–44

### 15.1 Constat vérifié dans le dépôt

Un audit externe résume les obstacles vers le AAA ainsi : le renderer ne fait que 20 % du travail, la physique se limite aux AABB, il n'y a ni audio, ni IA, ni réseau, la mémoire est fixe sans streaming, et les artistes n'ont aucun outil (modèles cuits en C++, textures 64×64, animation de boîtes, shaders figés). Ce constat est en partie faux pour le dépôt actuel. Le tableau ci-dessous sépare ce qui existe déjà, ce qui manque vraiment et ce qui reste hors de portée.

| Affirmation de l'audit externe | Ce qui existe déjà dans le dépôt | Ce qui manque vraiment |
| --- | --- | --- |
| Le renderer est le seul vrai morceau | Rasteriseur CPU tuilé et multithread, HDR linéaire, ACES, PBR Cook-Torrance, normal maps, ombres cascadées, FXAA/MSAA, bloom, SSAO, patchs de Bézier ; backends D3D11, Vulkan et Metal avec le même command buffer et repli CPU | La boucle `Engine` ne dessine que les maillages intégrés et 8 textures procédurales de 64 px. Le rendu importé n'est pas branché. Pipeline forward fixe : 16 lumières éclairées par pixel, une seule ombre directionnelle, pas de shader personnalisé, pas de ray tracing |
| Physique limitée aux AABB et à la voiture | Module de physique déterministe à pas fixe : GJK/EPA, boîtes, sphères, capsules, maillages statiques, contraintes distance/hinge/slider/fixed, triggers, raycasts, character controller, broadphase grille/BVH | Pas de colliders composés, ni ragdoll, ni fracturation, ni tissu. Le module n'est pas relié à la boucle du moteur ni aux composants de scène |
| Zéro moteur audio | Mixeur logiciel : bus Master/Music/Sfx/Voice/Ui, effets (filtre, drive, delay, réverbération), voix 2D et 3D spatialisées, backends WASAPI/ALSA/CoreAudio et backend nul, anneaux sans verrou | Pas de streaming long pour la musique, ni d'occlusion ou de Doppler avancés. L'audio n'est pas utilisé par les jeux actuels |
| Pas d'IA et pas de réseau | ApexScript (VM bytecode, bindings monde/entrée/audio/UI, hot reload, sandbox) | Aucun module de navigation, d'agents ou de réseau |
| Mémoire fixe, aucun streaming | Arène allouée une fois, zéro allocation par frame, `World::kMaxEntities = 16384`, scènes v2 texte/binaire, prefabs | Une seule arène et un monde unique : pas de cellules, pas de chargement asynchrone, pas de déchargement, pas de budget mémoire par zone |
| Les artistes ne peuvent rien faire | Import glTF 2.0/GLB avec squelettes et animations, PNG/TGA/QOI/WAV, cuiseur incrémental avec manifeste, formats cuits `.apxb/.apxt/.apxa`, bibliothèque squelette/skinning SIMD/blend/state machine/root motion, éditeur docké avec panneaux Console/Code/Animation (clés de transformation) | `Engine` ne dessine ni modèle cuit ni maillage skiné, et les textures runtime restent l'atlas fixe. Pas d'Asset panel, pas de timeline squelettique, pas de machine à états éditable, pas de terrain, pas de matériaux paramétrables ni de shaders personnalisés |
| Il suffit d'ajouter du ray tracing et des millions de polygones | — | Ce n'est pas la cible. Un rasteriseur à 4 threads sur un portable de référence ne peut pas tenir cela à 60 fps. Le chemin GPU est la voie d'échelle ; le CPU reste la référence de secours |

**Cible réaliste.** Renderbud ne doit pas chercher à battre Unreal. La cible est un moteur crédible pour des jeux **AA stylisés / indépendants en 3D** et pour des **jeux de simulation profonde** (stratégie, usine, essaims de milliers d'unités). Le CPU reste le mode par défaut et la référence de test ; les backends GPU portent les scènes plus lourdes. Chaque promesse doit être mesurée sur une machine nommée, avec un protocole reproductible.

### 15.2 Règles et hors-périmètre

Règles non négociables, identiques au reste du plan :

- C++20, `-fno-exceptions`, `-fno-rtti`, `-Wall -Wextra -Werror`, zéro dépendance tierce au runtime (API système uniquement).
- Le CPU est le mode par défaut. Le GPU est une accélération optionnelle avec repli CPU et parité vérifiée.
- Zéro allocation par frame dans la boucle. Toute capacité est fixée ou arène allouée au démarrage.
- Pas de commit ni de push sans demande explicite.
- Un prompt se termine par un build propre, des tests verts, une capture relue et une mise à jour de la documentation.

Hors-périmètre explicite de cette feuille de route :

1. **Géométrie virtualisée type Nanite et éclairage global type Lumen.** Trop coûteux en temps et en mémoire, et incompatible avec la cible CPU 4 threads.
2. **Ray tracing temps réel.** Demande des extensions GPU dédiées et un chemin logiciel de secours ; ce n'est pas la priorité tant que le rendu PBR rastérisé n'est pas relié aux assets et aux outils.
3. **Remplacement complet d'un outil DCC (Blender, Maya).** Renderbud n'écrit pas de modeleur 3D généraliste ; il consomme des assets glTF et fournit des outils ciblés (terrain, matériaux, animation, scène).
4. **Compilation de shaders au runtime et éditeur de graphe de shaders.** Le pipeline est figé et ne compile aucun shader. Un graphe personnalisé demanderait un compilateur par backend (D3D11, Vulkan, Metal) plus un interpréteur CPU, ce qui contredit la règle « aucun shader compilé au lancement ». On propose à la place des **matériaux paramétrables et des préréglages** (feuillage, eau, émissif, verre).
5. **Tissu et corps mous.** Le ragdoll rigide et la fracturation pré-calculée entrent dans le périmètre ; le tissu et les corps mous demandent un solveur dédié et viendront plus tard s'ils sont justifiés.
6. **Un AAA photoréaliste à plusieurs centaines d'artistes.** Le plan construit une base technique et des outils crédibles, pas une équipe ni un budget de production AAA.

### 15.3 Phases, prompts et portes de sortie

On ne passe pas à la phase suivante tant que tous ses prompts et sa porte de sortie ne sont pas verts.

| Phase | Prompts | Objectif | Porte de sortie mesurable |
| --- | --- | --- | --- |
| P1 — Intégration runtime | 31–33 | `Engine` dessine les modèles et textures cuits et les personnages skinés ; physique, scripts et assets sont branchés sur le pas fixe | `ApexRuntimeAssetCheck`, `ApexRuntimeAnimCheck` et `ApexServicesCheck` verts ; capture d'un modèle cuit et d'un personnage animé ; checkers et jeux existants verts |
| P2 — Échelle et streaming | 34–35 | Streaming de cellules avec chargement asynchrone et budget mémoire ; benchmark de simulation déterministe à 50 000 unités | `ApexStreamCheck` (monde total > 100 000 entités, plafond résident respecté, chargement/déchargement) et `ApexSimCheck` verts ; temps et mémoire mesurés dans `baseline.txt` |
| P3 — Systèmes de jeu | 36–38 | Colliders composés, ragdoll, fracturation ; navigation et agents ; réseau UDP avec snapshots et serveur headless | `ApexPhysicsCheck`, `ApexNavCheck` et `ApexNetCheck` verts ; déterminisme prouvé ; test loopback ; zéro régression |
| P4 — Outils artistes | 39–42 | Asset panel, timeline squelettique et machine à états, textures/matériaux paramétrables, terrain | `ApexEditorCheck`, `ApexMaterialCheck` et `ApexTerrainCheck` verts ; captures éditeur et terrain relues |
| P5 — Échelle et sortie | 43–44 | LOD, culling, batching et scène de stress ; tranche verticale `RenderbudShow`, CTest, CI, docs et audit | `ApexStress` mesuré (CPU et GPU si disponible) ; `RenderbudShow` tourne et s'ouvre dans l'éditeur ; CTest vert ; `baseline.txt` et README à jour ; limites chiffrées |

### 15.4 Prompt Pack : cap AAA (prompts 31–44)

Les prompts suivants reprennent le format des prompts 26–30 : contexte, objectif, contraintes, fichiers, tâches, vérification, critères et rapport. Chaque prompt est autosuffisant et doit être exécuté dans l'ordre. Les chemins sont relatifs à la racine du dépôt. Sauf mention contraire, compiler avec `export PATH="/c/msys64/ucrt64/bin:$PATH"; cmake --build build --target <cible> -j 4`.

### Prompt 31 — Registre d'assets runtime et rendu des modèles cuits

```text
Contexte : le dépôt importe et cuit des modèles glTF (.apxb), textures (.apxt) et sons (.apxa), mais Engine ne dessine que les maillages intégrés et l'atlas procédural de 8 textures 64 px.
Objectif : charger, référencer et dessiner les assets cuits dans le monde, sans allocation par frame.
Contraintes : C++20, -fno-exceptions, -fno-rtti, -Wall -Wextra -Werror, zéro dépendance tierce, CPU référence, aucun commit/push.
Fichiers : include/apex/Renderbud.h, src/assets/*, src/renderer/renderer.*, src/renderer/mesh.*, src/core/world.*, src/core/engine.cpp, src/scene/scene_format.cpp, CMakeLists.txt, src/games/ ou src/demo/.
Tâches :
1. Créer un registre d'assets runtime (handles stables, comptage de références, cache par chemin, chargement de .apxb/.apxt, erreur claire si absent ou corrompu, rechargement à chaud sans casser les handles).
2. Ajouter un chemin de dessin pour les meshes importés : sous-maillages, matériau PBR (baseColor, metallic, roughness, emissive, double-sided), texture importée avec ses mips. Le command buffer et les backends CPU/GPU gardent le même format de commande.
3. Ajouter une référence d'asset dans World et dans scene_format (texte et binaire, rétrocompatible avec les scènes existantes) ; exposer une méthode de spawn d'un modèle cuit ; garder les maillages intégrés.
4. Utiliser un modèle glTF cuit dans la démo ou un jeu, avec capture de contrôle.
5. Ajouter ApexRuntimeAssetCheck à CMakeLists.txt : chargement, handles, spawn, round-trip scène, asset manquant, contrôle d'absence d'allocation par frame.
Vérification : cmake --build build --target ApexRuntimeAssetCheck ApexSceneV2Check Renderbud -j 4 ; ./build/ApexRuntimeAssetCheck.exe ; ./build/ApexSceneV2Check.exe ; capture APEX_SHOT=... APEX_SHOT_FRAMES=... puis PNG relu dans docs/.
Critères : modèle cuit visible avec bonne texture et bon matériau en CPU (et backend GPU s'il existe), tests verts, zéro warning, aucune régression des jeux et checkers existants.
Rapport : fichiers modifiés, commandes, résultats, limites, mesures, aucun commit.
```

### Prompt 32 — Animation squelettique dans le runtime

```text
Contexte : l'import glTF, le squelette, le skinning CPU SIMD, le blend et la machine à états existent dans la bibliothèque d'animation, mais Engine ne dessine aucun personnage skiné.
Objectif : lier un squelette, des clips et une machine à états à une entité du monde, et dessiner le maillage skiné à chaque frame.
Contraintes : déterministe au pas fixe, zéro allocation par frame, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : include/apex/Renderbud.h, src/animation/*, src/assets/*, src/renderer/*, src/core/world.*, src/core/engine.cpp, src/scene/components.h, CMakeLists.txt.
Tâches :
1. Ajouter un composant ou un registre runtime d'animation par entité : squelette, clips, pose courante, machine à états optionnelle, drapeau de boucle et vitesse.
2. À chaque pas fixe, avancer la machine à états et calculer la pose ; au rendu, produire les positions et normales skinées (skinMeshCPU existant) dans un buffer préalloué et le convertir en sommets dessinables par le command buffer.
3. Mettre à jour la boîte englobante utilisée pour le culling à partir des positions skinées, sans allocation par frame.
4. Brancher les événements d'animation (Clip, StateEnter, StateExit) sur des rappels simples, et appliquer le root motion via le déplacement de l'entité.
5. Ajouter ApexRuntimeAnimCheck : pose sans animation, clip en boucle, transition de machine à états, root motion, événement, déterminisme à 1 et 4 threads, temps de skinning.
6. Utiliser un personnage glTF cuit dans une démo ou une scène de test, avec capture de contrôle.
Vérification : cmake --build build --target ApexRuntimeAnimCheck ApexAnimationCheck Renderbud -j 4 ; ./build/ApexRuntimeAnimCheck.exe ; ./build/ApexAnimationCheck.exe ; capture APEX_SHOT relue.
Critères : personnage skiné animé et visible, transitions correctes, tests verts, zéro warning, pas de régression des checkers existants.
Rapport : fichiers, commandes, résultats, mesures, limites, aucun commit.
```

### Prompt 33 — Pont entre Engine et les services (physique, script, assets)

```text
Contexte : la physique, les scripts, l'audio, l'UI et les assets existent comme modules, mais la boucle de Engine ne les orchestre pas avec le monde et les composants de scène.
Objectif : brancher ces services sur le pas fixe de Engine dans un ordre déterministe, sans casser l'API jeu actuelle.
Contraintes : ordre fixe reproductible, aucune allocation par frame, API publique minimale, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : include/apex/Renderbud.h, src/core/engine.cpp, src/core/world.*, src/physics/*, src/script/*, src/assets/*, src/scene/components.h, CMakeLists.txt.
Tâches :
1. Définir l'ordre du pas fixe : entrées → physique → synchronisation des transformations de scène → scripts → animation → audio (listener caméra). Documenter cet ordre dans Renderbud.h.
2. Ajouter un pont scène ↔ physique : les composants Collider créent et mettent à jour des corps dans un PhysicsWorld optionnel ; les corps dynamiques réécrivent les transformations des entités ; les triggers remontent des événements aux scripts.
3. Ajouter un hôte de scripts optionnel dans Engine (chargement, update au pas fixe, hot reload) et le sondage du rechargement des assets cuits, sans bloquer la frame.
4. Exposer ces services via des accesseurs optionnels (physics(), scripts(), assets()) sans changer les callbacks Game existants.
5. Ajouter ApexServicesCheck : création/suppression de corps, synchronisation transform, trigger vers script, ordre déterministe, hot reload, arrêt propre ; vérifier que ApexPhysicsCheck, ApexScriptCheck, ApexGameCheck et ApexEditorCheck restent verts.
Vérification : cmake --build build --target ApexServicesCheck ApexPhysicsCheck ApexScriptCheck ApexGameCheck ApexEditorCheck -j 4 ; exécuter les cinq checkers ; lancer un jeu avec APEX_BENCH=200.
Critères : services intégrés et optionnels, tests verts, zéro warning, aucune régression de performance ou de comportement des jeux.
Rapport : ordre du pas fixe, fichiers, commandes, résultats, limites, aucun commit.
```

### Prompt 34 — Streaming de cellules et chargement asynchrone

```text
Contexte : un seul monde, une seule arène et 16 384 entités maximum ; tout est chargé au démarrage. Un grand monde doit pouvoir dépasser largement cette limite sans tout garder en mémoire.
Objectif : un système de streaming par cellules, chargé sur un thread de fond, avec budget mémoire et déchargement automatique.
Contraintes : zéro allocation par frame sur le chemin stable, ordre des entités visible indépendant du moment d'arrivée des chargements, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : src/scene/streaming.h, src/scene/streaming.cpp, src/scene/scene_format.*, src/core/world.*, src/assets/*, CMakeLists.txt, docs/.
Tâches :
1. Définir une cellule (limites, fichier de scène ou asset cuit, ensemble d'entités, dépendances) et un format texte/binaire simple, compatible avec le format de scène v2.
2. Créer un StreamingWorld : grille de cellules, rayon de chargement, file de requêtes, un thread de chargement qui lit et cuit les cellules/assets hors du thread principal, et une passation sans verrou vers le thread principal (budget d'entités appliquées par frame).
3. Gérer les handles d'assets avec comptage de références, le rechargement et le déchargement des cellules sorties du rayon, et une capacité résidente plafonnée par `World::kMaxEntities`.
4. Ajouter ApexStreamCheck : monde généré de plus de 100 000 entités réparties en cellules, déplacement d'une caméra le long d'un trajet, comparaison de l'état résident avec un chargement synchrone de référence, pic mémoire, temps de chargement, absence d'allocation par frame en régime stable.
5. Documenter les limites (taille de cellule, budget, comportement si le disque est lent) et mettre à jour baseline.txt.
Vérification : cmake --build build --target ApexStreamCheck ApexSceneV2Check -j 4 ; ./build/ApexStreamCheck.exe ; ./build/ApexSceneV2Check.exe.
Critères : plus de 100 000 entités traversées, jamais plus de 16 384 résidentes, état identique à la référence synchrone, tests verts, chiffres reportés dans baseline.txt.
Rapport : conception, fichiers, commandes, mesures, limites, aucun commit.
```

### Prompt 35 — Benchmark de simulation profonde (50 000 unités)

```text
Contexte : la force de Renderbud pour la stratégie et la simulation est la boucle déterministe à 60 Hz et les tableaux plats ; il manque un module et un banc d'essai pour des dizaines de milliers d'unités.
Objectif : un module de simulation léger et déterministe (unités, projectiles, machines) avec hachage spatial, mesuré à 50 000 unités.
Contraintes : déterminisme à nombre de threads fixé, zéro allocation dans la boucle, aucune dépendance au rendu, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : src/sim/ (nouveaux), CMakeLists.txt, src/script/bindings.* (optionnel), docs/, baseline.txt.
Tâches :
1. Créer un module de simulation en tableaux de structures : positions, vitesses, équipe, points de vie, ordres ; file d'ordres par tick ; hachage spatial pour les requêtes de voisinage et les collisions simples.
2. Implémenter un scénario de bataille ou d'usine avec 50 000 unités, projectiles et interactions locales, avançant à pas fixe 1/60 s.
3. Ajouter ApexSimCheck : deux exécutions donnent un état final identique bit à bit ; test à 1 thread et à nombre de threads fixé ; mesure du temps par pas (moyenne, médiane, pire) et de la mémoire.
4. Documenter la cible : un pas de simulation ≤ 8 ms sur la machine de test laisse le budget du rendu ; si la cible n'est pas atteinte, documenter le chiffre réel et les limites.
Vérification : cmake --build build --target ApexSimCheck -j 4 ; ./build/ApexSimCheck.exe ; chiffres dans baseline.txt.
Critères : 50 000 unités simulées de façon déterministe, tests verts, temps et mémoire mesurés et documentés.
Rapport : scénario, fichiers, commandes, mesures, limites, aucun commit.
```

### Prompt 36 — Physique : colliders composés, ragdoll et fracturation

```text
Contexte : la physique gère les convexes simples, les contraintes et le character controller, mais pas les personnages ragdoll ni les objets destructibles.
Objectif : ajouter les colliders composés, le ragdoll construit depuis un squelette et la fracturation par échange de pièces pré-calculées.
Contraintes : déterminisme à nombre de threads fixé, pas de dépendance tierce, C++20, -Wall -Wextra -Werror.
Fichiers : src/physics/shape.*, src/physics/physics_world.*, src/physics/character.*, src/animation/*, CMakeLists.txt.
Tâches :
1. Ajouter les formes composées (liste de sous-formes locales) : boîte englobante, test de contact, raycast et calcul de masse/inertie.
2. Ajouter un utilitaire ragdoll : depuis un squelette, créer un corps par os, une contrainte par articulation et un mappage os ↔ corps ; appliquer une impulsion et lire la pose.
3. Ajouter la fracturation pré-calculée : une entité cassable référence des pièces cuites ; au-delà d'un seuil d'impulsion, elle disparaît et les pièces deviennent des corps dynamiques avec vitesses héritées.
4. Étendre ApexPhysicsCheck : chute d'un composé, stabilité d'un ragdoll, seuil de fracture, déterminisme à 1 et 4 threads, nombre de contacts et temps.
Vérification : cmake --build build --target ApexPhysicsCheck -j 4 ; ./build/ApexPhysicsCheck.exe.
Critères : nouveaux scénarios déterministes verts, aucune régression des scénarios existants, zéro warning.
Rapport : fichiers, commandes, résultats, limites (tissu hors périmètre), aucun commit.
```

### Prompt 37 — Navigation et agents IA

```text
Contexte : aucun module de navigation ou d'IA n'existe. Les jeux de stratégie et les jeux stylisés ont besoin de déplacement d'agents sur des grilles ou des maillages.
Objectif : un module de navigation déterministe (grille ou navmesh simplifié), recherche de chemin et évitement local d'agents.
Contraintes : zéro allocation dans la boucle de pas fixe (capacités préallouées), C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : src/nav/ (nouveaux), src/physics/physics_world.* (lecture des colliders statiques), CMakeLists.txt, docs/.
Tâches :
1. Construire une grille de navigation à partir des colliders statiques d'un PhysicsWorld (cellules bloquées, pentes, taille de cellule configurable), avec construction d'un navmesh simple à partir des composantes connexes.
2. Implémenter A* déterministe avec tas binaire et lissage par line-of-sight, puis un agent (position, vitesse, rayon, chemin) avec séparation locale et évitement d'obstacles.
3. Préallouer les tampons de requête et de chemin ; gérer les demandes en attente et le nombre maximal d'agents.
4. Ajouter ApexNavCheck : couloir avec obstacle, contournement, cible inatteignable, 256 agents autour d'un obstacle sans chevauchement, déterminisme, temps de construction et de requête.
Vérification : cmake --build build --target ApexNavCheck -j 4 ; ./build/ApexNavCheck.exe ; chiffres dans baseline.txt.
Critères : chemins valides, agents déterministes, tests verts, limites documentées.
Rapport : conception, fichiers, commandes, mesures, limites, aucun commit.
```

### Prompt 38 — Réseau : transport UDP, snapshots et serveur headless

```text
Contexte : aucun réseau n'existe. Un module optionnel est nécessaire pour le multijoueur et les tests de synchronisation, sans bibliothèque tierce.
Objectif : transport UDP sur sockets système, paquets binaires bornés, canaux fiable et non fiable, snapshots et boucle de serveur headless.
Contraintes : uniquement les sockets système (Winsock2 sous Windows, sockets POSIX ailleurs), validation stricte des paquets, aucun paquet non borné, C++20, -Wall -Wextra -Werror, aucun commit.
Fichiers : src/net/ (nouveaux), CMakeLists.txt (lier ws2_32 sous Windows), src/core/world.* (sérialisation d'état), docs/.
Tâches :
1. Créer un transport abstrait et son implémentation UDP (adresse, envoi, réception non bloquante, résolution locale), avec une implémentation mémoire pour les tests de perte et de réordonnancement.
2. Ajouter un écrivain/lecteur de paquets avec bornes, version de protocole, identifiant de séquence et contrôle de taille.
3. Ajouter une connexion : handshake, heartbeat, délai d'expiration, canal non fiable (snapshots) et canal fiable ordonné (accusés, renvoi, déduplication).
4. Ajouter les snapshots : état sérialisé des entités (position, rotation, animation simple), numéro de tick, application avec tampon d'interpolation ; prévoir la prédiction locale minimale côté client.
5. Ajouter ApexNetCheck : deux piles réseau en loopback sur des ports locaux, handshake, snapshot livré, perte simulée et renvoi fiable, réordonnancement, paquet corrompu rejeté, serveur headless sans fenêtre.
Vérification : cmake --build build --target ApexNetCheck -j 4 ; ./build/ApexNetCheck.exe.
Critères : boucle loopback complète, paquets invalides sans crash, tests verts, module optionnel sans impact sur les jeux solo.
Rapport : protocole, fichiers, commandes, résultats, limites (pas de matchmaking), aucun commit.
```

### Prompt 39 — Éditeur : panneau Asset et import dans la scène

```text
Contexte : l'éditeur a les panneaux Hiérarchie, Inspecteur, Console, Code et Animation, mais aucun navigateur d'assets ni import de modèle cuit dans la scène.
Objectif : un panneau Asset (parcourir, cuire, placer) et l'ajout d'un modèle importé dans la scène, avec undo/redo et sauvegarde.
Contraintes : interface dessinée par l'UI existante, aucune allocation par frame dans la boucle de l'éditeur, C++20, -Wall -Wextra -Werror.
Fichiers : src/editor/EditorLayout.*, src/editor/EditorCore.*, src/editor/Editor.cpp, src/editor/EditorCommands.*, src/editor/EditorCheck.cpp, src/assets/*, docs/.
Tâches :
1. Ajouter PanelId::Asset à la disposition par défaut (onglet du bas ou dock droit) et adapter les tests de layout.
2. Lister les assets du dossier du projet via Cooker/scan, afficher le type et l'état cuit, lancer la cuisson d'un fichier ou du dossier depuis le panneau, afficher les erreurs.
3. Ajouter une commande annulable « placer un modèle » qui crée une entité avec référence d'asset dans la scène, la sélectionne et l'ajoute à l'historique ; permettre de remplacer l'asset d'une entité existante.
4. Étendre EditorCore et ApexEditorCheck : ouvrir un projet avec assets, cuire, placer, annuler/rétablir, sauvegarder/recharger la scène avec la référence d'asset.
5. Capture de l'éditeur avec le panneau Asset et un modèle placé dans le viewport (APEX_SHOT), relue dans docs/.
Vérification : cmake --build build --target Renderbud Editor ApexEditorCheck -j 4 ; ./build/RenderbudEditorCheck.exe ; capture APEX_SHOT.
Critères : panneau utilisable, placement annulable, scène sauvegardée avec asset, tests verts, zéro warning.
Rapport : fichiers, commandes, résultats, capture, limites, aucun commit.
```

### Prompt 40 — Éditeur : timeline squelettique et machine à états

```text
Contexte : le panneau Animation édite les clés de transformation par nœud (2 clips × 8 clés) et l'aperçu dans le viewport, mais pas les squelettes, les clips importés ni les transitions de machine à états.
Objectif : éditer et prévisualiser une animation squelettique dans l'éditeur, et éditer une machine à états simple, avec sauvegarde/rechargement.
Contraintes : réutiliser la bibliothèque d'animation (Skeleton, AnimationClip, AnimationMixer, StateMachine), commandes annulables, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : src/editor/Editor.cpp, src/editor/EditorCore.*, src/editor/EditorDocument.*, src/editor/EditorCommands.*, src/editor/EditorCheck.cpp, src/animation/*, docs/.
Tâches :
1. Définir un format d'asset de rig/clips sauvegardable (squelette, clips, événements) et son chargement/écriture ; l'utiliser pour un modèle glTF importé.
2. Ajouter dans le panneau Animation un mode squelette : liste des os, pistes de position/rotation/échelle, clés éditables (temps, valeur), ajout/suppression/déplacement de clé, lecture/pause/boucle/scrub, aperçu de la pose dans le viewport.
3. Ajouter l'édition d'une machine à états simple (états, clip associé, transitions, durée de fondu, déclencheur) avec sauvegarde dans la scène ou l'asset de rig.
4. Chaque édition passe par une commande annulable ; l'aperçu ne salit pas la scène et l'arrêt restaure la pose d'édition.
5. Étendre ApexEditorCheck : édition d'une clé, ajout/suppression, undo/redo, sauvegarde/rechargement, transition, aperçu, et capture de l'éditeur avec le rig animé.
Vérification : cmake --build build --target Renderbud Editor ApexEditorCheck ApexRuntimeAnimCheck -j 4 ; ./build/RenderbudEditorCheck.exe ; ./build/ApexRuntimeAnimCheck.exe ; capture relue.
Critères : rig importé éditable et prévisualisé, machine à états sauvegardée, tests verts, zéro warning.
Rapport : format, fichiers, commandes, résultats, limites, aucun commit.
```

### Prompt 41 — Matériaux : pages de textures, alpha et préréglages

```text
Contexte : le rendu runtime utilise un atlas fixe de 8 textures 64 px et un pipeline PBR figé. Les modèles importés et les jeux stylisés ont besoin de textures variées et de matériaux paramétrables.
Objectif : un registre de textures runtime (pages), les modes alpha et les préréglages de matériaux, sur CPU et GPU.
Contraintes : command buffer et backends CPU/GPU cohérents, zéro compilation de shader au runtime, zéro allocation par frame, C++20, -Wall -Wextra -Werror.
Fichiers : src/renderer/renderer.*, src/renderer/mesh.*, src/backend_cpu/cpu_raster.*, src/backend_gpu/gpu_backend.cpp, src/assets/*, CMakeLists.txt.
Tâches :
1. Ajouter un registre de pages de textures runtime (identifiant de matériau/texture, dimensions, mips, normale éventuelle) sans casser l'atlas procédural existant.
2. Ajouter au matériau : mode alpha (opaque, masque avec seuil, mélange trié), double face, intensité émissive, UV scale, et un petit choix de préréglages codés en dur : défaut PBR, feuillage (mask + variation), eau (animation simple de normale/UV), émissif, verre.
3. Implémenter les mêmes formules dans le rasteriseur CPU et dans les backends GPU, avec ordre de tri déterministe pour le mélange.
4. Étendre le format de scène et les assets cuits pour référencer ces matériaux.
5. Ajouter ApexMaterialCheck : alpha mask, alpha blend, double face, pages de textures, préréglages, comparaison d'image CPU de référence et captures docs/.
Vérification : cmake --build build --target ApexMaterialCheck ApexRuntimeAssetCheck -j 4 ; ./build/ApexMaterialCheck.exe ; captures relues.
Critères : matériaux corrects en CPU, parité GPU si disponible, tests verts, préréglages documentés.
Rapport : fichiers, commandes, captures, limites (pas de graphe de shaders), aucun commit.
```

### Prompt 42 — Terrain : heightmap, collisions et outils minimaux

```text
Contexte : les scènes sont composées de maillages et de patchs de Bézier ; il n'y a pas de terrain éditable, alors que les jeux 3D stylisés en ont besoin.
Objectif : un terrain heightmap avec maillage par chunks, LOD, collider de hauteur, sauvegarde et outils de sculpture/peinture minimaux dans l'éditeur.
Contraintes : zéro allocation par frame une fois construit, déterminisme, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : src/terrain/ (nouveaux), src/physics/shape.*, src/physics/physics_world.*, src/editor/Editor.cpp, src/editor/EditorCore.*, src/scene/scene_format.*, CMakeLists.txt, docs/.
Tâches :
1. Définir un terrain : taille, résolution, hauteur en float, texture(s) de couche, origine ; générer des chunks de maillage avec normales et UV, et un LOD par distance avec hysteresis.
2. Ajouter un collider heightfield au module physique (requête de hauteur, contact simple, raycast).
3. Sauvegarder et recharger le terrain (paramètres + données de hauteur, texte ou binaire) dans la scène, avec référence de matériau.
4. Ajouter dans l'éditeur un outil minimal : sélectionner le terrain, sculpter (monter, baisser, lisser) et peindre une couche ; chaque modification passe par une commande annulable.
5. Ajouter ApexTerrainCheck : génération, hauteur aux nœuds, normales, LOD, raycast/collision, sauvegarde/rechargement, puis capture de contrôle.
Vérification : cmake --build build --target ApexTerrainCheck ApexEditorCheck -j 4 ; ./build/ApexTerrainCheck.exe ; ./build/RenderbudEditorCheck.exe ; capture relue.
Critères : terrain visible et collisionnable, édition annulable, tests verts, zéro warning.
Rapport : fichiers, commandes, résultats, limites, aucun commit.
```

### Prompt 43 — Échelle du renderer : LOD, culling, batching et scène de stress

```text
Contexte : le rendu PBR tient les jeux actuels, mais aucune scène de stress ne mesure le passage à l'échelle avec modèles importés, LOD, culling et instanciation.
Objectif : ajouter les LOD de modèle, le culling par volume et le batching, puis mesurer honnêtement une scène de stress sur CPU et GPU.
Contraintes : CPU reste le chemin de référence, aucune régression visuelle sur les jeux existants, C++20, -Wall -Wextra -Werror, zéro dépendance tierce.
Fichiers : src/assets/cooked.*, src/assets/cooker.*, src/renderer/renderer.*, src/backend_cpu/cpu_raster.*, src/backend_gpu/gpu_backend.cpp, src/tools/, CMakeLists.txt, baseline.txt, docs/.
Tâches :
1. Générer des LOD de maillage dans le cuiseur (simplification par clustering de sommets ou décimation simple) et les stocker dans le format cuit avec version incrémentée.
2. Ajouter au renderer le choix de LOD par taille projetée sur l'écran, le culling par boîte englobante (pas seulement le centre) et le batching/instanciation des dessins identiques.
3. Créer la scène ApexStress : 50 000 triangles, 32 lumières, ombres, plusieurs modèles et instances, caméra en mouvement ; ajouter une cible de bench au projet.
4. Mesurer sur la machine de test : CPU 640×360 (défaut, ombres désactivées, AA désactivé) et GPU 1080p si un backend GPU est disponible (défaut, ombres désactivées). Cible à documenter : CPU ≥ 60 fps à 640×360 pour 50 000 triangles, 16 lumières éclairées et ombres ; GPU ≥ 60 fps à 1080p pour 250 000 triangles si le matériel le permet. Si une cible est manquée, publier le chiffre réel, la configuration et les limites au lieu de l'arrondir.
5. Mettre à jour baseline.txt, README et docs avec les mesures datées et les captures avant/après si pertinent.
Vérification : cmake --build build --target ApexStress ApexAssetCheck ApexGameCheck -j 4 ; ./build/ApexStress.exe avec APEX_BENCH=200 ; ./build/ApexAssetCheck.exe ; ./build/ApexGameCheck.exe.
Critères : LOD et culling actifs, scène de stress mesurée, aucun mensonge dans les chiffres, tests verts, zéro warning.
Rapport : fichiers, commandes, mesures CPU/GPU, limites, aucun commit.
```

### Prompt 44 — Tranche verticale RenderbudShow, CTest et audit final

```text
Contexte : les prompts 31–43 ajoutent des briques séparées. Il faut une démonstration qui les assemble, une suite de tests unique et un audit honnête des limites.
Objectif : une tranche verticale jouable RenderbudShow, CTest pour tous les checkers, documentation et baseline à jour, audit final.
Contraintes : zéro dépendance tierce, C++20, -Wall -Wextra -Werror, pas de commit ni de push sans demande.
Fichiers : src/showcase/ (nouveau), CMakeLists.txt, .github/workflows/*, docs/, baseline.txt, README*.md, FAQ.md, llms.txt, PLAN.md.
Tâches :
1. Créer RenderbudShow : un petit monde à cellules streamées, un personnage glTF cuit avec squelette, animation et machine à états, de la physique (colliders + ragdoll ou fracturation), de l'audio (musique/effets 3D), quelques agents de navigation et une démo réseau loopback désactivable.
2. Vérifier que la scène s'ouvre dans Renderbud Editor, que le personnage et le terrain s'éditent, et que la sauvegarde/rechargement fonctionne.
3. Ajouter enable_testing() et les add_test pour tous les checkers existants et nouveaux (ApexToolsCheck, ApexAssetCheck, ApexAnimationCheck, ApexPhysicsCheck, ApexScriptCheck, ApexUiCheck, ApexGameCheck, ApexSceneCheck, ApexSceneV2Check, ApexEditorCheck, ApexRuntimeAssetCheck, ApexRuntimeAnimCheck, ApexServicesCheck, ApexStreamCheck, ApexSimCheck, ApexNavCheck, ApexNetCheck, ApexMaterialCheck, ApexTerrainCheck, et le smoke test de RenderbudShow sans fenêtre).
4. Mettre à jour la CI pour lancer le build Release et ctest sur Windows, Linux et macOS.
5. Capturer RenderbudShow et l'éditeur (docs/), mettre à jour README (EN/FR au minimum), FAQ, llms.txt, baseline.txt et PLAN.md (critères cochés, écarts listés). Lancer l'audit final : ce qui marche, ce qui manque, ce qui est hors-périmètre, prochaines priorités.
Vérification : cmake --build build -j 4 ; ctest --test-dir build --output-on-failure ; ./build/RenderbudShow.exe avec APEX_BENCH=200 ; captures relues.
Critères : RenderbudShow joue et s'édite, CTest vert, docs cohérentes, limites chiffrées, aucun commit/push.
Rapport : résultats complets, écarts, limites, prochaines étapes, aucun commit.
```

### 15.5 Risques et conditions d'arrêt

| Risque | Probabilité | Impact | Parade |
| --- | --- | --- | --- |
| Dérive du périmètre (vouloir tout faire en même temps) | Haute | Haut | Un prompt à la fois, porte de sortie par phase, hors-périmètre écrit ci-dessus |
| Limite de performance CPU | Moyenne | Haut | Mesurer, ajuster la résolution interne, garder le CPU comme référence et documenter les chiffres réels |
| Parité CPU/GPU incomplète | Haute | Moyen | Même command buffer, images de référence CPU, test de capture sur chaque backend |
| Complexité des outils artistes | Haute | Moyen | Outils ciblés et minimaux d'abord, tests headless dans les checkers, pas de remplacement de DCC |
| Bug de streaming ou de mémoire | Moyenne | Haut | Comparaison avec chargement synchrone, budget résident, tests de longue durée |
| Réseau non déterministe ou instable | Moyenne | Moyen | Module optionnel, transport mémoire pour les tests, boucle loopback, journalisation des pertes |
| Harnais de test qui masque un échec | Moyenne | Haut | Un checker doit échouer quand on casse la règle ; ne jamais affaiblir une assertion pour faire passer le build |

Conditions d'arrêt : un prompt s'arrête et se signale si (1) il exige une bibliothèque tierce au runtime, (2) il introduit une allocation par frame ou casse le déterminisme, (3) il casse un checker existant sans correctif dans le même lot, ou (4) il manque une cible mesurée sans documenter la limite réelle. Dans ces cas, on écrit le blocage, la mesure et l'option suivante dans le rapport, sans prétendre que la porte de sortie est franchie.

---

## 16. Bibliographie et sources

Les sources suivantes ont été consultées pendant la préparation de ce plan. Elles servent de référence technique, pas de dépendance : ApexCore n'intègre aucune de ces bibliothèques.

**Moteurs et architecture**

- Godot, *Internal rendering architecture* : https://docs.godotengine.org/en/latest/engine_details/architecture/internal_rendering_architecture.html
- Godot, *Features* : https://godotengine.org/features
- Godot, *Physics interpolation* : https://docs.godotengine.org/en/stable/tutorials/physics/interpolation/physics_interpolation_introduction.html
- Godot, *Runtime file loading and saving* : https://docs.godotengine.org/en/stable/tutorials/io/runtime_file_loading_and_saving.html
- Unity, *Render pipeline feature comparison* : https://docs.unity.com/en-us/engine/6000.3/manual/render-pipelines/choose-a-render-pipeline/feature-comparison
- Unity, *Mipmaps* : https://docs.unity.com/en-us/engine/6000.6/manual/materials-and-shaders/textures/textures-getting-started/texture-mipmaps-introduction
- Unreal Engine, *Graphics programming overview* : https://dev.epicgames.com/documentation/en-us/unreal-engine/graphics-programming-overview-for-unreal-engine
- Unreal Engine, *Introduction to rendering for Unity developers* : https://dev.epicgames.com/documentation/unreal-engine/introduction-to-rendering-in-unreal-engine-for-unity-developers
- Unreal Engine, *Signed distance field text rendering* : https://dev.epicgames.com/documentation/unreal-engine/using-signed-distance-field-text-rendering-in-unreal-engine
- Bevy, *site officiel* : https://bevy.org/
- O3DE, *Features* : https://o3de.org/features
- O3DE, *Asset processing and the asset pipeline* : https://www.docs.o3de.org/docs/user-guide/assets/pipeline/asset-processing
- Defold, *Engine overview* : https://www.defold.com/2020/12/27/engine-overview-pt1
- Hob2D, *moteur 2D C++* : https://hob2d.com/
- Parslow, *Engine architecture* : https://parslow.net/teaching/learning/games/engines.html

**Rendu, filtrage, couleur**

- *Real-Time Rendering*, chapitre 6, image texturing (mipmaps, filtrage, gamma) : https://assassin-plus.github.io/posts/Image-Texturing
- ACES, *Tone mapping* : https://docs.acescentral.com/system-components/output-transforms/technical-details/tone-mapping
- ACES, *Rendering transform* : https://docs.acescentral.com/background/about-rendering
- Filament, *High quality, high performance graphics* (ACES, tone mapping) : https://developer.arm.com/cfs-file/__key/communityserver-blogs-components-weblogfiles/00-00-00-20-66/5_2D00_mmg2020_2D00_filament_2D00_romain_2D00_justslides.pdf
- Vulkan Documentation, *PBR lighting implementation* (GGX, Smith, Schlick) : https://docs.vulkan.org/tutorial/latest/Building_a_Simple_Engine/Lighting_Materials/04_lighting_implementation.html
- Coding Labs, *Physically based rendering, Cook-Torrance* : https://www.codinglabs.net/article_physically_based_rendering_cook_torrance.aspx
- Microsoft, *Cascaded shadow maps* : https://learn.microsoft.com/en-us/windows/win32/dxtecharts/cascaded-shadow-maps
- Babylon.js, *Cascaded shadow maps* : https://doc.babylonjs.com/features/featuresDeepDive/lights/shadows_csm
- Babylon.js, *Temporal anti-aliasing* : http://doc.babylonjs.com/features/featuresDeepDive/postProcesses/TAARenderingPipeline
- Qualcomm, *MSAA* : https://docs.qualcomm.com/nav/home/overview.html?product=1601111740035277

**Rasterisation logicielle et performance**

- Frolov, Galaktionov, Barladyan, *Comparative study of high performance software rasterization techniques* : https://www.montis.pmf.ac.me/vol47/13.pdf
- tiny-software-renderer, *rasteriseur tuilé, top-left, SIMD* : https://github.com/feelgxxd/tiny-software-renderer
- Intel, *Software occlusion culling* : https://www.intel.com/content/www/us/en/developer/articles/technical/software-occlusion-culling.html
- Intel, *Masked occlusion culling, hierarchical buffers* : https://www.intel.com/content/dam/develop/external/us/en/documents/merging-masked-occlusion-culling-hierarchical-buffers-faster-rendering.pdf
- Microsoft, *WARP guide* : https://learn.microsoft.com/en-us/windows/win32/direct3darticles/directx-warp
- Vello, *CPU renderer* : https://github.com/linebender/vello
- Mileff, *Modern software rendering* : http://users.iit.uni-miskolc.hu/~mileff/pubs/2012_modern_software_rendering_Mileff.pdf

**Assets, ECS, scripting, audio, UI, tests**

- glTF 2.0 (via Godot runtime loading) : https://docs.godotengine.org/en/stable/tutorials/io/runtime_file_loading_and_saving.html
- ECS FAQ (Flecs) : https://www.flecs.dev/ecs-faq/
- *The Semantics of Entity Component System* : https://boyang.cs.uwm.edu/publication/ACR2026_ecs.pdf
- Gaffer On Games, *Deterministic lockstep* : https://gafferongames.com/post/deterministic_lockstep
- Microsoft, *WASAPI* : https://learn.microsoft.com/en-us/windows/win32/coreaudio/wasapi
- Microsoft, *Low latency audio* : https://learn.microsoft.com/en-us/windows-hardware/drivers/audio/low-latency-audio
- Lua, *extensible embedded language* : https://www.lua.org/ddj.html
- Embedded scripting languages : https://github.com/dbohdan/embedded-scripting-languages
- Dear ImGui, *About the IMGUI paradigm* : https://github.com/ocornut/imgui/wiki/About-the-IMGUI-paradigm
- Filament, *CI renderdiff* : https://google.github.io/filament/dup/test_ci_renderdiff.html
- Stride, *GPU testing* : https://github.com/stride3d/stride/blob/master/tests/GPU-TESTING.md
- Blender, *Render tests* : https://developer.blender.org/docs/handbook/testing/render
- Pulsar, *How we catch rendering regressions* : https://pulsarnative.com/blog/2026-12-08-how-we-catch-rendering-regressions
- Globulation2, *Software rendering benchmarks* : https://github.com/Globulation2/glob2/blob/master/docs/development/software-rendering-benchmarks.md

---

## Conclusion

ApexCore a déjà ce que beaucoup de moteurs n'ont pas : une identité claire, une base de code lisible, un renderer qui fonctionne sans GPU, et une contrainte qui force la discipline. Ce plan ne cherche pas à le transformer en Unreal. Il cherche à lui donner les moyens d'être **le meilleur moteur possible dans sa catégorie** : léger, portable, déterministe, outillé, testé et documenté.

Les trois prochaines actions, dans l'ordre :

1. **Figer la vérité** : build propre, tests, mesures, documentation et captures à jour.
2. **Rendre l'image crédible** : couleur linéaire, mipmaps, PBR, ombres, anti-aliasing.
3. **Ouvrir les plateformes** : fenêtres natives Linux et macOS, puis GPU optionnel.

Le reste suivra, phase par phase, avec une règle simple : **on ne passe à la suite que lorsque la phase courante est prouvée par des tests, des mesures et des captures.**

---

## 17. Audit final — tranche verticale RenderbudShow (17 décembre 2026)

### 17.1 Critères du prompt 44

| Critère | Statut | Preuve |
| --- | --- | --- |
| RenderbudShow joue (world streamé, héros glTF animé, physique + ragdoll, audio, nav, réseau loopback désactivable) | ✅ | `RenderbudShowSmoke` vert, 180 trames hors écran : `ok: cells=4 props=12 hero=animating bodies=26 ragdoll=7 nav=4/4 audio=null net=connected/2 snapshots steps=106` ; `APEX_SHOWCASE_NET=0` donne `net=off/0` |
| RenderbudShow s'édite (scène, personnage, terrain, sauvegarde/rechargement) | ✅ | `ApexEditorCheck` (`testShowcaseScene`) : ouverture, rig sidecar, transform/nom du héros, sculpt terrain, save/load temporaire ; capture `docs/editor_showcase.png` relue |
| CTest pour tous les checkers + smoke | ✅ | `enable_testing()` + 20 tests dans `CMakeLists.txt` ; **20/20 verts** localement sous Windows (43,7 s) |
| CI Release + CTest Windows/Linux/macOS | ⚠️ écrit, non exécuté hors Windows | `.github/workflows/ci.yml` (matrix Windows MSYS2 UCRT64, Ubuntu, macOS) ; `installers.yml` lance aussi `ctest` Linux/macOS ; seules les commandes Windows ont tourné ici |
| Captures relues | ✅ | `docs/showcase.png` (640×360, trame 90) et `docs/editor_showcase.png` (1280×720, 12 trames), BMP supprimés |
| Docs cohérentes | ✅ | `docs/showcase.md` (nouveau), `README.md`, `README.fr.md`, `FAQ.md` (155 questions), `llms.txt`, `baseline.txt` section 9, `PLAN.md` section 17 |
| Limites chiffrées | ✅ | 17,08 ms médian / 59 fps en 640×360 (17,07 / 17,08 / 17,81 ms), ~2 100 triangles, 29 dessins → 22, 29 instances, 2 lots, 3–4 cellules résidentes, 26 corps, 7 joints ragdoll, 4/4 agents, 2 snapshots sur 180 trames |
| Aucun commit/push | ✅ | Tout reste en modifications locales ; aucun commit ni push effectué |

### 17.2 État des prompts 31–44

| Prompt | Sujet | État | Preuve |
| --- | --- | --- | --- |
| 31 | Registre d'assets runtime, rendu des modèles cuits | ✅ | `ApexRuntimeAssetCheck` vert |
| 32 | Personnages skinés animés dans `Engine` | ✅ | `ApexRuntimeAnimCheck` vert |
| 33 | Services runtime (physique, scripts, audio) sur le pas fixe | ✅ | `ApexServicesCheck` vert |
| 34 | Streaming de cellules asynchrone | ✅ | `ApexStreamCheck` vert (~18,7 s, > 100 000 entités, plafond résident) |
| 35 | Simulation déterministe 50 000 unités | ✅ | `ApexSimCheck` vert (~15,1 s, état identique 1/4 threads) |
| 36 | Colliders composés, ragdoll, fracturation | ✅ | `ApexPhysicsCheck` vert ; ragdoll 7 joints utilisé dans RenderbudShow |
| 37 | Navigation et agents | ✅ | `ApexNavCheck` vert ; 4 agents A* dans RenderbudShow |
| 38 | Réseau UDP, snapshots, serveur headless | ✅ | `ApexNetCheck` vert ; boucle locale 127.0.0.1 dans RenderbudShow |
| 39–42 | Outils artistes : éditeur, matériaux, terrain | ✅ | `ApexEditorCheck`, `ApexMaterialCheck`, `ApexTerrainCheck` verts |
| 43 | LOD, culling, batching, scène de stress | ✅ | `ApexStress` mesuré dans `baseline.txt` section 8 (40 fps CPU, 14 fps GPU intégré : cibles 60 fps manquées et documentées) |
| 44 | RenderbudShow, CTest, CI, docs, audit | ✅ localement | Cette section ; CI Linux/macOS déclarée mais non exécutée ici |

### 17.3 Ce qui marche (vérifié le 17/12/2026)

- Build complet Release `-Wall -Wextra -Werror` : 0 erreur, 0 avertissement.
- `ctest --test-dir build --output-on-failure` : 20/20 verts.
- `RenderbudShow` hors écran avec auto-vérifications : streaming 4 cellules / 12 entités / 1 handle, héros animé, physique 26 corps, ragdoll 7 joints, nav 4/4, audio backend nul, réseau connecté + 2 snapshots, 106 pas fixes sur 180 trames.
- Bench CPU 640×360, FXAA, ombres low 512 (2 cascades, PCF 3×3), audio nul : médiane 17,08 ms / 59 fps.
- Éditeur : ouverture de `scenes/showcase.apex` avec rig et terrain, édition héros/terrain, sauvegarde et rechargement via `ApexEditorCheck` ; capture de la scène dans l'éditeur.
- Écart corrigé : `ApexSceneV2Check` débordait la pile Windows (1 Mio) à cause d'un `CommandBuffer` local de ~2 Mio ; buffer placé en stockage statique dans le test, assertions inchangées.

### 17.4 Écarts et limites (chiffrés)

- **Performance** : 59 fps médian (56 au pire passage), cible 60 fps manquée de peu ; non mesuré en 720p ni en ombres medium.
- **Audio** : backend nul et `APEX_AUDIO=0` dans tous les essais headless ; aucune écoute réelle, musique procédurale seulement (pas de WAV cuit).
- **Ragdoll** : 7 marqueurs visibles, mais la pose n'est pas réappliquée au maillage skiné ; le héros continue son animation.
- **Streaming** : 9 cellules, 27 props, 3–4 cellules résidentes ; recopie manuelle vers `Engine::world` ; zéro allocation par frame prouvé dans `ApexStreamCheck`, pas remesuré dans RenderbudShow.
- **Réseau** : loopback même processus, 2 snapshots sur 180 trames, pas de joueur distant ni d'interpolation.
- **Éditeur** : pas de session GUI interactive rejouée ; seuls le core headless et une capture hors écran sont vérifiés.
- **CI** : workflow Windows/Linux/macOS écrit ; Linux et macOS non exécutés sur ce poste.
- **Déterminisme** : pas fixe, patrouille et agents déterministes, mais chargement asynchrone et réseau mêlent temps mural et sockets.

### 17.5 Hors-périmètre

- Jeu complet, contenu AAA, monde ouvert de grande taille, sauvegarde de partie.
- Streaming de textures, audio long, occlusion/Doppler avancés, tissu, corps mous, fracturation dynamique généralisée, ragdoll skinné.
- Réseau étendu (relais, NAT, prédiction client, anti-triche), MMO.
- Éditeur multiplateforme complet, débogueur visuel, compilation de shaders, ray tracing, Nanite/Lumen, graphe de shaders, DCC intégré.

### 17.6 Prochaines priorités

1. Brancher `StreamingWorld` directement dans le rendu et la physique du moteur, puis remesurer zéro allocation par frame dans RenderbudShow.
2. Appliquer `readRagdollPose` au maillage skiné et basculer animation → ragdoll sur événement.
3. Lire de vrais sons cuits `.apxa`/WAV et vérifier la sortie sur un périphérique audio réel.
4. Exécuter la CI sur Linux et macOS, corriger les écarts, ajouter un test d'édition interactif de l'éditeur.
5. Reprofiler RenderbudShow (29 dessins → 22) pour passer sous 16,6 ms constants, puis mesurer 720p et ombres medium.
6. Étendre la démo réseau : second personnage répliqué, interpolation des snapshots, test à deux processus.

**Aucun commit, aucun push.**
