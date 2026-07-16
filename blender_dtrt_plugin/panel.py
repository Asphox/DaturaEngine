# panel.py - N-panel UI in the 3D viewport (category "DTRT").

import bpy
from bpy.types import Panel

from . import state, rasterizer
from .operators import _fmt_bytes


class DTRT_PT_main(Panel):
    bl_label = "DTRT Terrain"
    bl_idname = "DTRT_PT_main"
    bl_space_type = 'VIEW_3D'
    bl_region_type = 'UI'
    bl_category = "DTRT"

    def draw(self, context):
        layout = self.layout
        props = context.scene.dtrt
        wm = context.window_manager
        busy = getattr(wm, "dtrt_busy", False)

        # --- progress bar (while a modal op runs) -----------------------
        if busy:
            box = layout.box()
            label = wm.dtrt_status or "Traitement..."
            if hasattr(box, "progress"):
                box.progress(factor=wm.dtrt_progress, text=label, type='BAR')
            else:
                box.label(text=label, icon='TIME')
            box.label(text="Echap pour annuler", icon='EVENT_ESC')

        # --- grid -------------------------------------------------------
        box = layout.box()
        box.label(text="Grille", icon='GRID')
        row = box.row(align=True)
        row.prop(props, "grid_x", text="X")
        row.prop(props, "grid_y", text="Y")
        if props.grid_object:
            box.prop(props, "grid_object", text="Objet")
            box.prop(props, "show_grid", toggle=True,
                     icon='HIDE_OFF' if props.show_grid else 'HIDE_ON')
        else:
            box.operator("dtrt.create_grid", icon='ADD')

        # --- target & options ------------------------------------------
        box = layout.box()
        box.label(text="Terrain & echantillonnage", icon='MESH_GRID')
        box.prop(props, "target", text="Cible")
        box.prop(props, "fill_mode")
        box.prop(props, "floor")
        box.prop(props, "color_source")
        box.prop(props, "use_srgb")
        box.prop(props, "surface_thickness")
        row = box.row()
        row.prop(props, "use_numpy")
        if props.use_numpy and rasterizer._np is None:
            row.label(text="numpy absent", icon='ERROR')

        # --- actions ----------------------------------------------------
        col = layout.column(align=True)
        col.scale_y = 1.2
        col.enabled = not busy
        col.operator("dtrt.rasterize", icon='MOD_BUILD')

        # --- stats ------------------------------------------------------
        res = state.LAST_RESULT
        if res is not None:
            s = res.stats
            box = layout.box()
            box.label(text="Statistiques", icon='INFO')
            grid = box.grid_flow(row_major=True, columns=2, even_columns=True)

            def stat(key, name, value):
                # name rendered as a flat operator button -> hover shows its tooltip
                op = grid.operator("dtrt.stat_info", text=name, emboss=False)
                op.key = key
                grid.label(text=value)

            stat("grid", "Grille", s.get("grid", "-"))
            stat("columns", "Colonnes", "%d / %d" % (s.get("non_empty", 0), s.get("total_columns", 0)))
            stat("coverage", "Couverture", "%.1f %%" % s.get("coverage_pct", 0.0))
            stat("reuse", "Reutil. colonnes", "%.1f %%  (%d uniques)" % (
                s.get("column_reuse_pct", 0.0), s.get("distinct_columns", 0)))
            stat("voxels", "Voxels", "%d" % s.get("total_voxels", 0))
            stat("vdedup", "Dedup voxels", "%.1f %%  (pool %d)" % (
                s.get("voxel_dedup_pct", 0.0), s.get("distinct_voxels", 0)))
            stat("vpercol", "Voxels/col (moy/max)", "%.1f / %d" % (
                s.get("avg_voxels", 0.0), s.get("max_voxels", 0)))
            stat("avgheight", "Hauteur (moy)", "%.1f" % s.get("avg_height", 0.0))
            stat("elev", "Elevation min/max", "%d / %d" % (s.get("height_min", 0), s.get("height_max", 0)))
            stat("colors", "Couleurs distinctes", "%d" % s.get("distinct_colors", 0))
            stat("tris", "Triangles / echant.", "%d / %d" % (s.get("triangles", 0), s.get("samples", 0)))
            stat("time", "Temps", "%.2f s" % s.get("time_s", 0.0))

            if "file_size" in s:
                box.separator()
                fg = box.grid_flow(row_major=True, columns=2, even_columns=True)

                def fstat(key, name, value):
                    op = fg.operator("dtrt.stat_info", text=name, emboss=False)
                    op.key = key
                    fg.label(text=value)

                fstat("file", "Fichier", _fmt_bytes(s["file_size"]))
                fstat("payload", "Payload (brut)", _fmt_bytes(s.get("payload_uncompressed", 0)))
                fstat("ratio", "Ratio zstd", "%.1f x" % s.get("compress_ratio", 0.0))
                if "real_pool_bytes" in s:
                    fstat("real_pool", "Pool reel", "%.2f Mo (%d vox)" % (
                        s["real_pool_bytes"] / 1048576.0, s.get("real_pool_voxels", 0)))
                    fstat("real_table", "Table reelle", "%.2f Mo" % (
                        s.get("real_table_bytes", 0) / 1048576.0))
                if "chunk_unique" in s:
                    fstat("chunk_pool", "Chunks uniq/cell", "%d / %d" % (
                        s["chunk_unique"], s.get("chunk_cells", 0)))
                    fstat("chunk_reuse", "Chunks reutil.", "%.1f %%" % s.get("chunk_reuse_pct", 0.0))
                    fstat("chunk_empty", "Chunks vides", "%d  (%d cell.)" % (
                        s.get("chunk_empty", 0), s.get("chunk_empty_cells", 0)))

            # --- warnings ----------------------------------------------
            if res.warnings:
                wb = layout.box()
                wb.label(text="Avertissements", icon='ERROR')
                for level, msg in res.warnings:
                    icon = 'ERROR' if level == 'WARN' else 'INFO'
                    col = wb.column(align=True)
                    col.scale_y = 0.7
                    # wrap long messages over a few lines
                    for i, chunk in enumerate(_wrap(msg, 44)):
                        col.label(text=chunk, icon=icon if i == 0 else 'BLANK1')

        # --- generate ---------------------------------------------------
        box = layout.box()
        box.label(text="Export", icon='EXPORT')
        box.prop(props, "output_path", text="")
        row = box.row()
        row.scale_y = 1.4
        row.enabled = not busy
        row.operator("dtrt.generate", icon='FILE_TICK')


def _wrap(text, width):
    words = text.split()
    lines = []
    cur = ""
    for w in words:
        if len(cur) + len(w) + 1 > width:
            if cur:
                lines.append(cur)
            cur = w
        else:
            cur = (cur + " " + w) if cur else w
    if cur:
        lines.append(cur)
    return lines or [text]


def register():
    bpy.utils.register_class(DTRT_PT_main)


def unregister():
    bpy.utils.unregister_class(DTRT_PT_main)
