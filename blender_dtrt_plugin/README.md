# DTRT Terrain Exporter — plugin Blender

Rasterise un maillage 3D de terrain au format **`.dtrt`** (voxel-space, format de
Voxtrot) en s'appuyant sur **`dtrt.dll`** (la DLL C construite par
`dtrt/dtrt.vcxproj`).

## Fonctionnalités

- Définir la taille de grille **X / Y** en puissances de 2 (1 → 8192, comme
  `DTR_ETerrainMapDimension`).
- **Voir** la grille dans la vue 3D (surcouche GPU) et la **déplacer / tourner /
  redimensionner** comme un objet de scène classique (objet `DTRT_Grid`).
- **Rasteriser** par **voxelisation de surface** : chaque triangle du maillage est
  splatté dans les voxels que sa surface traverse (murs verticaux multicolores,
  tunnels, surplombs, maillages ouverts/non étanches gérés nativement).
- **Statistiques** détaillées (avec **infobulles** au survol de chaque nom) + **avertissements**.
- **Générer** le fichier `.dtrt` via la DLL (`dtrt_new_terrain` →
  `dtrt_push_voxel_column` → `dtrt_save`).

## Pré-requis

- **Blender 4.2+** (testé pour l'API 4.x ; bascule auto du shader GPU pour 3.x).
- **Windows x64**. La DLL fournie (`bin/dtrt.dll`) est compilée en `Release|x64`.
- Le **runtime Visual C++ 2015-2022 x64** (généralement déjà présent ; Blender
  lui-même est construit avec MSVC).

## Installation

1. Zippe le dossier `blender_dtrt_plugin/` (le `.zip` doit contenir le dossier,
   avec `__init__.py` et `bin/dtrt.dll` à l'intérieur).
2. Blender → *Edit > Preferences > Add-ons > Install from Disk…* → choisis le zip.
3. Active **« DTRT Terrain Exporter »**.
4. (Optionnel) Dans les préférences de l'add-on, tu peux pointer vers une autre
   `dtrt.dll` (ex. la version `Debug|x64`). Vide = DLL fournie dans `bin/`.

## Utilisation

Panneau latéral de la vue 3D (touche **N**) → onglet **DTRT**.

1. **Grille** : règle X et Y, clique **« Créer la grille »**. Un plan `DTRT_Grid`
   apparaît, centré sur le terrain (si un terrain est sélectionné comme cible) et
   posé au bas de sa boîte englobante. Déplace / scale / tourne-le librement :
   son emprise et son orientation définissent le volume échantillonné.
2. **Terrain & échantillonnage** :
   - *Cible* : le maillage à voxeliser.
   - *Remplissage* : **Coques + sol plein** (voxelise les surfaces ET remplit du
     sol de chaque colonne jusqu'au plan de la grille ; les tunnels restent de
     l'air entre les surfaces) ou **Coques creuses** (uniquement les surfaces).
   - *Sol* : base du remplissage « sol plein » (plan de la grille ou bas du maillage).
   - *Couleur* : **Auto** (vertex colors → texture → matière), **Sommets**
     (color attribute), **Texture** (image de la Base Color, échantillonnée à
     l'UV), ou **Matière** (Base Color à plat / diffuse_color) ; conversion sRGB
     optionnelle. La texture est linéarisée selon son color space puis ré-encodée,
     donc le rendu colle au viewport. Nécessite des UV et l'image chargée/packée.
   - *Épaisseur surfaces* : épaissit les surfaces le long de leur normale (en
     cellules) pour éviter les fentes / see-through sur les **murs diagonaux**
     (0 = désactivé, 1 = défaut ; sans effet sur les sols/plafonds horizontaux).
3. **Rasteriser** : calcule les colonnes + les statistiques (sans écrire de
   fichier). Les stats et warnings s'affichent dans le panneau.
4. **Export** : choisis le chemin `.dtrt` puis **Générer**. Si la scène a changé
   depuis la dernière rasterization, elle est refaite automatiquement.

### Conventions

- La cellule `(x, y)` de la grille → colonne `(x, y)` du `.dtrt` (la DLL gère
  l'ordre de Morton en interne). `x` suit le **X local** de la grille, `y` le
  **Y local**.
- La hauteur suit le **Z local** de la grille. Les voxels sont **cubiques** :
  l'unité de hauteur = taille d'une cellule en X (un avertissement signale les
  cellules non carrées).

## Statistiques fournies

Nombre de colonnes total / non-vides, **% de réutilisation de colonnes** (dedup
exact, 1ʳᵉ passe du format), taille du **pool de voxels** & **% de dedup voxels**,
nombre de couleurs distinctes, élévation min/max, couverture %, voxels moyen/max
par colonne, hauteur moyenne, empreinte mémoire estimée, **taille (Mo, non compressée)
du pool de voxels et de la table des colonnes**, nb de triangles/échantillons, temps.
Après génération : **taille du fichier** et **ratio de compression zstd** (lus dans
l'en-tête `.dtrt`). Chaque nom de stat affiche une **infobulle** explicative au survol.

La voxelisation utilise **numpy** (fourni avec Blender) pour aller beaucoup plus vite ;
un interrupteur *Accélérer (numpy)* permet de revenir au chemin Python pur (debug/repli).

## Avertissements détectés

- Voxelisation lourde (estimation d'échantillons élevée → lent).
- Colonne dépassant **65535 voxels** (limite `nb_voxels` uint16).
- `height_offset` ou élévation hors **int16** `[-32768, 32767]`.
- Cellules non carrées (voxels non cubiques).
- Mode Texture/Auto sans UV active (couleur repliée sur la matière).
- Colonnes vides / grille très grande (perf).

## Limites connues

- La voxelisation de surface est en **Python pur** et son coût croît avec l'aire
  du maillage / la taille des voxels (≈ nombre d'échantillons). Sur un gros
  maillage avec petites cellules ça peut être long et bloquant ; un avertissement
  s'affiche quand l'estimation est élevée. Échantillonnage de texture en
  *nearest-texel* (pas de filtrage bilinéaire).
- Le **% de réutilisation de colonnes** est exact (le format déduplique d'abord
  les colonnes identiques). Le **dedup voxels** affiché est l'estimation par
  dedup exact ; la DLL fait *mieux* (réutilisation de sous-portions + mipmaps),
  donc le pool réel sur disque est ≤ à l'estimation.
- Chemins de fichier : encodés en page de code ANSI (limite de `fopen` côté C).

## Reconstruire la DLL

Depuis la racine du dépôt, en Developer PowerShell :

```powershell
msbuild dtrt\dtrt.vcxproj /p:Configuration=Release /p:Platform=x64
copy dtrt\x64\Release\dtrt.dll blender_dtrt_plugin\bin\dtrt.dll
```
