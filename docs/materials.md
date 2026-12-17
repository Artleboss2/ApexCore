# Matériaux et pages de textures runtime

Le rendu runtime ne dépend plus uniquement de l'atlas procédural de 8 textures
64 px : les modèles importés et les scènes peuvent référencer des pages de
textures dédiées et des matériaux paramétrables. Les formules sont partagées
entre le rasteriseur CPU et les backends GPU, sans compilation de shader au
runtime.

![Préréglages de matériaux rendus par le rasteriseur CPU](material-presets.png)

## Pages de textures runtime

- `renderer::TexturePage` décrit une page : identifiant de matériau/texture,
  largeur, hauteur, nombre de mips, présence d'une normale et décalage des
  pixels dans le registre.
- `renderer::TexturePageRegistry` (capacité `kMaxTexturePages = 128`) possède
  les pages et expose `add`, `clear`, `count`, `page` et `find`. Les textures
  runtime utilisent `kRuntimeTextureBase` et ne touchent pas aux identifiants
  de l'atlas procédural.
- `RuntimeAssets` reconstruit le registre à chaque chargement, rechargement,
  libération ou écriture de géométrie. Chaque `RuntimeTexture` expose
  `width`, `height`, `pageId`, `materialId`, `mipCount`, `mipOffset`,
  `mipSize` et `normalPixels`.
- La conversion runtime conserve l'alpha en linéaire. Une normale est générée
  à partir du champ de hauteur (luminance) avec la même chaîne de mips.

## Modes alpha

| Mode | Valeur | Comportement |
| --- | --- | --- |
| `Opaque` | 0 | Écrit la couleur et la profondeur. |
| `Mask` | 1 | Échantillonne l'alpha (bilinéaire, mip 0), rejette si `alpha * opacity < alphaCutoff`. |
| `Blend` | 2 | Mélange `couleur * alpha + destination * (1 - alpha)` sans écriture de profondeur pour les fragments transparents ; tri back-to-front déterministe par tuile. |

Le tri des mélanges se fait dans `finalizeTileBins` : les opaques gardent l'ordre
de soumission, les mélanges sont triés par distance du modèle à la caméra, puis
par index de draw et index d'entrée. Aucune allocation n'est faite par frame.

## Préréglages

`renderer::MaterialPreset` et `renderer::materialPreset()` définissent cinq
préréglages codés en dur :

| Préréglage | Alpha | Double face | Rugosité / métal | Émissif | Particularités |
| --- | --- | --- | --- | --- | --- |
| `DefaultPbr` | opaque | non | 0.65 / 0.0 | 0 | PBR standard. |
| `Foliage` | mask, seuil 0.5 | oui | 0.82 / 0.0 | 0 | Variation de teinte `0.85 + 0.30 * (0.5 + 0.5 * sin(px*3.1 + py*2.3 + pz*1.7))`. |
| `Water` | blend, opacité 0.72 | oui | 0.08 / 0.15 | 0 | UV animées `(t*0.05, t*0.08)`, normale animée `(-t*0.11, t*0.04)`. |
| `Emissive` | opaque | non | 0.65 / 0.0 | (1.0, 0.72, 0.32) × 4 | Intensité émissive multipliée. |
| `Glass` | blend, opacité 0.35 | oui | 0.05 / 0.0 | 0 | Verre simple. |

Les champs `alphaMode`, `alphaCutoff`, `opacity`, `doubleSided`,
`emissiveIntensity`, `uvScale`, `preset` et `time` sont portés par
`renderer::Material`, `RenderCommand`, `RuntimeDrawPart` et `RenderComponent`.

## Scène et assets cuits

- Le format texte de scène accepte sur une ligne `mesh` les jetons `alpha`
  (`opaque`, `mask`, `blend`), `cutoff`, `opacity`, `doubleSided`,
  `emissiveIntensity`, `uvScale x y` et `preset` (`default`, `foliage`, `water`,
  `emissive`, `glass`). Les champs explicites priment sur les valeurs du
  préréglage ; le writer réémet tous les jetons.
- Le format binaire de scène n'est pas modifié : l'extension est textuelle.
- Les modèles cuits passent en version 3 (`kCookedModelVersion = 3`) et
  enregistrent les champs matériau étendus ; les versions 1 et 2 restent
  lisibles.
- L'import glTF lit `alphaMode`, `alphaCutoff` et l'alpha de `baseColor`.

## Vérification

- `ApexMaterialCheck` couvre les pages de textures, le masque alpha, le mélange
  trié (dont deux couches mélangées soumises dans les deux ordres), le double
  face, les cinq préréglages, l'animation de l'eau, les champs de scène et
  l'aller-retour cuit, ainsi qu'une comparaison d'image de référence CPU.
- `ApexRuntimeAssetCheck` vérifie le registre, les handles, le rechargement,
  les références monde/scène, les erreurs, le dessin CPU et l'absence
  d'allocation par frame.
- Captures : `docs/material-presets.png` et `docs/material-alpha.png`.

## Limites

- Pas de graphe de shaders : les préréglages sont des formules fixes compilées
  dans les shaders et le rasteriseur, pas des matériaux éditables par nœuds.
- Les shaders D3D11 (HLSL) et Metal (MSL) intègrent les nouveaux modes alpha et
  préréglages. Les blobs SPIR-V Vulkan n'ont pas été régénérés (pas de
  `glslang`/`glslc` dans l'environnement) : le backend Vulkan remplit les
  constantes mais conserve les anciennes formules.
- La parité GPU n'a pas été exécutée sur un adaptateur graphique dans cet
  environnement ; seules les vérifications CPU ont tourné.
- Le tri des mélanges est fait par tuile et par distance de modèle : deux
  objets qui s'entrecroisent ne sont pas découpés.
