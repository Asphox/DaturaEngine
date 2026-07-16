# operators.py - Create Grid / Rasterize / Generate.
#
# Rasterize and Generate are MODAL operators: the work runs as a generator that
# yields progress (0..1); a timer drives it in ~40 ms slices so the UI stays
# responsive and a progress bar (panel + status bar) updates live. ESC cancels.

import os
import time

import bpy
from bpy.types import Operator
from bpy.props import StringProperty

from . import rasterizer, state
from . import dtrt_dll
from .dtrt_dll import DtrtError, read_dtrt_header


def _get_lib(context):
    """Load (and cache on the addon module) the DLL, honoring the preference."""
    from . import get_dll_path, get_cached_lib, set_cached_lib
    lib = get_cached_lib()
    path = get_dll_path(context)
    if lib is not None and lib.path == path:
        return lib
    lib = dtrt_dll.DtrtLib(path)
    set_cached_lib(lib)
    return lib


def _fmt_bytes(n):
    for unit in ("o", "Ko", "Mo", "Go"):
        if n < 1024.0:
            return "%.1f %s" % (n, unit)
        n /= 1024.0
    return "%.1f To" % n


# Mirrors dtr_terrain_renderer.h: resident cost of the v4 chunked column layout
# for a (w, h) map with `chunk_count` unique chunks of side `D`. Returns
# (mip_levels, chunk_table_bytes, chunk_pool_bytes):
#   - chunk table: 4 bytes per chunk cell, all levels (ceil(dim/D)^2 cells);
#   - chunk pool : chunk_count * D*D columns * 8 bytes.
_DTRT_MAX_MIP_LEVELS = 14


def _dtrt_chunk_resident(w, h, chunk_count, D):
    if D <= 0:
        D = 16
    levels = 0
    table_bytes = 0
    L = 0
    while L < _DTRT_MAX_MIP_LEVELS and (w >> L) >= 1 and (h >> L) >= 1:
        lw = w >> L
        lh = h >> L
        cgw = (lw // D) if lw >= D else 1
        cgh = (lh // D) if lh >= D else 1
        table_bytes += cgw * cgh * 4
        levels += 1
        L += 1
    chunk_pool_bytes = chunk_count * D * D * 8
    return levels, table_bytes, chunk_pool_bytes


def _tag_redraw(context):
    for win in context.window_manager.windows:
        for area in win.screen.areas:
            if area.type == 'VIEW_3D':
                area.tag_redraw()


# --------------------------------------------------------------------------
# Create grid
# --------------------------------------------------------------------------

class DTRT_OT_create_grid(Operator):
    bl_idname = "dtrt.create_grid"
    bl_label = "Creer la grille"
    bl_description = "Cree un plan repere 'DTRT_Grid' (deplacable/scalable comme un objet)"
    bl_options = {'REGISTER', 'UNDO'}

    def execute(self, context):
        props = context.scene.dtrt
        h = 0.5
        verts = [(-h, -h, 0.0), (h, -h, 0.0), (h, h, 0.0), (-h, h, 0.0)]
        faces = [(0, 1, 2, 3)]
        mesh = bpy.data.meshes.new("DTRT_Grid")
        mesh.from_pydata(verts, [], faces)
        mesh.update()
        obj = bpy.data.objects.new("DTRT_Grid", mesh)
        obj["is_dtrt_grid"] = True
        obj.display_type = 'WIRE'
        obj.show_in_front = True
        context.scene.collection.objects.link(obj)
        obj.location = context.scene.cursor.location

        tgt = props.target
        if tgt is not None:
            from mathutils import Vector
            corners = [tgt.matrix_world @ Vector(c) for c in tgt.bound_box]
            xs = [c.x for c in corners]
            ys = [c.y for c in corners]
            zs = [c.z for c in corners]
            s = max(max(xs) - min(xs), max(ys) - min(ys), 1.0)
            obj.scale = (s, s, 1.0)
            obj.location = (
                (min(xs) + max(xs)) * 0.5,
                (min(ys) + max(ys)) * 0.5,
                min(zs),
            )

        for o in context.selected_objects:
            o.select_set(False)
        obj.select_set(True)
        context.view_layer.objects.active = obj
        props.grid_object = obj
        self.report({'INFO'}, "Grille creee. Deplace/scale-la pour cadrer le terrain.")
        return {'FINISHED'}


# --------------------------------------------------------------------------
# Modal base: drives a progress generator in timed slices
# --------------------------------------------------------------------------

class _DtrtModalBase:
    _label = "Traitement"
    _timer = None
    _gen = None
    _result = None
    _error = None

    # subclasses implement these
    def _make_gen(self, context):
        raise NotImplementedError

    def _on_finish(self, context, result):
        pass

    def invoke(self, context, event):
        try:
            self._gen = self._make_gen(context)
        except (RuntimeError, DtrtError, OSError) as e:
            self.report({'ERROR'}, str(e))
            return {'CANCELLED'}
        wm = context.window_manager
        wm.dtrt_busy = True
        wm.dtrt_progress = 0.0
        wm.dtrt_status = self._label + "..."
        self._error = None
        self._timer = wm.event_timer_add(0.05, window=context.window)
        wm.modal_handler_add(self)
        _tag_redraw(context)
        return {'RUNNING_MODAL'}

    def modal(self, context, event):
        wm = context.window_manager
        if event.type == 'ESC':
            return self._end(context, cancelled=True)
        if event.type != 'TIMER':
            return {'RUNNING_MODAL'}

        deadline = time.perf_counter() + 0.04
        f = wm.dtrt_progress
        try:
            while time.perf_counter() < deadline:
                f = next(self._gen)
        except StopIteration as e:
            self._result = e.value
            return self._end(context, cancelled=False)
        except (RuntimeError, DtrtError, OSError) as e:
            self._error = str(e)
            return self._end(context, cancelled=True)

        wm.dtrt_progress = 0.0 if f < 0.0 else (1.0 if f > 1.0 else f)
        wm.dtrt_status = "%s %d%%" % (self._label, int(wm.dtrt_progress * 100.0))
        context.workspace.status_text_set("DTRT - %s (Echap pour annuler)" % wm.dtrt_status)
        _tag_redraw(context)
        return {'RUNNING_MODAL'}

    def _end(self, context, cancelled):
        wm = context.window_manager
        if self._timer is not None:
            wm.event_timer_remove(self._timer)
            self._timer = None
        self._gen = None
        wm.dtrt_busy = False
        wm.dtrt_progress = 0.0
        wm.dtrt_status = ""
        context.workspace.status_text_set(None)
        _tag_redraw(context)
        if cancelled:
            if self._error:
                self.report({'ERROR'}, self._error)
            else:
                self.report({'WARNING'}, "Annule.")
            return {'CANCELLED'}
        self._on_finish(context, self._result)
        return {'FINISHED'}

    def execute(self, context):
        # Non-interactive fallback (scripts / headless): run to completion.
        try:
            gen = self._make_gen(context)
            while True:
                try:
                    next(gen)
                except StopIteration as e:
                    self._result = e.value
                    break
        except (RuntimeError, DtrtError, OSError) as e:
            self.report({'ERROR'}, str(e))
            return {'CANCELLED'}
        self._on_finish(context, self._result)
        return {'FINISHED'}


# --------------------------------------------------------------------------
# Rasterize
# --------------------------------------------------------------------------

class DTRT_OT_rasterize(_DtrtModalBase, Operator):
    bl_idname = "dtrt.rasterize"
    bl_label = "Rasteriser"
    bl_description = "Voxelise le terrain (surface) et calcule les statistiques"
    bl_options = {'REGISTER'}
    _label = "Rasterization"

    def _make_gen(self, context):
        self._t0 = time.perf_counter()
        return rasterizer.iter_rasterize(context, context.scene.dtrt)

    def _on_finish(self, context, result):
        result.stats["time_s"] = time.perf_counter() - self._t0
        state.LAST_RESULT = result
        s = result.stats
        self.report({'INFO'}, "Rasterise: %d/%d colonnes, reutilisation %.1f%%, %d voxels (%.2fs)" % (
            s["non_empty"], s["total_columns"], s["column_reuse_pct"],
            s["total_voxels"], s["time_s"]))


# --------------------------------------------------------------------------
# Generate (rasterize if stale -> push columns -> dtrt_save)
# --------------------------------------------------------------------------

def _iter_generate(context, props, lib, path):
    """Generator: rasterize (if needed) + build + save. Yields 0..1, returns
    {'res', 'path'}."""
    res = state.LAST_RESULT
    sig = rasterizer.make_signature(props)
    if res is None or res.signature != sig:
        t0 = time.perf_counter()
        gen = rasterizer.iter_rasterize(context, props)
        while True:
            try:
                f = next(gen)
            except StopIteration as e:
                res = e.value
                break
            yield 0.75 * f                       # rasterization = first 75%
        res.stats["time_s"] = time.perf_counter() - t0
        state.LAST_RESULT = res

    if res is None or res.stats.get("non_empty", 0) == 0:
        raise RuntimeError("Rien a generer (aucune colonne).")

    terrain = lib.new_terrain(res.width, res.height)
    try:
        cols = res.columns
        n = len(cols) or 1
        report = max(2000, n // 100)
        for i, (x, y, ho, data) in enumerate(cols):
            nb = len(data) // 4
            if nb == 0 or nb > dtrt_dll.MAX_VOXELS_PER_COL:
                continue
            if ho < dtrt_dll.HEIGHT_OFFSET_MIN:
                ho = dtrt_dll.HEIGHT_OFFSET_MIN
            elif ho > dtrt_dll.HEIGHT_OFFSET_MAX:
                ho = dtrt_dll.HEIGHT_OFFSET_MAX
            lib.push_column(terrain, data, nb, ho, x, y)
            if (i % report) == 0:
                yield 0.75 + 0.20 * i / n         # pushing = 75%..95%
        yield 0.96                                # zstd save (blocking C call)
        lib.save(terrain, path)
    finally:
        lib.free_terrain(terrain)
    yield 1.0
    return {'res': res, 'path': path}


class DTRT_OT_generate(_DtrtModalBase, Operator):
    bl_idname = "dtrt.generate"
    bl_label = "Generer le .dtrt"
    bl_description = "Ecrit le fichier .dtrt via la DLL (rasterise d'abord si necessaire)"
    bl_options = {'REGISTER'}
    _label = "Generation"

    def _make_gen(self, context):
        self._t0 = time.perf_counter()
        props = context.scene.dtrt
        path = bpy.path.abspath(props.output_path)
        if not path.lower().endswith(".dtrt"):
            path += ".dtrt"
        out_dir = os.path.dirname(path)
        if out_dir and not os.path.isdir(out_dir):
            os.makedirs(out_dir, exist_ok=True)
        lib = _get_lib(context)
        return _iter_generate(context, props, lib, path)

    def _on_finish(self, context, result):
        res = result['res']
        path = result['path']
        hdr = read_dtrt_header(path)
        if hdr:
            ratio = (hdr["uncompressed_size"] / hdr["compressed_size"]) if hdr["compressed_size"] else 0.0
            res.stats["file_size"] = hdr["file_size"]
            res.stats["payload_uncompressed"] = hdr["uncompressed_size"]
            res.stats["payload_compressed"] = hdr["compressed_size"]
            res.stats["compress_ratio"] = ratio

            # Exact v4 counts from the DLL (chunked layout): the real shared voxel
            # pool and the RESIDENT column memory (per-level chunk tables + shared
            # chunk pool). Reported verbatim, no reverse-engineering from file size.
            pool_bytes = 0
            try:
                lib = _get_lib(context)
                info = lib.read_info(path)
                D = info["chunk_dim"]
                levels, table_bytes, chunk_pool_bytes = _dtrt_chunk_resident(
                    res.width, res.height, info["chunk_count"], D)
                pool_bytes = info["voxel_pool_count"] * 4
                res.stats["real_pool_bytes"] = pool_bytes
                res.stats["real_pool_voxels"] = info["voxel_pool_count"]
                res.stats["real_chunk_count"] = info["chunk_count"]
                res.stats["real_table_bytes"] = table_bytes + chunk_pool_bytes
                res.stats["real_mip_levels"] = levels

                # Chunk-usage breakdown (shared pool across all mip levels).
                try:
                    cs = lib.read_chunk_stats(path)
                    total = cs["total_cells"]
                    uniq = cs["unique_chunks"]
                    res.stats["chunk_cells"] = total
                    res.stats["chunk_unique"] = uniq
                    res.stats["chunk_empty"] = cs["empty_chunks"]
                    res.stats["chunk_empty_cells"] = cs["empty_cells"]
                    res.stats["chunk_reuse_pct"] = (100.0 * (total - uniq) / total) if total else 0.0
                except DtrtError:
                    pass
            except DtrtError:
                pass  # older DLL without dtrt_read_info: skip the exact stats

            self.report({'INFO'}, "Genere %s (%s, ratio zstd %.1fx, pool reel %s)" % (
                os.path.basename(path), _fmt_bytes(hdr["file_size"]), ratio,
                _fmt_bytes(pool_bytes)))
        else:
            self.report({'INFO'}, "Genere %s" % path)


# --------------------------------------------------------------------------
# Stat tooltip helper: a no-op operator whose (dynamic) description explains a
# statistic. Rendered flat (emboss=False) as the stat's label so hovering it
# shows the explanation -- Blender only shows tooltips for operators/props.
# --------------------------------------------------------------------------

STAT_DESCRIPTIONS = {
    "grid": "Dimensions de la grille : colonnes X x Y (puissances de 2).",
    "columns": "Colonnes non vides / total (X x Y). Une colonne vide n'a aucun voxel "
               "(hors du terrain).",
    "coverage": "Pourcentage de colonnes contenant au moins un voxel.",
    "reuse": "Pourcentage de colonnes strictement identiques (memes voxels) dedupliquees "
             "par le format .dtrt (1re passe). 'uniques' = nombre de sequences de colonnes "
             "distinctes. Compare sur la couleur quantifiee RGBA8862.",
    "voxels": "Nombre total de voxels emis (runs couleur+hauteur), avant deduplication.",
    "vdedup": "Pourcentage de voxels economises par la deduplication exacte des colonnes. "
              "'pool' = nombre de voxels distincts conserves (estimation ; la DLL fait mieux "
              "via reutilisation de sous-portions + mipmaps).",
    "vpercol": "Voxels par colonne : moyenne / maximum. Un max eleve = colonnes fragmentees.",
    "avgheight": "Hauteur moyenne des colonnes non vides, en voxels.",
    "elev": "Elevation minimale / maximale atteinte (height_offset), en voxels. Doit tenir "
            "dans un int16 [-32768, 32767].",
    "colors": "Nombre de couleurs distinctes apres quantification RGBA8862 (R8 G8 B6 A2).",
    "footprint": "Estimation de la taille du payload NON compresse (pool de voxels + table "
                 "des colonnes, niveau 0). Voir le detail Pool / Table ci-dessous.",
    "vpool_mb": "Taille du POOL DE VOXELS non compresse : voxels distincts x 4 octets "
                "(couleur RGBA8862 3 o + hauteur 1 o). Niveau 0, avant compression zstd.",
    "ctable_mb": "Taille de la TABLE DES COLONNES non compressee : colonnes x 8 octets "
                 "(index_start_voxel 4 o + nb_voxels 2 o + height_offset 2 o). Niveau 0.",
    "tris": "Triangles du maillage traites / nombre total d'echantillons deposes lors de "
            "la voxelisation de surface.",
    "time": "Duree de la rasterization.",
    "file": "Taille du fichier .dtrt sur disque (payload compresse zstd + en-tete 16 o).",
    "payload": "Taille du payload avant compression zstd (tous niveaux de mip inclus).",
    "ratio": "Ratio de compression zstd : taille non compressee / taille compressee.",
    "real_pool": "VRAI pool de voxels du fichier genere, apres dedup exact + reutilisation "
                 "de sous-portions + mipmaps (tous niveaux). Valeur exacte lue dans l'en-tete "
                 "v4 par la DLL (a comparer a l'estimation 'Pool voxels' qui ne compte que le "
                 "dedup exact niveau 0).",
    "real_table": "Memoire RESIDENTE de la table des colonnes (format v4 chunke) : tables de "
                  "chunks par niveau (4 o/cellule) + pool de chunks deduplique "
                  "(chunk_count x 16x16 colonnes x 8 o). C'est ce que le moteur garde en RAM.",
    "chunk_pool": "Chunks du pool partage : 'uniques' = chunks distincts (16x16 colonnes) "
                  "gardes une seule fois ; 'cellules' = total des references de chunks sur TOUS "
                  "les niveaux de mip. Le pool est partage entre niveaux (un meme chunk peut "
                  "servir a plusieurs niveaux).",
    "chunk_reuse": "Pourcentage de cellules de chunk qui reutilisent un chunk deja present "
                   "(dedup) : (cellules - uniques) / cellules. Plus c'est haut, plus la map "
                   "est repetitive et compacte en RAM.",
    "chunk_empty": "Chunks entierement vides (toutes colonnes vides) : 'uniques' = combien de "
                   "chunks distincts sont vides (typiquement 1, le chunk canonique vide) ; "
                   "'cellules' = combien de positions de la grille pointent dessus (zones hors "
                   "terrain / trous).",
}


class DTRT_OT_stat_info(Operator):
    bl_idname = "dtrt.stat_info"
    bl_label = "Info statistique"
    bl_options = {'INTERNAL'}

    key: StringProperty(default="")

    @classmethod
    def description(cls, context, properties):
        return STAT_DESCRIPTIONS.get(properties.key, "")

    def execute(self, context):
        return {'CANCELLED'}


_CLASSES = (DTRT_OT_create_grid, DTRT_OT_rasterize, DTRT_OT_generate, DTRT_OT_stat_info)


def register():
    for c in _CLASSES:
        bpy.utils.register_class(c)


def unregister():
    for c in reversed(_CLASSES):
        bpy.utils.unregister_class(c)
