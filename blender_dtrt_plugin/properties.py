# properties.py - scene-level settings for the DTRT exporter.

import bpy
from bpy.props import (
    EnumProperty, PointerProperty, BoolProperty, StringProperty, FloatProperty,
    IntProperty,
)
from bpy.types import PropertyGroup


def _redraw_3d(self, context):
    """Property update callback: refresh every 3D viewport (grid overlay)."""
    wm = context.window_manager
    if not wm:
        return
    for win in wm.windows:
        for area in win.screen.areas:
            if area.type == 'VIEW_3D':
                area.tag_redraw()


# Powers of two 1..8192, matching DTR_ETerrainMapDimension.
_POW2_ITEMS = [(str(1 << i), str(1 << i), "%d cells" % (1 << i)) for i in range(0, 14)]


def _poll_mesh(self, obj):
    return obj.type == 'MESH'


def _poll_grid(self, obj):
    return obj.type == 'MESH'


class DtrtProps(PropertyGroup):
    # --- grid -------------------------------------------------------------
    grid_x: EnumProperty(
        name="Grille X", description="Nombre de colonnes en X (puissance de 2)",
        items=_POW2_ITEMS, default="256", update=_redraw_3d)
    grid_y: EnumProperty(
        name="Grille Y", description="Nombre de colonnes en Y (puissance de 2)",
        items=_POW2_ITEMS, default="256", update=_redraw_3d)

    grid_object: PointerProperty(
        name="Objet grille", type=bpy.types.Object, poll=_poll_grid,
        description="Plan repere definissant l'emprise/orientation de la grille",
        update=_redraw_3d)

    show_grid: BoolProperty(
        name="Afficher la grille", default=True,
        description="Dessiner les subdivisions de la grille dans la vue 3D",
        update=_redraw_3d)

    # --- target & sampling -----------------------------------------------
    target: PointerProperty(
        name="Terrain", type=bpy.types.Object, poll=_poll_mesh,
        description="Maillage 3D du terrain a rasteriser")

    fill_mode: EnumProperty(
        name="Remplissage",
        description="Comment remplir le 'plein' lors de la voxelisation de surface",
        items=[
            ('SHELL_FLOOR', "Coques + sol plein",
             "Voxelise les surfaces ET remplit du sol de chaque colonne jusqu'au plan "
             "de la grille (tunnels = air entre surfaces). Recommande."),
            ('SHELL_HOLLOW', "Coques creuses",
             "Voxelise uniquement les surfaces (murs/sols/plafonds), le reste est de l'air."),
        ],
        default='SHELL_FLOOR')

    floor: EnumProperty(
        name="Sol",
        description="Base du remplissage 'sol plein'",
        items=[
            ('GRID_PLANE', "Plan de la grille", "Le sol est le plan de l'objet grille (Z local = 0)"),
            ('MESH_MIN', "Bas du maillage", "Le sol est le point le plus bas du terrain"),
        ],
        default='GRID_PLANE')

    color_source: EnumProperty(
        name="Couleur",
        items=[
            ('AUTO', "Auto", "Sommets si presents, sinon texture, sinon matiere"),
            ('VERTEX', "Sommets", "Color attribute actif (vertex colors)"),
            ('TEXTURE', "Texture", "Image branchee sur la Base Color, echantillonnee a l'UV de l'impact"),
            ('MATERIAL', "Matiere", "Base Color du materiau (ou diffuse_color)"),
        ],
        default='AUTO')

    use_srgb: BoolProperty(
        name="Conversion sRGB", default=True,
        description="Convertir les couleurs lineaires de Blender en sRGB (rendu plus fidele)")

    surface_thickness: IntProperty(
        name="Epaisseur surfaces", default=1, min=0, max=4,
        description="Epaissit les surfaces le long de leur normale (en cellules) pour "
                    "eviter les fentes sur les murs diagonaux (0 = desactive)")

    use_numpy: BoolProperty(
        name="Accelerer (numpy)", default=True,
        description="Vectorise la voxelisation avec numpy (bien plus rapide). "
                    "Decocher pour revenir au chemin Python pur (debug/repli)")

    # --- output -----------------------------------------------------------
    output_path: StringProperty(
        name="Fichier .dtrt", subtype='FILE_PATH', default="//terrain.dtrt",
        description="Chemin du fichier .dtrt a generer")


def register():
    bpy.utils.register_class(DtrtProps)
    bpy.types.Scene.dtrt = PointerProperty(type=DtrtProps)
    # Transient progress state for the modal operators (on WindowManager so it
    # doesn't tag the depsgraph on every update).
    WM = bpy.types.WindowManager
    WM.dtrt_busy = BoolProperty(default=False)
    WM.dtrt_progress = FloatProperty(default=0.0, min=0.0, max=1.0)
    WM.dtrt_status = StringProperty(default="")


def unregister():
    WM = bpy.types.WindowManager
    del WM.dtrt_status
    del WM.dtrt_progress
    del WM.dtrt_busy
    del bpy.types.Scene.dtrt
    bpy.utils.unregister_class(DtrtProps)
