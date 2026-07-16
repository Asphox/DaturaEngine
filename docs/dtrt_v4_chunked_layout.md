# .dtrt v4 — layout de colonnes chunké + dédupliqué

Spec du format v4. Objectif : effondrer le coût RAM de la **table de colonnes**
(aujourd'hui O(largeur·hauteur), une entrée 8 o par colonne et par niveau de mip)
en regroupant les descripteurs de colonnes en **chunks 16×16 dédupliqués**, comme
le pool de voxels déduplique déjà les colonnes.

**Coupe nette : le loader ne lit QUE v4.** Les `.dtrt` v3 doivent être re-exportés.
Aucune compat descendante.

Gain mesuré (table de colonnes seule, D=16) :

| Map | Taille | chunks uniques | Table now → chunké |
|---|---|---|---|
| dust2 | 2048² | 49 % | 42.7 → 21.7 MB (−49 %) |
| dust2_1024 | 1024² | 53 % | 10.7 → 6.0 MB (−44 %) |
| dust4x | 8192² | 3.1 % | 682.7 → 23.0 MB (−96.6 %) |

Le pool de voxels est **inchangé** (déjà dédupliqué ; `index_start_voxel` reste un
offset global). Cette spec ne touche que la couche « table de colonnes ».

---

## 1. Paramètres (compile-time)

```c
#define DTRT_CHUNK_DIM   16u              // côté du chunk en colonnes (power-of-2)
#define DTRT_CHUNK_SHIFT 4u               // log2(DTRT_CHUNK_DIM)
#define DTRT_CHUNK_AREA  (DTRT_CHUNK_DIM * DTRT_CHUNK_DIM)   // 256
_Static_assert((DTRT_CHUNK_DIM & (DTRT_CHUNK_DIM-1u)) == 0u, "chunk dim must be pow2");
```

D=16 est le meilleur compromis mesuré (RAM + granularité de streaming). Le champ
`chunk_dim` est écrit dans le fichier et **validé égal à `DTRT_CHUNK_DIM`** au load
(sinon `DTRT_ERR_BAD_VERSION`), puisque le renderer utilise la constante compile-time.

---

## 2. Structures résidentes

### 2.1 Référence de chunk (entrée de table) — 4 octets, aligné, dense en cache

```c
// bits [0..23] = index du chunk dans le chunk_pool ; bits [24..31] = base i8
typedef uint32_t DTR_TerrainChunkRef;

#define DTR_CHUNKREF_INDEX(r)  ((uint32_t)((r) & 0x00FFFFFFu))
#define DTR_CHUNKREF_BASE(r)   ((int32_t)(int8_t)((r) >> 24))
#define DTR_CHUNKREF_MAKE(i,b) ((uint32_t)((i) & 0x00FFFFFFu) | ((uint32_t)(uint8_t)(int8_t)(b) << 24))
```

16 refs par ligne de cache 64 o ; le z-order de la table fait qu'une ligne couvre
une petite tuile 2D de chunks → localité pour le balayage du rayon.
`index` ≤ 2²⁴−1 (16,7 M chunks) ; largement au-dessus du besoin (dust4x : ~11 k uniques).

### 2.2 `DTR_TerrainMapVoxel` (dans `dtr_terrain_renderer.h`)

```c
typedef struct DTR_TerrainMapVoxel
{
    DTR_ETerrainMapDimension    width;              // niveau 0
    DTR_ETerrainMapDimension    height;
    uint8_t                     mip_level_count;    // >= 1
    uint8_t                     chunk_dim;          // == DTRT_CHUNK_DIM (validé au load)

    DTR_TerrainVoxel*           voxel_pool;         // partagé, global (INCHANGÉ)

    // Pool de chunks partagé par TOUS les niveaux. chunk_count chunks, chacun
    // DTRT_CHUNK_AREA colonnes en z-order LOCAL. height_offset y est RELATIF à la
    // base du chunk (voir mip_chunk_table).
    DTR_TerrainVoxelColumn*     chunk_pool;         // [chunk_count * DTRT_CHUNK_AREA]
    uint32_t                    chunk_count;

    // TOUS les niveaux sont chunkés (pas de cas plat -> pas de branche au fetch).
    // Grille de chunks du niveau L : cgw = ceil((width>>L)/D), cgh = ceil((height>>L)/D)
    // (= 1 quand la dim < D ; dims puissances de 2 => exact sinon). Un niveau dont
    // la dim < D tient dans un unique chunk SOUS-REMPLI : seuls ses dim*dim slots
    // (z-order local) sont réels, le reste = descripteur canonique vide {0,0,0}.
    // Le pmod du rayon garde col < dim, donc le padding n'est jamais lu.
    DTR_TerrainChunkRef*        mip_chunk_table[DTR_TERRAIN_MAP_MAX_MIP_LEVELS];
        // [ cgw * cgh ] en z-order sur la grille de chunks
} DTR_TerrainMapVoxel;
```

Notes :
- L'alias `columns` **disparaît**, ainsi que `mip_columns[]` : tout est chunké. Les
  consommateurs passent par l'accesseur §2.3.
- `DTR_TerrainVoxelColumn` **inchangé** (8 o : `u32 index_start_voxel`, `u16 nb_voxels`,
  `i16 height_offset`). Dans le chunk_pool, `height_offset` est RELATIF à la base
  du chunk. On ne shrink rien (décision : « on reste comme ça »).

### 2.3 Accesseur non-amorti (main.cpp, tests, code froid)

```c
// Résout la colonne (col_x, col_y) en coords niveau-L (déjà >>L et pmod dans les
// dims du niveau). *out_base reçoit la base à ajouter à height_offset.
static inline const DTR_TerrainVoxelColumn*
dtr_terrain_column_at(const DTR_TerrainMapVoxel* m, uint8_t L,
                      uint32_t col_x, uint32_t col_y, int32_t* out_base)
{
    const uint32_t cx = col_x >> DTRT_CHUNK_SHIFT, cy = col_y >> DTRT_CHUNK_SHIFT;
    const DTR_TerrainChunkRef ref = m->mip_chunk_table[L][xy_to_zorder_index(cx, cy)];
    *out_base = DTR_CHUNKREF_BASE(ref);
    const uint32_t lx = col_x & (DTRT_CHUNK_DIM-1u), ly = col_y & (DTRT_CHUNK_DIM-1u);
    return m->chunk_pool + (size_t)DTR_CHUNKREF_INDEX(ref) * DTRT_CHUNK_AREA
                         + xy_to_zorder_index(lx, ly);
}
```
(Aucune branche : tout niveau est chunké, un niveau grossier = un chunk sous-rempli.)

Hauteur absolue = `*out_base + column->height_offset`.

---

## 3. Format binaire v4

Enveloppe fichier **inchangée** (magic + version + tailles + payload zstd) :

```
'D''T''R''T'                      (4 o magic)
u32 version = 4
u32 payload_uncompressed_size
u32 payload_compressed_size
u8  payload[payload_compressed_size]   (zstd, LDM + windowLog 27, comme v3)
```

### Payload (SoA, delta-codé où utile, puis zstd en un bloc)

```
--- en-tête (18 o) ---
u32 width
u32 height
u32 voxel_pool_count
u32 chunk_count
u8  mip_level_count
u8  chunk_dim                     (== DTRT_CHUNK_DIM)

--- par niveau L = 0 .. mip_level_count-1, dans l'ordre (TOUS chunkés) ---
      soit cgw = ceil((width>>L)/D), cgh = ceil((height>>L)/D), ncell = cgw*cgh
      u32 chunk_index_delta[ncell]     // delta-codé (reset prev=0 au début du niveau)
      i8  chunk_base[ncell]            // base i8 par cellule

--- pool de chunks (SoA sur TOUTES les colonnes de tous les chunks) ---
  soit N = chunk_count * DTRT_CHUNK_AREA
  // colonne globale k = chunk_i * DTRT_CHUNK_AREA + z-order local
  u32 index_start_voxel_delta[N]   // delta global ; empties (nb==0) => 0, prev inchangé
  u16 nb_voxels[N]
  i16 height_offset[N]             // RELATIF à la base du chunk

--- pool de voxels (AoS, INCHANGÉ) ---
  u8  voxels[voxel_pool_count * 4]  // [r g ba h] par voxel ; NE PAS désentrelacer
```

Le loader reconstruit `payload_uncompressed_size` attendu à partir de l'en-tête
et le compare (rejet `DTRT_ERR_CORRUPT` sinon), comme v3.

Delta-coding : `chunk_index` est souvent en longues plages de valeurs égales
(dédup) → delta les transforme en plages de 0, idéales pour zstd. `index_start_voxel`
dans le chunk_pool reste delta comme v3.

---

## 4. Algorithme de save (`dtrt_save`, `dtrt.c`)

Réutilise tout le pipeline existant jusqu'au pool de voxels, ajoute une étape de
chunking/dédup avant sérialisation.

1. **Mips** — `build_mip_levels`, **plancher `DTRT_MIP_MIN_DIM` (défaut = `DTRT_CHUNK_DIM` = 16)** :
   on arrête de générer un niveau dès que sa dim passerait sous 16 (un tel niveau
   tiendrait dans un unique chunk sous-rempli et a peu de valeur de LOD). Ainsi tout
   niveau généré est une grille de chunks pleine (aucun padding) sur les maps ≥ 16.
   Ex. 8192² : 10 niveaux (8192…16) au lieu de 14 ; 2048² : 8 ; 1024² : 7.
2. **Dédup de colonnes / pool de voxels** — inchangé (`dedup_intern` + `build_pool`).
   À l'issue, on matérialise pour chaque (niveau, cellule) le descripteur résolu
   `{off, nb, ho}` (`off = distinct[id].offset`, ou canonique vide si `nb==0`).
3. **Chunking + dédup de chunks** (nouveau) :
   - Table de dédup de chunks : clé = hash 128 bits (FNV-1a×2) sur les
     `DTRT_CHUNK_AREA` descripteurs normalisés, en z-order local ; valeur = index
     dans un `chunk_pool` en construction (append-only). Comparaison exacte sur
     collision (stocker les octets normalisés du chunk).
   - Pour chaque niveau (TOUS), grille `cgw=ceil(dim/D)×cgh`, chaque cellule (cx,cy)
     en z-order de grille :
     - `base = min(ho)` sur colonnes non-vides du chunk ; clamp `[-128,127]` ; si
       chunk vide, `base = 0`.
     - Pour chaque slot local (z-order, 0..DTRT_CHUNK_AREA) : hors du domaine réel
       du niveau (`lx>=dim || ly>=dim`, cas des niveaux grossiers sous-remplis) OU
       colonne vide → descripteur canonique `{0,0,0}` ; sinon `{off, nb, (i16)(ho-base)}`.
       **Invariant** : `|ho-base|` tient en i16 (toujours vrai en pratique ; assert).
     - Intern le chunk (256 slots) → `chunk_index` ; écrire `ref={chunk_index, base}`.
4. **Sérialisation** — en-tête, puis par niveau (table chunk OU streams plats),
   puis chunk_pool SoA, puis pool de voxels ; zstd (params v3).

Ordre d'invalidation mémoire/erreurs : mêmes conventions de cleanup que v3.

---

## 5. Algorithme de load (`dtrt_load`, `dtrt.c`)

1. Lire enveloppe, valider `version == 4`, décompresser zstd.
2. Lire en-tête ; valider power-of-2, `width*height`, `mip_level_count`,
   **`chunk_dim == DTRT_CHUNK_DIM`**, et `payload_uncompressed_size` reconstruit.
3. Allouer `voxel_pool`, `chunk_pool` (`chunk_count*DTRT_CHUNK_AREA` colonnes).
4. Par niveau (tous) : allouer `mip_chunk_table[L]` de `cgw*cgh` entrées (un-delta
   les index, lire les bases, packer en `DTR_TerrainChunkRef`).
5. Un-delta le chunk_pool (offsets), lire nb/ho relatifs.
6. `memcpy` le pool de voxels.
7. Validation bornes : pour chaque colonne de chunk non-vide, `off + nb <= voxel_pool_count` ;
   pour chaque ref, `DTR_CHUNKREF_INDEX(ref) < chunk_count`.

`dtrt_free_loaded_map` : free `chunk_pool`, chaque `mip_chunk_table[L]`, `voxel_pool`.

---

## 6. Intégration renderer (`dtr_terrain_renderer.c`) — fetch amorti

C'est le point de perf. La résolution de colonne gagne une indirection (table de
chunk) + un add (base). On l'**amortit sur la traversée** : le rayon reste ~D pas
dans la même cellule de chunk, donc on cache le chunk courant et on ne relit la
table qu'au franchissement.

### 6.1 Précalcul par frame (≤14 niveaux, hors boucle chaude)

Pour chaque niveau, résoudre une fois : `mip_chunk_table[L]` (toujours non-NULL),
les dims niveau `(w>>L, h>>L)` et la grille chunk `cgw=ceil((w>>L)/D)` (pour le
z-order de grille). Aucun tableau plat à distinguer.

### 6.2 Ring de prefetch — ajout

Ajouter un tableau parallèle au ring :
```c
int16_t prefetched_chunk_base[DTR_TERRAIN_RENDERER_PREFETCH_COLUMN_DATA_DISTANCE];
```
Le ring continue de stocker un `DTR_TerrainVoxelColumn*` (adresse stable dans
`chunk_pool`) — `_mm_prefetch` et le deref `->index_start_voxel` (offset global,
inchangé) fonctionnent tels quels.

### 6.3 Résolveur amorti (remplace lignes 306 et 355)

Cache du frontier (une instance ; réutilisée par le fill initial et le refill,
tous deux monotones en distance) :
```c
int      fc_lvl = -1; uint32_t fc_cx = ~0u, fc_cy = ~0u;
const DTR_TerrainVoxelColumn* fc_cols = NULL; int32_t fc_base = 0;
```
Résolution en (col_x, col_y, lvl) (avec `col_x = pmod(rx>>lvl, w>>lvl)`, idem y) —
**sans branche plat**, tout niveau est chunké :
```c
const uint32_t cx = col_x >> DTRT_CHUNK_SHIFT, cy = col_y >> DTRT_CHUNK_SHIFT;
if (lvl != fc_lvl || cx != fc_cx || cy != fc_cy) {           // ~1 fois sur D
    const DTR_TerrainChunkRef ref = level_chunk_table[lvl][xy_to_zorder_index(cx, cy)];
    fc_cols = terrain_map->chunk_pool + (size_t)DTR_CHUNKREF_INDEX(ref) * DTRT_CHUNK_AREA;
    fc_base = DTR_CHUNKREF_BASE(ref);
    fc_lvl = lvl; fc_cx = cx; fc_cy = cy;
}
const uint32_t lx = col_x & (DTRT_CHUNK_DIM-1u), ly = col_y & (DTRT_CHUNK_DIM-1u);
const DTR_TerrainVoxelColumn* slot_col = fc_cols + xy_to_zorder_index(lx, ly);
prefetched_voxel_column[slot] = slot_col;
prefetched_chunk_base[slot]   = (int16_t)fc_base;
_mm_prefetch((const char*)slot_col, _MM_HINT_T0);
```
Seule subsiste la branche d'amortissement (`cx/cy/lvl` changé, ~1/16). Le
franchissement de niveau et le wrap pmod (tiling) l'invalident naturellement. La
lecture out-of-order du ring reste correcte : la base est stockée par slot.

### 6.4 Consommation (ligne ~337)

```c
const DTR_TerrainVoxelColumn current_voxel_column = *prefetched_voxel_column[current_info_index];
const float current_column_height_offset =
    (float)((int32_t)prefetched_chunk_base[current_info_index]
          + (int32_t)current_voxel_column.height_offset);
```
Le prefetch voxel (ligne 333-334) et `index_start_voxel` (ligne 359) sont inchangés.

Coût net attendu : sur ~15 pas/16, un compare + un `xy_to_zorder_index` local + un
add ; la lecture de la table de chunk (dense en cache, z-order) ~1 pas/16.

---

## 7. Surface de migration

- `dtr_terrain_renderer.h` : nouvelle struct + `DTR_TerrainChunkRef` + macros +
  accesseur §2.3 + `#define DTRT_CHUNK_*`.
- `dtrt/dtrt.c` : save §4, load §5, free.
- `dtr_terrain_renderer.c` : précalc §6.1, ring §6.2, résolveur §6.3, conso §6.4.
- `main.cpp:685-687` : bloc suivi-caméra (partiellement commenté, indexation
  linéaire) → passer par `dtr_terrain_column_at` + base.
- `tests/test_dtrt.cpp` : réécrire les accès `map.columns[zorder(...)]` /
  `mip_columns[L]` / alias vers `dtr_terrain_column_at` ; ajouter un test de dédup
  de chunks (deux régions identiques → même `chunk_index`) et de base verticale
  (même forme décalée → même index, base différente).
- Le `chunk_stats.c` (scratch, mesure) reste utile pour re-valider un taux de dédup
  après changement de D.

---

## 8. Invariants & cas limites

- Toute cellule de chunk a un `chunk_index` valide (même un chunk entièrement vide
  dédup vers un chunk canonique « vide ») — **pas de sentinelle NO_CHUNK**.
- Colonne vide (ou slot de padding d'un niveau grossier) = descripteur canonique
  `{0,0,0}` (hash déterministe → les niveaux sous-remplis dédupliquent proprement).
- Base `i8` : la dédup verticale ne fusionne que des chunks dans une bande de 256 ;
  hors bande, correction préservée (le `i16` relatif porte le reste), seule la
  dédup dégrade. Mesuré suffisant pour les maps type heightmap (height = u8).
- Maps < 16 de côté : chaque niveau = un unique chunk sous-rempli. Supporté sans
  cas spécial (hors cible mais correct).
- `chunk_dim` du fichier ≠ compile-time → `DTRT_ERR_BAD_VERSION`.
```
