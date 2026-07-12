# rasterizer.py - voxelize a 3D mesh into .dtrt columns by SURFACE VOXELIZATION.
#
# Unlike a top-down heightfield, every mesh triangle is splatted into the voxel
# cells its surface passes through (sampled densely enough that no voxel is
# missed), each voxel coloured by the surface (texture / vertex / material) at
# that point. This captures vertical walls with per-height colours, tunnels,
# overhangs and OPEN/non-watertight meshes (dust2-style level shells) -- none of
# which a vertical-ray method can do.
#
# Per column the deposited voxels are then RLE-encoded into the .dtrt format:
# each transition (air<->solid, or two different solid colours) is at least one
# voxel tall. With the "shell + floor fill" mode each column is additionally
# filled solid from its lowest surface down to the grid plane (solid ground;
# tunnels stay as air gaps between surfaces).

import array
import math
import time
from mathutils import Vector

try:
    import numpy as _np
except Exception:
    _np = None

from .dtrt_dll import (
    pack_color, AIR_COLOR3,
    MAX_VOXELS_PER_COL, HEIGHT_OFFSET_MIN, HEIGHT_OFFSET_MAX, MAX_VOXEL_RUN,
)

_GRID_LOCAL_HALF = 0.5
_OVERSAMPLE = 1.4                 # samples per voxel edge (>1 to avoid gaps)
_MAX_K = 1024                     # cap subdivisions per triangle edge
_SAMPLE_WARN = 40_000_000         # warn above this estimated sample count


def _elen(a, b):
    dx = a[0] - b[0]; dy = a[1] - b[1]; dz = a[2] - b[2]
    return math.sqrt(dx * dx + dy * dy + dz * dz)


# --------------------------------------------------------------------------
# Result container
# --------------------------------------------------------------------------

class RasterResult:
    __slots__ = ("width", "height", "columns", "stats", "warnings", "signature")

    def __init__(self):
        self.width = 0
        self.height = 0
        self.columns = []        # list of (x, y, height_offset, voxel_bytes)
        self.stats = {}
        self.warnings = []       # list of (level, message); level in {'WARN','INFO'}
        self.signature = None


# --------------------------------------------------------------------------
# Colour helpers
# --------------------------------------------------------------------------

def _lin2srgb(c):
    if c <= 0.0031308:
        v = 12.92 * c
    else:
        v = 1.055 * (c ** (1.0 / 2.4)) - 0.055
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)


def _srgb2lin(c):
    if c <= 0.04045:
        return c / 12.92
    return ((c + 0.055) / 1.055) ** 2.4


def _to8(r, g, b, use_srgb):
    if use_srgb:
        r, g, b = _lin2srgb(r), _lin2srgb(g), _lin2srgb(b)
    ri = int(r * 255.0 + 0.5)
    gi = int(g * 255.0 + 0.5)
    bi = int(b * 255.0 + 0.5)
    if ri < 0: ri = 0
    elif ri > 255: ri = 255
    if gi < 0: gi = 0
    elif gi > 255: gi = 255
    if bi < 0: bi = 0
    elif bi > 255: bi = 255
    return ri, gi, bi


def _principled_or_diffuse(mat):
    if mat is None:
        return None
    if mat.use_nodes and mat.node_tree:
        for n in mat.node_tree.nodes:
            if n.type == 'BSDF_PRINCIPLED':
                bc = n.inputs['Base Color'].default_value
                return (bc[0], bc[1], bc[2])
    dc = mat.diffuse_color
    return (dc[0], dc[1], dc[2])


def _find_base_color_image(mat):
    if mat is None or not mat.use_nodes or not mat.node_tree:
        return None
    nodes = mat.node_tree.nodes
    princ = next((n for n in nodes if n.type == 'BSDF_PRINCIPLED'), None)
    if princ is not None:
        inp = princ.inputs['Base Color']
        if inp.is_linked:
            src = inp.links[0].from_node
            if src.type == 'TEX_IMAGE' and src.image is not None:
                return src.image
    for n in nodes:
        if n.type == 'TEX_IMAGE' and n.image is not None:
            return n.image
    return None


def _load_image_buffer(image):
    """Read an image into (buf, width, height, channels, is_srgb)."""
    if image is None:
        return None
    w, h = image.size[0], image.size[1]
    ch = image.channels
    n = w * h * ch
    if n == 0 or len(image.pixels) != n:
        return None
    buf = array.array('f', bytes(4 * n))
    try:
        image.pixels.foreach_get(buf)
    except (RuntimeError, TypeError):
        return None
    is_srgb = 'srgb' in image.colorspace_settings.name.lower()
    return (buf, w, h, ch, is_srgb)


def _sample_image(tex, u, v):
    """Nearest-texel lookup, repeat wrap. Returns scene-linear RGB in 0..1."""
    buf, w, h, ch, is_srgb = tex
    u -= math.floor(u)
    v -= math.floor(v)
    px = int(u * w)
    py = int(v * h)
    if px >= w: px = w - 1
    if py >= h: py = h - 1
    i = (py * w + px) * ch
    r = buf[i]
    g = buf[i + 1] if ch > 1 else r
    b = buf[i + 2] if ch > 2 else r
    if is_srgb:
        r, g, b = _srgb2lin(r), _srgb2lin(g), _srgb2lin(b)
    return r, g, b


# --------------------------------------------------------------------------
# numpy fast path: vectorized per-triangle splatting (faithful to the scalar
# inner loop). Loops triangles in Python but does each triangle's K^2 samples +
# accumulation in numpy, then merges the (few) unique cells into `columns`.
# --------------------------------------------------------------------------

_Z_BIAS = 1 << 20            # z shifted by this when packed into the 64-bit key
_Z_SHIFT = 1 << 21           # cellkey shifted by this (leaves 21 bits for biased z)


def _bary_grid(np, K, cache):
    """Cached barycentric weights (A,B,C) for i+j<=K, matching the scalar order."""
    g = cache.get(K)
    if g is not None:
        return g
    ii = np.arange(K + 1)
    counts = (K + 1) - ii
    A_i = np.repeat(ii, counts).astype(np.float64)
    J = np.concatenate([np.arange(c) for c in counts]).astype(np.float64)
    invK = 1.0 / K
    A = A_i * invK
    B = J * invK
    C = 1.0 - A - B
    cache[K] = (A, B, C)
    return cache[K]


def _lin2srgb_np(np, c):
    out = np.where(c <= 0.0031308, 12.92 * c,
                   1.055 * np.power(np.maximum(c, 0.0), 1.0 / 2.4) - 0.055)
    return np.clip(out, 0.0, 1.0)


def _srgb2lin_np(np, c):
    return np.where(c <= 0.04045, c / 12.92,
                    np.power((np.maximum(c, 0.0) + 0.055) / 1.055, 2.4))


def _to8_np(np, r, g, b, use_srgb):
    if use_srgb:
        r = _lin2srgb_np(np, r); g = _lin2srgb_np(np, g); b = _lin2srgb_np(np, b)
    r = np.clip(np.floor(r * 255.0 + 0.5), 0.0, 255.0)
    g = np.clip(np.floor(g * 255.0 + 0.5), 0.0, 255.0)
    b = np.clip(np.floor(b * 255.0 + 0.5), 0.0, 255.0)
    return r, g, b


def _sample_image_np(np, tex, uu, vv):
    buf, w, h, ch, is_srgb = tex
    bufnp = np.frombuffer(buf, dtype=np.float32)   # zero-copy view over array.array('f')
    u = uu - np.floor(uu)
    v = vv - np.floor(vv)
    px = np.clip((u * w).astype(np.int64), 0, w - 1)
    py = np.clip((v * h).astype(np.int64), 0, h - 1)
    base = (py * w + px) * ch
    r = bufnp[base]
    g = bufnp[base + 1] if ch > 1 else r
    b = bufnp[base + 2] if ch > 2 else r
    if is_srgb:
        r = _srgb2lin_np(np, r); g = _srgb2lin_np(np, g); b = _srgb2lin_np(np, b)
    return r, g, b


def _splat_triangle_numpy(np, columns, K, V0, V1, V2, mode, const_col,
                          cbasis, uvbasis, tex, use_srgb, X, Y, thick_taps, cache):
    """Vectorized splat of one triangle; updates `columns` in place.

    Returns (n_deposits, z_lo, z_hi); n_deposits == 0 means nothing written.
    """
    A, B, C = _bary_grid(np, K, cache)

    cxf = A * V0[0] + B * V1[0] + C * V2[0]
    cyf = A * V0[1] + B * V1[1] + C * V2[1]
    zf = A * V0[2] + B * V1[2] + C * V2[2]
    z = np.floor(zf + 0.5).astype(np.int64)

    if mode == 'CONST':
        r8 = np.full(A.shape, float(const_col[0]))
        g8 = np.full(A.shape, float(const_col[1]))
        b8 = np.full(A.shape, float(const_col[2]))
    elif mode == 'VTX':
        c0, c1, c2 = cbasis
        lr = A * c0[0] + B * c1[0] + C * c2[0]
        lg = A * c0[1] + B * c1[1] + C * c2[1]
        lb = A * c0[2] + B * c1[2] + C * c2[2]
        r8, g8, b8 = _to8_np(np, lr, lg, lb, use_srgb)
    else:  # TEX
        uv0, uv1, uv2 = uvbasis
        uu = A * uv0[0] + B * uv1[0] + C * uv2[0]
        vv = A * uv0[1] + B * uv1[1] + C * uv2[1]
        lr, lg, lb = _sample_image_np(np, tex, uu, vv)
        r8, g8, b8 = _to8_np(np, lr, lg, lb, use_srgb)

    # base cells + thickening taps (same colour/z), concatenated
    cx_list = [cxf.astype(np.int64)]
    cy_list = [cyf.astype(np.int64)]
    if thick_taps:
        for (dnx, dny) in thick_taps:
            cx_list.append((cxf + dnx).astype(np.int64))
            cy_list.append((cyf + dny).astype(np.int64))
    ntap = len(cx_list)
    cx_all = np.concatenate(cx_list)
    cy_all = np.concatenate(cy_list)
    if ntap > 1:
        z_all = np.tile(z, ntap)
        r_all = np.tile(r8, ntap); g_all = np.tile(g8, ntap); b_all = np.tile(b8, ntap)
    else:
        z_all = z; r_all = r8; g_all = g8; b_all = b8

    valid = (cx_all >= 0) & (cx_all < X) & (cy_all >= 0) & (cy_all < Y)
    if not valid.any():
        return 0, 0, 0
    cx_all = cx_all[valid]; cy_all = cy_all[valid]; z_all = z_all[valid]
    r_all = r_all[valid]; g_all = g_all[valid]; b_all = b_all[valid]

    # aggregate per (cell, z) via one 64-bit key
    key = (cx_all * Y + cy_all) * _Z_SHIFT + (z_all + _Z_BIAS)
    uniq, inv = np.unique(key, return_inverse=True)
    inv = np.ravel(inv)                      # shape of inv varies across numpy versions
    n = uniq.size
    sr = np.bincount(inv, weights=r_all, minlength=n)
    sg = np.bincount(inv, weights=g_all, minlength=n)
    sb = np.bincount(inv, weights=b_all, minlength=n)
    cnt = np.bincount(inv, minlength=n)

    ck = uniq // _Z_SHIFT
    zz = (uniq - ck * _Z_SHIFT) - _Z_BIAS
    cxu = (ck // Y).tolist()
    cyu = (ck % Y).tolist()
    zz_l = zz.tolist()
    sr_l = sr.tolist(); sg_l = sg.tolist(); sb_l = sb.tolist(); cnt_l = cnt.tolist()
    for i in range(n):
        keyxy = (cxu[i], cyu[i])
        col = columns.get(keyxy)
        if col is None:
            col = {}
            columns[keyxy] = col
        zi = zz_l[i]
        acc = col.get(zi)
        sri = int(sr_l[i] + 0.5); sgi = int(sg_l[i] + 0.5); sbi = int(sb_l[i] + 0.5)
        ci = cnt_l[i]
        if acc is None:
            col[zi] = [sri, sgi, sbi, ci]
        else:
            acc[0] += sri; acc[1] += sgi; acc[2] += sbi; acc[3] += ci

    return int(cx_all.size), int(zz.min()), int(zz.max())


# --------------------------------------------------------------------------
# Voxel runs / column building
# --------------------------------------------------------------------------

def _emit_run(out, color3, layers):
    """Append `layers` voxel-units of one colour, split into <=255-high voxels."""
    count = 0
    while layers > 0:
        chunk = MAX_VOXEL_RUN if layers > MAX_VOXEL_RUN else layers
        out += color3
        out.append(chunk)
        layers -= chunk
        count += 1
    return count


def _build_column(spans):
    """Contiguous same-colour spans -> (height_offset, bytes, nb, top).

    spans: ascending list of (z_bottom, z_top, (r,g,b)). Gaps become air voxels.
    """
    base = spans[0][0]
    cursor = base
    data = bytearray()
    nb = 0
    for (b, t, col) in spans:
        if b < cursor:
            b = cursor
        if t <= b:
            continue
        if b > cursor:
            nb += _emit_run(data, AIR_COLOR3, b - cursor)
        nb += _emit_run(data, pack_color(col[0], col[1], col[2], 255), t - b)
        cursor = t
    return base, bytes(data), nb, cursor


def _column_from_voxels(zmap, floor_idx, fill_floor):
    """Per-column deposited voxels -> ascending same-colour spans.

    zmap: dict z -> [sum_r, sum_g, sum_b, count] (8-bit colour accumulators).
    With fill_floor, solid is filled from min(floor_idx, lowest surface) up to
    the lowest deposited voxel; gaps between higher surfaces stay air (tunnels).
    """
    zs = sorted(zmap)
    zmin_dep = zs[0]
    zmax_dep = zs[-1]

    def color_of(z):
        a = zmap[z]
        n = a[3]
        return (a[0] // n, a[1] // n, a[2] // n)

    fill_color = color_of(zmin_dep)
    base = floor_idx if (fill_floor and floor_idx < zmin_dep) else zmin_dep

    spans = []
    run_start = None
    cur = None
    z = base
    while z <= zmax_dep:
        if z in zmap:
            col = color_of(z)
        elif fill_floor and z < zmin_dep:
            col = fill_color
        else:
            col = None                      # air (tunnel / room interior)

        if col is None:
            if run_start is not None:
                spans.append((run_start, z, cur))
                run_start = None
                cur = None
        else:
            if run_start is None:
                run_start = z
                cur = col
            elif col != cur:
                spans.append((run_start, z, cur))
                run_start = z
                cur = col
        z += 1
    if run_start is not None:
        spans.append((run_start, z, cur))
    return spans


# --------------------------------------------------------------------------
# Signature (cache invalidation)
# --------------------------------------------------------------------------

def make_signature(props):
    grid = props.grid_object
    mw = tuple(round(v, 6) for row in grid.matrix_world for v in row) if grid else None
    return (
        props.target.name if props.target else None,
        grid.name if grid else None, mw,
        props.grid_x, props.grid_y, props.fill_mode, props.floor,
        props.color_source, props.use_srgb, props.surface_thickness,
    )


# --------------------------------------------------------------------------
# Main entry point
# --------------------------------------------------------------------------

def rasterize(context, props, progress=None):
    """Blocking driver: exhausts iter_rasterize, returns the RasterResult.

    `progress` is an optional callable(fraction_0_1).
    """
    gen = iter_rasterize(context, props)
    try:
        while True:
            f = next(gen)
            if progress is not None:
                progress(f)
    except StopIteration as e:
        return e.value


def iter_rasterize(context, props):
    """Surface-voxelize props.target. A generator that yields progress (0..1)
    and returns a RasterResult (via StopIteration.value)."""
    target = props.target
    grid = props.grid_object
    if target is None or target.type != 'MESH':
        raise RuntimeError("Aucun maillage cible selectionne (champ 'Terrain').")
    if grid is None:
        raise RuntimeError("Aucun objet grille (clique 'Creer la grille').")

    X = int(props.grid_x)
    Y = int(props.grid_y)
    fill_floor = (props.fill_mode == 'SHELL_FLOOR')

    depsgraph = context.evaluated_depsgraph_get()
    target_eval = target.evaluated_get(depsgraph)
    mesh = target_eval.data
    mesh.calc_loop_triangles()
    tris = mesh.loop_triangles
    ntri = len(tris)
    if ntri == 0:
        raise RuntimeError("Le maillage cible n'a aucune face.")

    M = grid.matrix_world
    R = M.to_3x3()
    up = (R @ Vector((0.0, 0.0, 1.0)))
    if up.length == 0.0:
        raise RuntimeError("L'objet grille a une echelle Z nulle.")
    up.normalize()
    plane_origin = M.translation.copy()
    M_inv = M.inverted_safe()

    cell_x = (R @ Vector((1.0 / X, 0.0, 0.0))).length
    cell_y = (R @ Vector((0.0, 1.0 / Y, 0.0))).length
    if cell_x <= 0.0 or cell_y <= 0.0:
        raise RuntimeError("Emprise de grille degeneree (echelle X/Y nulle).")
    vu = cell_x                          # cubic voxels: 1 height unit = X cell size
    inv_vu = 1.0 / vu

    TW = target_eval.matrix_world
    verts = mesh.vertices

    # vertical floor reference (for MESH_MIN / fill base)
    bb = [TW @ Vector(c) for c in target_eval.bound_box]
    proj = [(p - plane_origin).dot(up) for p in bb]
    zmin_w, zmax_w = min(proj), max(proj)
    floor_idx = 0 if props.floor == 'GRID_PLANE' else int(round(zmin_w * inv_vu))

    # colour sources
    use_srgb = props.use_srgb
    cs = props.color_source
    want_vertex = cs in ('AUTO', 'VERTEX')
    want_texture = cs in ('AUTO', 'TEXTURE')
    color_attr = mesh.color_attributes.active_color if (want_vertex and mesh.color_attributes) else None
    ca_corner = (color_attr.domain == 'CORNER') if color_attr else False
    ca_data = color_attr.data if color_attr else None
    uv_data = mesh.uv_layers.active.data if (want_texture and mesh.uv_layers.active) else None
    materials = [s.material for s in target_eval.material_slots]
    mat_const = [None] * (len(materials) or 1)         # cached const 8-bit colour
    mat_tex = [0] * (len(materials) or 1)              # cached image buffer (0 = unresolved)
    image_cache = {}

    def material_const(mi):
        c = mat_const[mi] if 0 <= mi < len(mat_const) else None
        if c is None:
            mat = materials[mi] if 0 <= mi < len(materials) else None
            lin = _principled_or_diffuse(mat) or (0.5, 0.5, 0.5)
            c = _to8(lin[0], lin[1], lin[2], use_srgb)
            if 0 <= mi < len(mat_const):
                mat_const[mi] = c
        return c

    def material_tex(mi):
        if not (0 <= mi < len(mat_tex)):
            return None
        t = mat_tex[mi]
        if t == 0:
            img = _find_base_color_image(materials[mi]) if mi < len(materials) else None
            t = None
            if img is not None:
                if img.name not in image_cache:
                    image_cache[img.name] = _load_image_buffer(img)
                t = image_cache[img.name]
            mat_tex[mi] = t
        return t

    # estimate cost (cheap), warn before a long blocking run
    avg_scale = ((R @ Vector((1, 0, 0))).length +
                 (R @ Vector((0, 1, 0))).length +
                 (R @ Vector((0, 0, 1))).length) / 3.0
    tarea = 0.0
    for tri in tris:
        tarea += tri.area
    ts = target_eval.matrix_world.to_3x3()
    tscale = ((ts @ Vector((1, 0, 0))).length +
              (ts @ Vector((0, 1, 0))).length) / 2.0
    est_samples = (tarea * tscale * tscale) / (vu * vu) * (_OVERSAMPLE * _OVERSAMPLE)

    res = RasterResult()
    res.width = X
    res.height = Y
    res.signature = make_signature(props)

    columns = {}                         # (cx, cy) -> {z: [sr, sg, sb, n]}
    samples_done = 0
    z_lo = 0x7fffffff
    z_hi = -0x7fffffff

    def to_voxel(wp):
        L = M_inv @ wp
        return ((L.x + _GRID_LOCAL_HALF) * X,
                (L.y + _GRID_LOCAL_HALF) * Y,
                (wp - plane_origin).dot(up) * inv_vu)

    report_every = max(256, ntri // 500)

    # Surface thickening (fixes see-through seams on diagonal walls): extra deposit
    # offsets along the triangle's XY normal, in ~0.7-cell steps on both sides.
    thickness = int(props.surface_thickness)
    thick_scalars = []
    for k in range(1, thickness + 1):
        thick_scalars.append(k * 0.7)
        thick_scalars.append(-k * 0.7)

    # numpy fast path (per-triangle vectorized splatting); scalar loop otherwise.
    use_numpy = (_np is not None) and bool(getattr(props, "use_numpy", True))
    bary_cache = {}

    for tindex, tri in enumerate(tris):
        if (tindex % report_every) == 0:
            yield 0.85 * tindex / ntri        # voxelization = first 85% of progress

        vi = tri.vertices
        li = tri.loops
        w0 = TW @ verts[vi[0]].co
        w1 = TW @ verts[vi[1]].co
        w2 = TW @ verts[vi[2]].co
        V0 = to_voxel(w0)
        V1 = to_voxel(w1)
        V2 = to_voxel(w2)

        # cull triangles fully outside the grid footprint (XY)
        minx = min(V0[0], V1[0], V2[0]); maxx = max(V0[0], V1[0], V2[0])
        miny = min(V0[1], V1[1], V2[1]); maxy = max(V0[1], V1[1], V2[1])
        if maxx < 0.0 or minx >= X or maxy < 0.0 or miny >= Y:
            continue

        # subdivisions from the longest edge in voxel units
        maxedge = max(_elen(V0, V1), _elen(V1, V2), _elen(V2, V0))
        K = int(math.ceil(maxedge * _OVERSAMPLE))
        if K < 1: K = 1
        elif K > _MAX_K: K = _MAX_K
        invK = 1.0 / K

        # colour basis for this triangle
        mi = tri.material_index
        mode = 'CONST'
        const_col = None
        c0 = c1 = c2 = None
        uv0 = uv1 = uv2 = None
        tex = None
        if color_attr is not None:
            if ca_corner:
                a0 = ca_data[li[0]].color; a1 = ca_data[li[1]].color; a2 = ca_data[li[2]].color
            else:
                a0 = ca_data[vi[0]].color; a1 = ca_data[vi[1]].color; a2 = ca_data[vi[2]].color
            c0 = (a0[0], a0[1], a0[2]); c1 = (a1[0], a1[1], a1[2]); c2 = (a2[0], a2[1], a2[2])
            mode = 'VTX'
        elif uv_data is not None:
            tex = material_tex(mi)
            if tex is not None:
                d0 = uv_data[li[0]].uv; d1 = uv_data[li[1]].uv; d2 = uv_data[li[2]].uv
                uv0 = (d0[0], d0[1]); uv1 = (d1[0], d1[1]); uv2 = (d2[0], d2[1])
                mode = 'TEX'
        if mode == 'CONST':
            const_col = material_const(mi)

        V0x, V0y, V0z = V0
        V1x, V1y, V1z = V1
        V2x, V2y, V2z = V2

        # Surface thickening taps: offsets along the triangle's XY normal. Skipped
        # for near-horizontal surfaces (normal ~vertical -> no XY component), which
        # are already edge-connected and don't need it.
        thick_taps = None
        if thick_scalars:
            e1x = V1x - V0x; e1y = V1y - V0y; e1z = V1z - V0z
            e2x = V2x - V0x; e2y = V2y - V0y; e2z = V2z - V0z
            nx = e1y * e2z - e1z * e2y
            ny = e1z * e2x - e1x * e2z
            nlen = math.sqrt(nx * nx + ny * ny)
            if nlen > 1e-6:
                nx /= nlen; ny /= nlen
                thick_taps = [(nx * d, ny * d) for d in thick_scalars]

        if use_numpy:
            n_dep, tzlo, tzhi = _splat_triangle_numpy(
                _np, columns, K, V0, V1, V2, mode, const_col,
                (c0, c1, c2), (uv0, uv1, uv2), tex, use_srgb, X, Y, thick_taps, bary_cache)
            if n_dep:
                samples_done += n_dep
                if tzlo < z_lo: z_lo = tzlo
                if tzhi > z_hi: z_hi = tzhi
            continue

        for i in range(K + 1):
            ai = i * invK
            for j in range(K + 1 - i):
                bj = j * invK
                ck = 1.0 - ai - bj
                cxf = ai * V0x + bj * V1x + ck * V2x
                cyf = ai * V0y + bj * V1y + ck * V2y
                cx = int(cxf)
                cy = int(cyf)
                if cx < 0 or cx >= X or cy < 0 or cy >= Y:
                    continue
                zf = ai * V0z + bj * V1z + ck * V2z
                z = int(math.floor(zf + 0.5))

                if mode == 'CONST':
                    r8, g8, b8 = const_col
                elif mode == 'VTX':
                    lr = ai * c0[0] + bj * c1[0] + ck * c2[0]
                    lg = ai * c0[1] + bj * c1[1] + ck * c2[1]
                    lb = ai * c0[2] + bj * c1[2] + ck * c2[2]
                    r8, g8, b8 = _to8(lr, lg, lb, use_srgb)
                else:  # TEX
                    uu = ai * uv0[0] + bj * uv1[0] + ck * uv2[0]
                    vv = ai * uv0[1] + bj * uv1[1] + ck * uv2[1]
                    lr, lg, lb = _sample_image(tex, uu, vv)
                    r8, g8, b8 = _to8(lr, lg, lb, use_srgb)

                col = columns.get((cx, cy))
                if col is None:
                    col = {}
                    columns[(cx, cy)] = col
                acc = col.get(z)
                if acc is None:
                    col[z] = [r8, g8, b8, 1]
                else:
                    acc[0] += r8; acc[1] += g8; acc[2] += b8; acc[3] += 1
                if z < z_lo: z_lo = z
                if z > z_hi: z_hi = z
                samples_done += 1

                # thickened deposits along the surface normal (fills the orthogonal
                # neighbour cells so diagonal walls become edge-connected, no seams)
                if thick_taps is not None:
                    for (dnx, dny) in thick_taps:
                        cxo = int(cxf + dnx)
                        cyo = int(cyf + dny)
                        if cxo == cx and cyo == cy:
                            continue
                        if cxo < 0 or cxo >= X or cyo < 0 or cyo >= Y:
                            continue
                        colo = columns.get((cxo, cyo))
                        if colo is None:
                            colo = {}
                            columns[(cxo, cyo)] = colo
                        acco = colo.get(z)
                        if acco is None:
                            colo[z] = [r8, g8, b8, 1]
                        else:
                            acco[0] += r8; acco[1] += g8; acco[2] += b8; acco[3] += 1

    yield 0.85

    # ----------------------------------------------------------------------
    # Build columns + stats (last 15% of progress)
    # ----------------------------------------------------------------------
    non_empty = 0
    total_voxels = 0
    max_col_voxels = 0
    sum_top = 0
    min_off = HEIGHT_OFFSET_MAX
    max_top = HEIGHT_OFFSET_MIN
    distinct_colors = set()
    seq_hashes = {}
    distinct_voxels = 0
    overflow_cols = []
    offset_oob_cols = []

    ncols_total = len(columns) or 1
    col_report = max(2000, ncols_total // 100)
    for ci, ((cx, cy), zmap) in enumerate(columns.items()):
        if (ci % col_report) == 0:
            yield 0.85 + 0.15 * ci / ncols_total
        spans = _column_from_voxels(zmap, floor_idx, fill_floor)
        if not spans:
            continue
        height_offset, data, nb, top = _build_column(spans)
        if nb == 0:
            continue

        non_empty += 1
        total_voxels += nb
        if nb > max_col_voxels:
            max_col_voxels = nb
        sum_top += (top - height_offset)
        if height_offset < min_off:
            min_off = height_offset
        if top > max_top:
            max_top = top
        for (_b, _t, c) in spans:
            distinct_colors.add(c)

        cnt = seq_hashes.get(data)
        if cnt is None:
            seq_hashes[data] = 1
            distinct_voxels += nb
        else:
            seq_hashes[data] = cnt + 1

        if nb > MAX_VOXELS_PER_COL and len(overflow_cols) < 16:
            overflow_cols.append((cx, cy, nb))
        if (height_offset < HEIGHT_OFFSET_MIN or height_offset > HEIGHT_OFFSET_MAX) \
                and len(offset_oob_cols) < 16:
            offset_oob_cols.append((cx, cy, height_offset))

        res.columns.append((cx, cy, height_offset, data))

    total_columns = X * Y
    empty = total_columns - non_empty
    distinct_seqs = len(seq_hashes)
    reuse_pct = (1.0 - distinct_seqs / float(non_empty)) * 100.0 if non_empty else 0.0
    voxel_dedup_pct = (1.0 - distinct_voxels / float(total_voxels)) * 100.0 if total_voxels else 0.0

    res.stats = {
        "grid": "%d x %d" % (X, Y),
        "total_columns": total_columns,
        "non_empty": non_empty,
        "empty": empty,
        "coverage_pct": (non_empty * 100.0 / total_columns) if total_columns else 0.0,
        "total_voxels": total_voxels,
        "avg_voxels": (total_voxels / non_empty) if non_empty else 0.0,
        "max_voxels": max_col_voxels,
        "avg_height": (sum_top / non_empty) if non_empty else 0.0,
        "distinct_columns": distinct_seqs,
        "column_reuse_pct": reuse_pct,
        "distinct_voxels": distinct_voxels,
        "voxel_dedup_pct": voxel_dedup_pct,
        "distinct_colors": len(distinct_colors),
        "height_min": (min_off if non_empty else 0),
        "height_max": (max_top if non_empty else 0),
        "raw_pool_bytes": distinct_voxels * 4,               # voxel pool, uncompressed
        "column_table_bytes": total_columns * 8,             # per-column table (idx4+nb2+ho2), lvl0
        "est_payload_bytes": distinct_voxels * 4 + total_columns * 8,
        "triangles": ntri,
        "samples": samples_done,
        "cell_x": cell_x,
        "cell_y": cell_y,
        "voxel_unit": vu,
        "time_s": 0.0,
    }

    # warnings
    w = res.warnings
    if non_empty == 0:
        w.append(('WARN', "Aucune colonne generee : la grille ne recouvre pas le terrain ?"))
    if est_samples > _SAMPLE_WARN:
        w.append(('WARN', "Voxelisation lourde (~%.0fM echantillons estimes) : "
                          "augmente la taille des cellules ou reduis la grille pour accelerer."
                          % (est_samples / 1e6)))
    if abs(cell_x - cell_y) > 1e-4 * max(cell_x, cell_y):
        w.append(('WARN', "Cellules non carrees (%.4f x %.4f) : voxels non cubiques, "
                          "la hauteur utilise la taille X." % (cell_x, cell_y)))
    if want_texture and uv_data is None and color_attr is None:
        w.append(('WARN', "Mode Texture/Auto mais pas d'UV active : couleur repliee sur "
                          "la matiere. Deplie des UV ou bake en vertex colors."))
    if overflow_cols:
        w.append(('WARN', "%d colonne(s) depassent %d voxels (limite nb_voxels uint16). "
                          "Ex: %s" % (len(overflow_cols), MAX_VOXELS_PER_COL,
                                      ", ".join("(%d,%d):%d" % c for c in overflow_cols[:5]))))
    if offset_oob_cols:
        w.append(('WARN', "%d colonne(s) ont un height_offset hors [%d,%d] (int16)."
                          % (len(offset_oob_cols), HEIGHT_OFFSET_MIN, HEIGHT_OFFSET_MAX)))
    if max_top > HEIGHT_OFFSET_MAX or min_off < HEIGHT_OFFSET_MIN:
        w.append(('WARN', "Elevation hors plage int16 ([%d,%d]) : agrandis les cellules "
                          "ou reduis la hauteur du terrain." % (HEIGHT_OFFSET_MIN, HEIGHT_OFFSET_MAX)))
    if empty and non_empty:
        w.append(('INFO', "%d colonne(s) vides (hors du terrain)." % empty))
    if total_columns >= 1024 * 1024:
        w.append(('WARN', "Grille tres grande (%d colonnes) : rasterization Python lente."
                          % total_columns))

    return res
