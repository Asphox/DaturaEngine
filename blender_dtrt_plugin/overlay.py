# overlay.py - GPU viewport drawing of the DTRT grid.
#
# The grid object is a unit plane; we draw its X*Y subdivisions on top using the
# gpu module rather than baking millions of mesh edges. Drawn divisions are
# capped (_MAX_DRAW_LINES) so an 8192 grid stays interactive -- the cap only
# affects the *preview*, not the actual rasterization.

import bpy
import gpu
from gpu_extras.batch import batch_for_shader
from mathutils import Vector

_MAX_DRAW_LINES = 64
_HALF = 0.5

_handle = None
_shader = None


def _get_shader():
    global _shader
    if _shader is None:
        try:
            _shader = gpu.shader.from_builtin('UNIFORM_COLOR')        # Blender 4.x
        except Exception:
            _shader = gpu.shader.from_builtin('3D_UNIFORM_COLOR')     # Blender 3.x
    return _shader


def _draw():
    ctx = bpy.context
    scene = getattr(ctx, "scene", None)
    if scene is None:
        return
    props = getattr(scene, "dtrt", None)
    if props is None or not props.show_grid:
        return
    grid = props.grid_object
    if grid is None or grid.name not in scene.objects:
        return

    X = int(props.grid_x)
    Y = int(props.grid_y)
    dx = min(X, _MAX_DRAW_LINES)
    dy = min(Y, _MAX_DRAW_LINES)

    M = grid.matrix_world
    coords = []
    for i in range(dx + 1):
        u = -_HALF + i / dx
        coords.append(M @ Vector((u, -_HALF, 0.0)))
        coords.append(M @ Vector((u,  _HALF, 0.0)))
    for j in range(dy + 1):
        v = -_HALF + j / dy
        coords.append(M @ Vector((-_HALF, v, 0.0)))
        coords.append(M @ Vector(( _HALF, v, 0.0)))

    shader = _get_shader()
    gpu.state.blend_set('ALPHA')
    gpu.state.line_width_set(1.0)
    batch = batch_for_shader(shader, 'LINES', {"pos": coords})
    shader.bind()
    # cyan, slightly transparent; brighter border drawn second
    shader.uniform_float("color", (0.15, 0.7, 1.0, 0.55))
    batch.draw(shader)

    border = [
        M @ Vector((-_HALF, -_HALF, 0.0)), M @ Vector(( _HALF, -_HALF, 0.0)),
        M @ Vector(( _HALF, -_HALF, 0.0)), M @ Vector(( _HALF,  _HALF, 0.0)),
        M @ Vector(( _HALF,  _HALF, 0.0)), M @ Vector((-_HALF,  _HALF, 0.0)),
        M @ Vector((-_HALF,  _HALF, 0.0)), M @ Vector((-_HALF, -_HALF, 0.0)),
    ]
    gpu.state.line_width_set(2.0)
    bborder = batch_for_shader(shader, 'LINES', {"pos": border})
    shader.bind()
    shader.uniform_float("color", (0.1, 0.9, 1.0, 0.95))
    bborder.draw(shader)

    gpu.state.line_width_set(1.0)
    gpu.state.blend_set('NONE')


def register():
    global _handle
    if _handle is None:
        _handle = bpy.types.SpaceView3D.draw_handler_add(_draw, (), 'WINDOW', 'POST_VIEW')


def unregister():
    global _handle, _shader
    if _handle is not None:
        bpy.types.SpaceView3D.draw_handler_remove(_handle, 'WINDOW')
        _handle = None
    _shader = None
