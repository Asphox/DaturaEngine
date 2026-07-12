# Voxtrot DTRT terrain exporter - Blender addon.
#
# Rasterizes a 3D terrain mesh into the .dtrt voxel-column format using the
# dtrt.dll C library (built from dtrt/dtrt.vcxproj). See README.md.

bl_info = {
    "name": "DTRT Terrain Exporter",
    "author": "Voxtrot",
    "version": (1, 0, 0),
    "blender": (4, 2, 0),
    "location": "View3D > Sidebar (N) > DTRT",
    "description": "Rasterise un terrain 3D au format .dtrt (voxel-space) via dtrt.dll",
    "category": "Import-Export",
}

import os
import importlib

import bpy
from bpy.types import AddonPreferences
from bpy.props import StringProperty

# --- submodules (reload-safe) ------------------------------------------------
from . import dtrt_dll, state, properties, rasterizer, overlay, operators, panel

_MODULES = (dtrt_dll, state, properties, rasterizer, overlay, operators, panel)

if "_LOADED" in locals():
    for m in _MODULES:
        importlib.reload(m)
_LOADED = True


# --- DLL path / cached library ----------------------------------------------

_CACHED_LIB = None


def _bundled_dll_path():
    return os.path.join(os.path.dirname(__file__), "bin", "dtrt.dll")


def get_dll_path(context):
    prefs = context.preferences.addons[__name__].preferences
    p = (prefs.dll_path or "").strip()
    if p:
        p = bpy.path.abspath(p)
        if os.path.isfile(p):
            return p
    return _bundled_dll_path()


def get_cached_lib():
    return _CACHED_LIB


def set_cached_lib(lib):
    global _CACHED_LIB
    _CACHED_LIB = lib


class DTRT_AddonPreferences(AddonPreferences):
    bl_idname = __name__

    dll_path: StringProperty(
        name="dtrt.dll", subtype='FILE_PATH', default="",
        description="Chemin vers dtrt.dll (vide = DLL fournie dans bin/)")

    def draw(self, context):
        layout = self.layout
        layout.prop(self, "dll_path")
        resolved = get_dll_path(context)
        ok = os.path.isfile(resolved)
        layout.label(text="Utilisee: %s" % resolved,
                     icon='CHECKMARK' if ok else 'ERROR')
        if not ok:
            layout.label(text="Introuvable : compile dtrt/dtrt.vcxproj (Release|x64) "
                              "ou renseigne le chemin.", icon='ERROR')


def register():
    bpy.utils.register_class(DTRT_AddonPreferences)
    properties.register()
    operators.register()
    panel.register()
    overlay.register()


def unregister():
    overlay.unregister()
    panel.unregister()
    operators.unregister()
    properties.unregister()
    bpy.utils.unregister_class(DTRT_AddonPreferences)
    state.clear()
    global _CACHED_LIB
    _CACHED_LIB = None


if __name__ == "__main__":
    register()
