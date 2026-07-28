# Revue de code Voxtrot — juillet 2026

> Revue complète du moteur voxel-space Voxtrot et de son écosystème (format `.dtrt`,
> pack de sprites `.dtrs`, ordonnanceur, façade C/C++, démo). Analyse portée sur la
> **qualité du code**, l'**architecture**, les **failles/robustesse** et les
> **optimisations**, en gardant à l'esprit que le moteur est un chemin critique de
> performance.
>
> Périmètre audité : `dtr_terrain_renderer.{c,h}`, `dtr_math.h`, `dtr_task_scheduler.{cpp,hpp}`,
> `dtr_task.*`, `dtr_engine.{cpp,hpp}`, `dtr.{cpp,h}`, `dtr_graphical_context.*`,
> `dtr_draw_command.h`, `dtr_billboard_sprite_renderer.{c,h}`, `dtr_sprite.*`, `dtrs/dtrs.*`,
> `dtrt/dtrt.*`, `dtr_color.h`, `voxtrot.*`, `main.cpp`, `tools/*`, `tests/*`, `Voxtrot-VS.vcxproj`.
> Plugin Blender (Python) non audité en profondeur.

---

> ### 🛠️ Mise à jour du 2026-07-26 — correctifs appliqués
>
> **Lot 1 (bloquants).** Les **4 bugs critiques** et **2 majeurs de correction**
> (`break`→`continue`, ordre de complétion de job + double-détection) ont été corrigés.
>
> **Lot 2 (majeurs sûrs, sans gros travaux).** Sécurité parsing : **caps d'allocation** avant
> `malloc` + bornes `width/height` (`.dtrt`) et `height` (`.dtrs`) ; **garde `nb_task==0`**
> (OOB `tasks[0]` + fuite de job vide) ; **leak `terrain_map`** ; `add_custom_option` respecte
> enfin `option_type` ; `static inline` dans `dtr_math.h` ; garde `#ifndef M_PI`.
>
> **Lot 3 (tests).** Ajout de `tests/test_scheduler.cpp` — 8 cas exerçant le scheduler via
> l'API C (complétion, exactly-once, `nb_task==0`, pinned+poll, shutdown), le moteur SFML-free
> étant compilé dans le projet de test.
>
> **Lot 4 (2ᵉ vague de majeurs).** ✅ **busy-spin 100 % CPU** (#7) : compteur pool dédié
> `m_nb_pending_pool_tasks` pilotant `m_cv`, distinct du compteur global (que les tâches
> épinglées n'affectent plus). ✅ **terminateur `END` garanti** (#10) : dernier slot réservé
> + `terminate_stream()` écrivant toujours un END en borne (juste après la dernière commande,
> ou index 0 → frame droppée si saturation, au lieu d'un flux non terminé → OOB consommateur).
> ✅ **validation NULL aux frontières C** (#17, sous-ensemble ciblé) : `render_frame`,
> `set_graphical_pipeline`, `get_render_resolution`, `terrain_map` NULL, `create_engine` en
> `nothrow`. Nouveaux tests `tests/test_draw_stream.cpp` (terminaison + réservation de slot +
> NULL-safety).
>
> Vérifs : builds **Debug + Release** (MSBuild, exit 0), **28/28 tests** (32 540 assertions),
> smoke-test 6 s sans crash.
>
> Convention des notes ci-dessous : ancienne valeur barrée → nouvelle · ✅ = corrigé le
> 2026-07-26 · 🔧 = encore ouvert. Les numéros de ligne peuvent avoir bougé depuis l'audit.

---

## 1. Résumé exécutif

Voxtrot est un moteur **techniquement ambitieux et globalement bien conçu** : les idiomes
de performance sont de haut niveau (SoA + prefetch en anneau, Morton/BMI2, cache de chunk
amorti, remplissage zbuffer AVX2, scratch TLS sans allocation par frame, réservation
lock-free du buffer de commandes par `fetch_add`). La défense de parsing des formats binaires
est **exemplaire** (reconstruction exacte de la taille attendue puis comparaison stricte,
bornage systématique des index).

L'audit avait remonté **4 bugs critiques confirmés dans le code réel** — **tous corrigés
depuis** (2026-07-26) :

1. ✅ **Débordement de tas** dans le remplissage packé du zbuffer (le chemin le plus chaud),
   déclenché quasiment à chaque frame.
2. ✅ **Réveil perdu** (lost-wakeup) sur la condition variable de l'ordonnanceur → stalls et
   deadlock permanent possible.
3. ✅ **Deadlock à la destruction** de l'ordonnanceur (les workers endormis n'étaient jamais
   réveillés au `join`).
4. ✅ **`std::bad_variant_access`** traversant la frontière `extern "C"` → `std::terminate`.

Restent ouverts (🔧), après les lots 1 → 4 : le **cœur de la gestion d'options** (set/get
int/float type-punnés — la convention « valeur dans le pointeur » est *load-bearing*, seul
`option_type` a été rétabli ; refonte volontairement repoussée car elle casserait les
appelants existants), la **validation NULL des getters restants**, l'**aliasing UB** dans
`dtr_math.h` (non touché — hot path, à mesurer), `dtrs_save` quadratique, le **false sharing**
des compteurs, et la couverture de test des **branches de validation des loaders**
`.dtrt`/`.dtrs` (fuzzing).

### Note globale : ~~12~~ → ~~14~~ → ~~15~~ → **16 / 20**

> Fondations solides et savoir-faire perf réel. Tous les défauts **critiques** et la plupart
> des **majeurs** (concurrence, sécurité parsing, terminaison du flux, NULL-safety ciblée) sont
> désormais corrigés — builds Debug+Release verts, **28/28 tests** (dont scheduler + flux de
> commandes), smoke-test OK. Le plafond restant tient à des majeurs délibérément repoussés car
> à fort risque de régression (refonte des options), à l'aliasing UB du hot path (à mesurer),
> et au trou de tests sur les entrées malformées. Cap réaliste sans refonte : ~17/20.

### Notes par sous-système

| Sous-système | Note | Verdict court |
|---|:---:|---|
| Architecture générale & build | 14/20 | Séparation C/C++ propre, conventions cohérentes ; warnings coupés sur le hot path, AVX2 sans dispatch runtime, couche `voxtrot.*` morte |
| Hot path — terrain renderer | ~~12~~ → **15/20** | ✅ OOB critique et `break`/`continue` corrigés ; idiomes perf excellents. Reste l'UB d'aliasing + qualité |
| Ordonnanceur / concurrence | ~~8~~ → ~~13~~ → ~~14~~ → **16/20** | ✅ 2 deadlocks + complétion prématurée + OOB `nb_task==0` + fuite job vide + **busy-spin 100 % CPU** corrigés, couverts par tests. Reste 🔧 false sharing des compteurs |
| API / ABI (C↔C++) | ~~10~~ → ~~12~~ → **14/20** | ✅ `bad_variant_access`, `add_custom_option`, **`END` garanti**, **NULL guards ciblés** corrigés. Reste 🔧 refonte options set/get, NULL sur getters restants |
| Sprites | 15/20 | ✅ borne `height` corrigée (via `.dtrs`). Reste cap alloc (idem formats), pivot non câblé |
| Formats `.dtrt` / `.dtrs` | ~~15~~ → **16/20** | ✅ caps d'allocation + bornes `width/height`/`height` ajoutés. Reste 🔧 `dtrs_save` quadratique, tests de validation |
| Couche `voxtrot.*` / démo | ~~11~~ → **12/20** | ✅ leak `terrain_map` + garde `M_PI` corrigés. Reste couche morte, duplication de constantes |
| Tests | ~~9~~ → **12/20** | ✅ 8 tests scheduler ajoutés (complétion, exactly-once, `nb_task==0`, pinned+poll, shutdown). Reste 🔧 branches de validation `.dtrt`/`.dtrs` + fuzzing non couverts |

---

## 2. Points d'action prioritaires (à traiter en premier)

| # | Statut | Sujet | Emplacement |
|:-:|:---:|---|---|
| 1 | ✅ Corrigé | OOB tas du remplissage packé zbuffer (corruption + data race inter-tâches) | `dtr_terrain_renderer.c` (fill `[start,end)`) |
| 2 | ✅ Corrigé | `notify_all()` hors `m_cv_mutex` + compteur `relaxed` → réveil perdu / deadlock | `dtr_task_scheduler.cpp` (notify sous mutex) |
| 3 | ✅ Corrigé | Destructeur `= default` + `condition_variable` → deadlock au `join` | `dtr_task_scheduler.{hpp,cpp}` (dtor explicite) |
| 4 | ✅ Corrigé | `std::get<string>` sur alternative `wstring` → `bad_variant_access`/`terminate` | `dtr_engine.cpp:62` |
| 5 | ✅ Corrigé | `break` au lieu de `continue` sur bandes disjointes → trous / occlusion manquée | `dtr_terrain_renderer.c:492` |
| 6 | ✅ Corrigé | Complétion de job détectée **avant** exécution + double-détection | `dtr_task_scheduler.cpp:44,55` |
| 7 | ✅ Corrigé | Tâches épinglées gonflaient le compteur global → busy-spin 100 % CPU des workers | `dtr_task_scheduler.cpp` (compteur pool dédié) |
| 8 | ✅ Corrigé | `uncompressed/compressed_size` alloués sans plafond (DoS fichier hostile) | `dtrt.c` (load + read_info), `dtrs.c` (cap + borne fichier) |
| 9 | 🟡 Partiel | Options : `add_custom_option` respecte enfin `option_type` ✅ ; le type-punning set/get int/float **reste** à refondre 🔧 | `dtr_engine.cpp:29-37,58` |
| 10 | ✅ Corrigé | Terminateur `END` non garanti si le buffer sature → lecture OOB côté consommateur | `dtr_graphical_context.cpp` (`terminate_stream` + slot réservé) |
| 11 | ✅ Corrigé | `width/height` non bornés à 8192 au load `.dtrt` (valeur hors énumération) | `dtrt.c` (validation load) |
| 12 | ✅ Corrigé | Hauteur `.dtrs` validée contre `MAX_DIM` (4096) au lieu de `MAX_HEIGHT` (64) | `dtrs.c:686` |
| 13 | ✅ Corrigé | `terrain_map` chargé jamais libéré (`dtrt_free_loaded_map` manquant) | `main.cpp` (fin `main`) |
| 14 | 🔧 Majeur | Tests : branches de validation / fichiers malformés / fuzzing non couverts | `tests/test_dtr{t,s}.cpp` |
| 15 | ✅ Corrigé | OOB `tasks[0]` si `nb_task == 0` + policy `CurrentThreadAsWorker` (+ fuite job vide) | `dtr_task_scheduler.cpp` (garde `nb_task==0`) |

---

## 3. Architecture générale & configuration de build — **14/20**

### Points forts
- **Séparation de couches lisible et assumée** : `*.h` = API C (`extern "C"`), `*.hpp` =
  internes C++, `*.c` = hot path C11 à flags agressifs, `*.cpp` = glue. Convention de
  nommage `dtr_<noun>_<verb>` / `DTR_PascalCase` / `DTR_C…` cohérente.
- **Documentation Doxygen** dense et exacte dans `dtr.h` (invariants de séquence
  render/clear/poll bien décrits). Le champ `mipmap_aggressiveness` (`dtr_camera.h:26-31`)
  est un modèle de documentation d'API C.
- **Pipeline en struct de pointeurs de fonction** (`frame_started`/`terrain_renderer`/
  `billboard_sprite_renderer`/`frame_ended`) : extension propre.

### Points faibles
- 🟡 **Warnings désactivés sur les fichiers C du hot path** (`Voxtrot-VS.vcxproj:183`,
  `WarningLevel=TurnOffAllWarnings`, `ConformanceMode=false`) — précisément le code le plus
  complexe et le plus dangereux (le OOB #1 et l'UB d'aliasing y vivent). Les autres cibles
  sont pourtant en `EnableAllWarnings`. **Réactiver au moins `Level3`** sur ces fichiers.
- 🟡 **AVX2 imposé sans dispatch runtime** (`EnableEnhancedInstructionSet=AVX2` global) :
  le binaire crashe (`#UD`) sur tout CPU sans AVX2, sans message. Acceptable si la cible est
  connue, mais à documenter comme prérequis matériel dur.
- 🟡 **`BufferSecurityCheck=false` + `ExceptionHandling=false`** en Release : cohérent avec
  la perf, mais cela **masque le OOB #1** (pas de canari, pas de crash immédiat → corruption
  silencieuse). Raison de plus pour corriger #1 et tester sous AddressSanitizer en Debug.
- 🟡 **Chemins SFML absolus** codés en dur dans le `.vcxproj` (`C:\Users\Asphox\...`) —
  déjà noté dans `CLAUDE.md` ; rend le clone hors-machine non buildable sans édition.
- 🟢 **`voxtrot.*` est une couche morte** (voir §9) qui brouille la lecture de
  l'architecture réelle : le « framework » utile est en fait `dtr_*`.

---

## 4. Hot path — terrain renderer & math — ~~12~~ → **15/20**

*(fichiers : `dtr_terrain_renderer.{c,h}`, `dtr_math.h`)*

### Points forts (à préserver)
- 🟢 **Prefetch SoA en anneau** + `_mm_prefetch` T0 à 16/32 steps d'avance
  (`:330-367,389-392`) : idiome mémoire très propre.
- 🟢 **`dtr_chunk_cache`** amortit la relecture de la table de chunks avec invalidation par
  clé lvl/cx/cy (`:44-59`).
- 🟢 **Scratch TLS réutilisé + claim atomique unique par tâche** (`:676-685`) : aucune
  alloc/free par tâche, slices disjointes.
- 🟢 **Remplissage zbuffer 16 entrées/store AVX2** (`:562-563`), **`undrawn_sections` en
  `float`** pour éviter un int→float en boucle chaude tout en gardant des comparaisons
  entières exactes (`:61-70`), **fast path Morton BMI2** `_pdep_u32` (`dtr_math.h:132-135`).
- 🟢 **LOD ray-thinning à stride constant** : le raisonnement (stride = plus grande puissance
  de 2 ≤ `mipmap_aggressiveness`, plafonné à 8, plutôt que `2^(level-1)`) est correct et
  réduit effectivement le shimmer ; couverture des blocs sans trou ni recouvrement.

### Points faibles

| Sév. | Emplacement | Problème | Recommandation |
|:---:|---|---|---|
| ✅ | `:551` | **OOB tas / écriture croisée.** `zb_col_stride = render_height>>1 = 540` packs/colonne ; la boucle scalaire écrivait `zb32[u_visible_end_pack]` = `zb32[540]` quand `u_visible_end == render_height` (pair) → premier pack de la colonne **suivante** (+4 o hors zbuffer sur la dernière colonne ; corruption + data race sur les colonnes internes). **Corrigé** : boucle réécrite pour remplir exactement `[u_visible_start, u_visible_end)` (edges impairs en scalaire, packs 32-bit sur le milieu aligné, `pack_end = hi>>1` exclusif) ; le « tail impair » redondant est supprimé. |
| ✅ | `:492` | `if (u_visible_start == u_visible_end) break;` sortait de **toute** la boucle `undrawn_sections` → bandes disjointes suivantes abandonnées (trous, transparence à travers). **Corrigé** : `break` → `continue`. |
| 🟠 | `dtr_math.h:24-34,59-60,88-111` | **Violation stricte d'aliasing** (`*(uint32_t*)(&x)`) partout → UB en C et C++, fragile sous LTO. | `memcpy` (éliminé par le compilateur) ou `union`. |
| 🟡 | `:501` | `dtr_color_rgba8862_to_rgba8888(...)` recalculée pour chaque `undrawn_section` du même voxel (couleur constante). | Hoister la conversion + le pré-remplissage `cmd.type/left/right/color` avant la boucle `:483`. |
| 🟡 | `:523-545` | Bandes 0-px collabées uniquement si `nb_undrawn_sections == 1` ; sinon elles restent, consomment un slot et peuvent saturer le tableau → bandes droppées (trous). | Retirer les bandes vides par `memmove` quel que soit `nb`. |
| ✅ | `dtr_math.h` | `inline` **sans `static`** dans un header inclus par plusieurs TU C → incohérence de linkage C99/C11. **Corrigé** : `static inline` sur toutes les fonctions du header. |
| 🟡 | `:270,553` | Le schéma packé suppose `render_height` **pair** ; hauteur impaire ⇒ stride faux ⇒ zbuffer corrompu. | `assert((render_height & 1) == 0)` + documenter. |
| 🔵 | `:400,405,497` | `filled_rect.left/right` en `int16_t` alimentés par des `uint16` ⇒ débordement négatif si résolution > 32767 colonnes (OK à 1920). | Documenter la limite. |
| 🔵 | `dtr_math.h:26-32` | `fast_ieee754_fmodf2p` fait l'arithmétique d'exposant en `uint8_t` ; « marche » par wrap fortuit et semble **inutilisée**. | Supprimer ou tester. |
| 🔵 | `:410` | `_mm_rcp_ss` sans raffinement Newton-Raphson (~11-12 bits) : jitter vertical sub-pixel possible au loin. | À surveiller si shimmer indépendant du LOD. |

### LOD ray-thinning (qualité visuelle)
- 🔵 **Crawl des blocs au panoramique** : survivants choisis en espace écran (parité de
  colonne fixe), non ancrés au monde ⇒ le champ lointain « nage ». Compromis classique ;
  le commentaire `:228-231` (« pas de shimmer ») est un peu optimiste. Une jitter temporelle
  ou un ancrage monde atténuerait.
- 🔵 **Double écriture zbuffer near/far** dans un bloc (`:401-406,555`) : incohérence
  d'occlusion sprite possible à la bande de transition `mip_switch_distance`.

---

## 5. Ordonnanceur / concurrence — ~~8~~ → ~~13~~ → **16/20**

*(fichiers : `dtr_task_scheduler.{cpp,hpp}`, `dtr_task.*`, `dtr_engine.*`)*

Architecture générale saine (moodycamel, `shared_ptr` pour la durée de vie des jobs,
`shared_mutex` R/W), mais **la synchronisation contient plusieurs bugs graves**.

| Sév. | Emplacement | Problème | Recommandation |
|:---:|---|---|---|
| ✅ | `:135` | **Réveil perdu.** `m_cv.notify_all()` était appelé **hors** `m_cv_mutex` avec compteur `relaxed` → le `notify` pouvait tomber entre l'évaluation du prédicat et le `wait()` ; sur le dernier lot, `wait_for_job` bloquait **indéfiniment**. **Corrigé** : `notify_all()` désormais sous `std::lock_guard(m_cv_mutex)`. |
| ✅ | `.hpp:28,57` | **Deadlock à la destruction.** `~DTR_CTaskScheduler() = default` + `std::condition_variable` (pas `_any`) → `request_stop()` ne réveillait pas un worker endormi → `join` bloquait. **Corrigé** : destructeur explicite `request_stop()` sur tous → `notify_all()` sous `m_cv_mutex` → `join()` (via `jthread`). |
| ✅ | `:44-45` | **Complétion prématurée.** Ordre `pending--` **puis** `in_progress++` : fenêtre `(0,0)` avant l'exécution → `wait_for_job` rendait la main trop tôt. **Corrigé** : `in_progress++` avant `pending--` (global + par job). |
| ✅ | `:162` | **Busy-spin 100 % CPU.** `execute_tasks_in_thread` incrémentait le compteur **global** `m_nb_pending_tasks` pour des tâches épinglées jamais dépilées par le pool → prédicat des workers toujours vrai → spin à fond tant qu'une tâche épinglée n'était pas pollée. **Corrigé** : compteur dédié `m_nb_pending_pool_tasks` (incrément dans `enqueue_in_pool`, décrément dans `try_dequeue_in_pool`) pilote seul `m_cv` ; le global reste pour le monitoring. |
| ✅ | `:137-140` | **OOB** : avec `nb_task == 0` et policy `CurrentThreadAsWorker`, `tasks[0]` était un accès hors bornes (`tasks` vide). **Corrigé** : garde `nb_task == 0` en tête de `execute_tasks` et `execute_tasks_in_thread`. |
| ✅ | `:55` | Double détection du « dernier » : deux `load` séparés après `fetch_sub` ⇒ deux tâches pouvaient lire `0/0` et entrer toutes deux dans le bloc. **Corrigé** : détection unique via la valeur de retour `fetch_sub(1, acq_rel) - 1 == 0`. |
| 🟡 | `.hpp:58-59,64-65` | **False sharing / contention** : `m_nb_pending_tasks` et `m_nb_tasks_in_progress` adjacents sur la même ligne de cache, 4 RMW atomiques/tâche depuis tous les workers. | `alignas(std::hardware_destructive_interference_size)` ou padding 64 o ; envisager de retirer les compteurs globaux s'ils ne servent qu'au monitoring. |
| 🟡 | `:135` | **Thundering herd** : `notify_all` pour 1 seule tâche réveille N workers dont N-1 se rendorment. | `notify_one` pour tâche unique. |
| ✅ | `:109-143` | Job à 0 tâche inséré dans `m_jobs` mais jamais `erase` → fuite d'entrée par appel. **Corrigé** par la même garde `nb_task == 0` (id rendu sans insertion). |
| 🔵 | `:293-306` | moodycamel utilisé **sans** `Producer/ConsumerToken` (producteur implicite = lookup + contention). | Tokens par thread sous charge. |
| 🔵 | `:227-232` | `poll_tasks_in_current_thread` ne dépile **qu'une** tâche par appel. | `while (try_dequeue…)`. |
| 🔵 | `dtr_engine.cpp:5` | Identité de thread réduite via `std::hash<thread::id>` : collision théorique possible. | Documenter. |

**Point positif** : la durée de vie des `CJobInfo` est correcte (copie du `shared_ptr` sous
`shared_lock` avant usage, survit à l'`erase`), et `wait_for_job` **notifie sous le mutex**
du job (`:57-60`) — l'idiome correct, désormais **répliqué sur `m_cv`** (voir correctif ✅ ci-dessus).

---

## 6. API / ABI (façade C ↔ C++) — ~~10~~ → ~~12~~ → **14/20**

*(fichiers : `dtr.{cpp,h}`, `dtr_engine.{cpp,hpp}`, `dtr_graphical_context.*`, `dtr_draw_command.h`)*

> Note importante : contrairement à la formulation de `CLAUDE.md`, il n'y a **pas** de « deux
> layouts à synchroniser » pour `DTR_Engine`/`DTR_GraphicalContext` — ce sont des **handles
> opaques** jamais définis côté C, donc sans couplage de layout (idiome propre et correct).
> Le vrai couplage porte sur les POD réellement partagés (`DTR_Camera`, `DTR_DrawCommand`,
> `zbuffer16_t`), qui sont cohérents.

| Sév. | Emplacement | Problème | Recommandation |
|:---:|---|---|---|
| ✅ | `dtr_engine.cpp:62` | `std::get<std::string>` dans la branche `holds_alternative<std::wstring>` → `bad_variant_access` → exception traversant `extern "C"` → `std::terminate`. **Corrigé** : `std::get<std::wstring>(...)`. |
| ✅ | `dtr.cpp:34-38` | `dtr_engine_add_custom_option` **ignorait `option_type`** et forçait `DTR_OT_Pointer` → options int/float/string impossibles. **Corrigé** : `option_type` est transmis. |
| 🟠 | `dtr_engine.cpp:29-37,58` | **Sémantique set/get d'options incohérente et cassée** : int/float sont type-punnés *dans* les bits du pointeur (UB d'aliasing), tandis que pointer/string sont déréférencés ; `get_option` tronque le float en `int`. Round-trip impossible pour `Float`. | Convention unique « pointeur-vers-valeur » appliquée set **et** get. |
| ✅ | `dtr_graphical_context.cpp` | **`END` non garanti à la saturation.** Si le buffer saturait, le `push` final du END échouait → le consommateur « walk jusqu'à END » lisait **hors** du dernier index valide. **Corrigé** : `push_n_draw_commands` réserve la dernière case (capacité effective = size-1), et `terminate_stream()` écrit toujours un END en borne — juste après la dernière commande, ou index 0 (frame droppée) si saturation. |
| 🟡 | `dtr.cpp` | **Validation NULL des handles / OUT-params.** **Corrigé (sous-ensemble ciblé)** : `render_frame` (context + terrain_map), `set_graphical_pipeline` (context + pipeline), `get_render_resolution` (context + OUT), `create_engine` en `nothrow`. 🔧 **Reste** : généraliser aux getters restants (`get_camera`/`get_zbuffer`/…) qui déréférencent encore un handle NULL. |
| 🟡 | `dtr_engine.cpp:59-62` + `dtr.h:64` | `get_option` renvoie `c_str()` d'une string interne alors que le `shared_lock` est déjà relâché → pointeur invalidable par un `set_option` concurrent, alors que la doc annonce « thread-safe ». | Copier dans un buffer appelant, ou corriger la doc. |
| 🟡 | `dtr.cpp:118-125` | `is_job_completed` prend le verrou du scheduler **deux fois** (TOCTOU + contention) : une tâche migrant pending→in_progress entre les deux lectures ⇒ faux « completed ». | Requête combinée atomique côté scheduler. |
| 🟡 | `dtr_graphical_context.cpp:70-72` + `dtr.cpp:160` | `get_zbuffer()` renvoie un pointeur brut ; `set_render_resolution` planifie un `resize()` (réalloc) → pointeur conservé par un worker à travers un changement de résolution = **dangling**. | Documenter l'invariant « ne pas conserver le pointeur zbuffer au-delà de la frame ». |
| 🔵 | `dtr_engine.cpp:15` ; `dtr.cpp:200` | Identifiants réservés `__init_base_options`, `dtr__render_context_sprites` (`__` réservé à l'implémentation). | Renommer. |
| 🔵 | `dtr.cpp:145-209` | `reinterpret_cast` **no-op** sur des types déjà identiques (`get_camera`, `get_zbuffer`…) : bruit qui suggère à tort une conversion de layout. | `static_cast`/référence directe. |

**Point positif** : le cœur lock-free (`push_n_draw_commands`, `fetch_add` unique, slices
disjointes, refus des plages dépassant la capacité `dtr_graphical_context.cpp:94-96`) est
**correct et bien commenté**.

---

## 7. Sprites — **15/20**

*(fichiers : `dtr_billboard_sprite_renderer.{c,h}`, `dtr_sprite.*`)*

Sous-système de bonne facture : clipping colonne-par-colonne contre le zbuffer **correct** et
cohérent avec le terrain, occlusion inter-sprites indépendante de l'ordre de dessin, mémoire
d'instances saine (adresses stables → handles opaques valides), fusion horizontale correcte.

| Sév. | Emplacement | Problème | Recommandation |
|:---:|---|---|---|
| 🟠 | `dtrs.c:596-598` | Allocation non bornée `uncompressed/compressed_size` (voir §8). | Plafonner avant `malloc`. |
| 🟠 | `dtrs.c:686` | Hauteur validée contre `MAX_DIM` (4096) au lieu de `MAX_HEIGHT` (64) → amplification mémoire pilotée par le fichier (`realloc` ~67 Mo/sprite). | `sp->height > DTRS_MAX_HEIGHT → CORRUPT`. |
| 🟡 | `dtr_sprite.cpp:72` | Quantification de profondeur par **troncature** `(uint32_t)` alors que le terrain fait un **arrondi** `dtr_fast_pf_to_u32` → off-by-one d'occlusion à la frontière sprite/terrain (z-fighting ponctuel). Le commentaire dit vouloir « exactly like the terrain » mais l'arrondi manque. | `dtr_fast_pf_to_u32(comp_distance)`. |
| 🟡 | `dtr_sprite.h:33` / renderer `:49-50` | **Pivot non câblé** : `DTR_SPRITE_PIVOT_FEET` déclaré et stocké mais le sampler projette toujours autour du centre → pivot inerte. | Implémenter ou documenter comme non supporté. |
| 🔵 | `dtr_sprite.cpp:150,215` | `decode_grid` décode la grille entière par sprite/frame même pour un sprite lointain/hors-champ ; échantillonnage texel à foulée `W` (peu cache-friendly). | Décodage paresseux des colonnes échantillonnées + cache de grille inter-frame. |
| 🔵 | `dtr_billboard_sprite_renderer.h:9,69` | `#endif __cplusplus` (tokens en trop), garde de fin typo. | Cosmétique. |

**Points positifs** : indices zbuffer/texel tous clampés (pas d'OOB), accès zbuffer colonne
contiguë (cache-friendly), scratch `thread_local` réutilisé avec `gen` au lieu de `memset`.

---

## 8. Formats binaires `.dtrt` / `.dtrs` & sécurité du parsing — ~~15~~ → **16/20**

*(fichiers : `dtrt/dtrt.*`, `dtrs/dtrs.*`, `dtr_color.h`, `docs/dtrt_v4_chunked_layout.md`)*

**Architecture de parsing exemplaire.** Les deux loaders suivent le même schéma défensif :
en-tête fixe → décompression zstd dans un buffer **de taille exactement déclarée** (donc
`ZSTD_decompress` ne peut pas déborder) → **reconstruction de la taille attendue du payload
et comparaison stricte** (`need == uncompressed_size` / `expected == uncompressed_size`). Ce
contrôle unique garantit que tous les parcours de section restent dans le buffer. **Aucune
corruption mémoire déclenchable par fichier forgé n'a été trouvée dans les loaders.**

| Sév. | Emplacement | Problème | Recommandation |
|:---:|---|---|---|
| ✅ | `dtrt.c` (load + read_info) ; `dtrs.c` | **DoS / alloc non bornée.** `uncompressed/compressed_size` (u32 du fichier) passés à `malloc` sans plafond → un fichier de 17 o pouvait demander ~4 Gio. **Corrigé** : avant tout `malloc`, `compressed_size` est borné par les octets réellement restants dans le fichier (`ftell`/`fseek`) et `uncompressed_size` est plafonné à 2 GiB. |
| ✅ | `dtrt.c` (validation load) | `width/height` validés « pow2 » mais **pas bornés à 8192** → valeur hors `DTR_ETerrainMapDimension`. **Corrigé** : `width > 8192 \|\| height > 8192` rejeté au load. |
| ✅ | `dtrs.c:686` | Hauteur validée contre `MAX_DIM` (4096) au lieu de `MAX_HEIGHT` (64). **Corrigé** : borne `DTRS_MAX_HEIGHT`. |
| 🟠 | `dtrs.c:278-290,418` | **`dtrs_save` quadratique** : dédup de colonnes par recherche de sous-chaîne linéaire (≈ O(colonnes × pool × H)), alors que `.dtrt` utilise un index haché (`dtrt.c:322-455`). Lent sur un vrai pack (nombreux angles/frames). | Porter l'index haché de `dtrt.c`. |
| 🟡 | `dtrs.c:850-861` | Offsets de colonnes non validés au load (troncature silencieuse plutôt que rejet). | Valider `off + cnt ≤ pool_voxels` en une passe. |
| 🟡 | `dtr_color.h:40-41` ; `dtrt.c:1253` | `DTR_ColorRGBA8862` (bitfield `b:6/a:2`) écrit par `memcpy` brut : ordre d'allocation des bitfields *implementation-defined* → `.dtrt` non portable entre toolchains. | Packing manuel `(b & 0x3F) | (a << 6)` (déjà fait côté `dtrs.c:314`), ou documenter « même toolchain ». |
| 🔵 | `dtrs.c:653` | `total_anims` du fichier alloue ~28 o/entrée : quelques Mo → plusieurs Go résidents (lié au DoS ci-dessus). | Plafonner. |

**Points positifs** : endianness explicite little-endian partout (portable), bornage
systématique des index en arithmétique `uint64_t` (anti-overflow avant `malloc`),
`windowLog` cohérent avec la limite décodeur par défaut, chemins de nettoyage d'erreur sans
double-free, `dtrt_read_info` en décompression **streaming** de l'en-tête seul.

---

## 9. Couche `voxtrot.*` & démo `main.cpp` — ~~11~~ → **12/20**

### `voxtrot.*` : couche vestigiale
- 🟠 `voxtrot.cpp:1-263` : **entièrement commenté** (ancien renderer logiciel obsolète) —
  compile un `.obj` vide. Ce n'est **pas** une scène scratch protégée par `CLAUDE.md`.
- 🟠 `voxtrot.h` : header public **vide** (aucune API).
- 🟠 `voxtrot.hpp:64-97` : `CRenderMap`/`stRenderMap`/`vxtr::ColorRGBA8888` **inutilisés**
  (reliques dupliquant ce que `dtr_*` fait déjà). `main.cpp` n'en tire que `WIDTH`, `HEIGHT`,
  `M_PI`.
- **Recommandation** : archiver hors build (retirer du `.vcxproj`) ou supprimer ; ne garder
  que les constantes réellement utilisées. Cela clarifierait que la vraie couche « framework »
  est `dtr_*`.

### `main.cpp` (harnais de démo — nettoyage massif à éviter par consigne)
| Sév. | Emplacement | Problème | Recommandation |
|:---:|---|---|---|
| ✅ | `:513,762-765` | `terrain_map` chargé par `dtrt_load` mais **jamais** `dtrt_free_loaded_map` → leak. **Corrigé** : `dtrt_free_loaded_map(&terrain_map)` ajouté en fin de `main`. |
| 🟡 | `:531-532` vs `voxtrot.hpp:10-11` | Résolution dupliquée en dur (`1920/1080`) ; `VTC2SFML` mélange `WIDTH/HEIGHT` (fenêtre) et `render_width/height` (rendu). | Source unique. |
| ✅ | `voxtrot.hpp:13` | `#define M_PI` inconditionnel → redéfinition possible (C4005). **Corrigé** : entouré d'un `#ifndef M_PI`. |
| 🟡 | `:97,122-141` | `VTC2SFML` : 6 `append` par span sans `reserve` → cascade de réallocs à la première frame (jusqu'à ~1M spans × 6). | `resize`/`reserve` amorti sur le compte de la frame précédente + écriture indexée. |
| 🔵 | `:90-91,152-153` | Locales `camera`/`zbuffer` récupérées et non utilisées dans `VTC2SFML`. | Retirer. |

**Points positifs** : ordre de pipeline **conforme au contrat** (`poll → clear → update →
render`), gestion événements/souris SFML 3 correcte (mouse-look gardé par `hasFocus`, pas de
saut au retour de focus), mouvement en delta-time borné, stitching TriangleStrip par
sommets dégénérés correctement raisonné, **un seul `window.draw` par frame**.

---

## 10. Tests — ~~9~~ → **12/20**

*(fichiers : `tests/test_dtrt.cpp`, `tests/test_dtrs.cpp`, doctest)*

- 🟢 **Bien couvert** : round-trip fonctionnel (dédup exacte, réutilisation de sous-colonne,
  dédup de chunks + base verticale, axes anim/frame/angle, métadonnées, round-trip
  pixel-exact), z-order sans dépendance BMI2.
- 🟠 **Trou majeur — les branches de validation ne sont PAS testées.** Seuls `bad magic` et
  `fichier absent` le sont. Non testés : fichier tronqué, mauvaise version, `need`/`expected`
  incohérent (le contrôle de sécurité central !), index de chunk / tranche voxel hors borne,
  `first_anim`/`first_column`/`name_off` hors borne, blob de chaînes non NUL-terminé,
  `width/height` hors énum. **Toutes les corrections de sécurité proposées au §8 seraient
  sans filet de non-régression.**
- 🟠 **Aucun fuzzing.** Un test « bit-flip + troncature d'un fichier valide → attend
  `!= OK` sans crash, sous AddressSanitizer » attraperait la plupart des régressions.
- 🟡 Mips **non vérifiés en contenu** (seul le niveau 0 l'est) — toute la logique de
  `merge_4_columns` (vote d'occupation, RLE couleur, plancher) non testée.
- 🟡 `.dtrs` : chemins de **transparence** (tête/queue, gaps internes) et hauteur 64 non
  exercés ; `mkpix` produit toujours `a=255`.
- ✅ **Tests scheduler ajoutés** (`tests/test_scheduler.cpp`, 8 cas, exercés via l'API C) :
  complétion de job (retour de `wait_for_job` **après** exécution — 2000 itérations),
  exactly-once sur 256 tâches, non-double-complétion, garde `nb_task==0`, `CurrentThreadAsWorker`,
  tâches épinglées + `poll`, et **create/destroy avec workers au repos** (verrouille le
  correctif du destructeur). Le moteur (SFML-free) est compilé dans le projet de test.
- 🟠 **Reste** : le **renderer** et surtout les **branches de validation** des loaders
  `.dtrt`/`.dtrs` (malformed inputs, fuzzing sous ASan) ne sont toujours pas testés — c'est
  désormais le principal trou de couverture.
- **Recommandation** : (1) suite « malformed inputs » couvrant chaque `return …_CORRUPT`,
  (2) fuzzing sous ASan, (3) vérification de contenu d'un niveau de mip, (4) sprite avec
  transparence + hauteur 64, (5) tests de complétion/parallélisme du scheduler.

---

## 11. Feuille de route recommandée

**Sprint 1 — Correction (bloquants) — ✅ FAIT le 2026-07-26**
1. ✅ OOB zbuffer `#1` (remplissage `[start,end)`) + `break→continue` `#5`.
2. ✅ Les deux deadlocks de l'ordonnanceur (`#2` notify sous mutex, `#3` destructeur explicite).
3. ✅ `#4` (`bad_variant_access`) + ordre de complétion `#6` (+ double-détection).
   → Builds Debug **et** Release verts (exit 0), smoke-test 6 s sans crash.
   ⏳ **Reste à faire dans ce sprint** : ajouter AddressSanitizer en Debug + un test qui rend
   une frame « terrain plein écran » pour verrouiller le correctif `#1` en non-régression.

**Sprint 2 — Sécurité & robustesse — ✅ FAIT le 2026-07-26 / 2026-07-28**
4. ✅ Plafonner les allocations de chargement (`#8`), borner `width/height` (`#11`, `#12`).
   ✅ OOB `nb_task==0` + fuite de job vide (`#15`). ✅ `add_custom_option` respecte `option_type`.
5. ✅ Terminateur `END` garanti (`#10`) + ✅ validation NULL ciblée aux frontières C (`#17`).
6. 🔧 **Reste (repoussé)** : refonte du cœur des options (set/get int/float type-punnés, `#9`) —
   la convention « valeur dans le pointeur » est *load-bearing* (lue par le terrain renderer),
   la changer casserait les appelants → nécessite un vrai passage API, pas un petit fix.

**Sprint 3 — Perf & qualité**
7. ✅ Busy-spin des tâches épinglées (`#7`). 🔧 **Reste** : false sharing des compteurs,
   `notify_one`, tokens moodycamel.
8. 🔧 Hoisting couleur, bandes 0-px, `VTC2SFML` pré-dimensionné ; ✅ `static inline` fait ;
   🔧 fin de l'aliasing par pointeur dans `dtr_math.h` (hot path — à mesurer avant).
9. 🔧 `dtrs_save` non quadratique.

**Sprint 4 — Tests & dette**
10. ✅ Tests scheduler (`tests/test_scheduler.cpp`) + ✅ flux de commandes / NULL-safety
    (`tests/test_draw_stream.cpp`). 🔧 **Reste** : suite « malformed inputs » (loaders) +
    fuzzing ASan + tests de contenu des mips.
11. ✅ leak `terrain_map` corrigé. 🔧 **Reste** : assainir la couche `voxtrot.*` morte,
    réactiver les warnings sur le hot path C.

---

*Rapport généré le 2026-07-24, révisé le 2026-07-26 après application des correctifs
critiques/majeurs (marqués ✅). Les numéros de ligne référencent l'état du dépôt au moment de
la revue initiale (branche `master`) et peuvent avoir légèrement bougé depuis les correctifs.*
