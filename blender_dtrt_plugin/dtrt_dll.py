# dtrt_dll.py - ctypes binding to dtrt.dll (the .dtrt terrain format C DLL).
#
# Exposes the six C entry points of the DLL:
#   dtrt_new_terrain / dtrt_free_terrain / dtrt_push_voxel_column /
#   dtrt_save / dtrt_load / dtrt_free_loaded_map
# Only the build+save path is wrapped here (the plugin writes .dtrt files).

import ctypes
import os
import struct

# dtrt_result enum (see dtrt.h)
DTRT_OK            = 0
DTRT_ERR_INVALID   = 1
DTRT_ERR_OOM       = 2
DTRT_ERR_IO        = 3
DTRT_ERR_BAD_MAGIC = 4
DTRT_ERR_BAD_VER   = 5
DTRT_ERR_CORRUPT   = 6

_RESULT_NAMES = {
    0: "OK", 1: "INVALID_ARG", 2: "OUT_OF_MEMORY", 3: "IO_ERROR",
    4: "BAD_MAGIC", 5: "BAD_VERSION", 6: "CORRUPT",
}

# Hard limits of the on-disk format (see dtr_terrain_renderer.h / dtrt.c).
MAX_DIM             = 8192       # DTR_ETMD_8192
MAX_VOXELS_PER_COL  = 0xFFFF     # nb_voxels is uint16
HEIGHT_OFFSET_MIN   = -32768     # height_offset is int16
HEIGHT_OFFSET_MAX   = 32767
MAX_VOXEL_RUN       = 255        # voxel.height is uint8


def result_name(code):
    return _RESULT_NAMES.get(int(code), "UNKNOWN(%d)" % code)


class DtrtError(Exception):
    pass


def pack_color(r, g, b, a):
    """Pack 8-bit RGBA into the 3-byte DTR_ColorRGBA8862 layout.

    Layout (MSVC bitfields, LSB first): byte0=r, byte1=g, byte2 = b[0:6] | a[6:8].
    """
    b6 = (b >> 2) & 0x3F
    a2 = (a >> 6) & 0x03
    return bytes((r & 0xFF, g & 0xFF, b6 | (a2 << 6)))


# Air voxel color (alpha == 0 -> transparent gap inside a column).
AIR_COLOR3 = pack_color(0, 0, 0, 0)


class DtrtLib:
    """Thin RAII-free wrapper around the loaded DLL with argtypes set up."""

    def __init__(self, dll_path):
        if not os.path.isfile(dll_path):
            raise DtrtError("dtrt.dll introuvable: %s" % dll_path)
        # Help the loader resolve any sibling dependency DLLs.
        try:
            os.add_dll_directory(os.path.dirname(dll_path))
        except (AttributeError, OSError):
            pass
        try:
            self.lib = ctypes.CDLL(dll_path)
        except OSError as e:
            raise DtrtError(
                "Echec du chargement de dtrt.dll (%s).\n"
                "Verifie que le runtime Visual C++ 2015-2022 x64 est installe." % e)
        self.path = dll_path
        self._setup()

    def _setup(self):
        l = self.lib
        l.dtrt_new_terrain.restype = ctypes.c_void_p
        l.dtrt_new_terrain.argtypes = [ctypes.c_uint32, ctypes.c_uint32]

        l.dtrt_free_terrain.restype = None
        l.dtrt_free_terrain.argtypes = [ctypes.c_void_p]

        l.dtrt_push_voxel_column.restype = ctypes.c_int
        l.dtrt_push_voxel_column.argtypes = [
            ctypes.c_void_p,        # dtrt_terrain*
            ctypes.c_void_p,        # const DTR_TerrainVoxel*
            ctypes.c_uint32,        # nb_voxels
            ctypes.c_int16,         # height_offset
            ctypes.c_uint32,        # x
            ctypes.c_uint32,        # y
        ]

        l.dtrt_save.restype = ctypes.c_int
        l.dtrt_save.argtypes = [ctypes.c_void_p, ctypes.c_char_p]

        # v4+ only: cheap header peek (streaming-decompresses just the payload
        # header). Guarded so an older DLL without the symbol still loads.
        if hasattr(l, "dtrt_read_info"):
            l.dtrt_read_info.restype = ctypes.c_int
            l.dtrt_read_info.argtypes = [
                ctypes.c_char_p,
                ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                ctypes.POINTER(ctypes.c_uint8),  ctypes.POINTER(ctypes.c_uint8),
            ]
        if hasattr(l, "dtrt_read_chunk_stats"):
            l.dtrt_read_chunk_stats.restype = ctypes.c_int
            l.dtrt_read_chunk_stats.argtypes = [
                ctypes.c_char_p,
                ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                ctypes.POINTER(ctypes.c_uint32), ctypes.POINTER(ctypes.c_uint32),
                ctypes.POINTER(ctypes.c_uint32),
            ]

    # -- high level helpers ---------------------------------------------------

    def new_terrain(self, width, height):
        h = self.lib.dtrt_new_terrain(width, height)
        if not h:
            raise DtrtError(
                "dtrt_new_terrain a echoue (dimensions %dx%d : doivent etre des "
                "puissances de 2 <= 8192)." % (width, height))
        return ctypes.c_void_p(h)

    def push_column(self, terrain, voxel_bytes, nb_voxels, height_offset, x, y):
        buf = (ctypes.c_ubyte * len(voxel_bytes)).from_buffer_copy(voxel_bytes)
        code = self.lib.dtrt_push_voxel_column(
            terrain, ctypes.cast(buf, ctypes.c_void_p),
            nb_voxels, height_offset, x, y)
        if code != DTRT_OK:
            raise DtrtError("dtrt_push_voxel_column(%d,%d) -> %s" % (x, y, result_name(code)))

    def save(self, terrain, path):
        # fopen() takes a char* -> use the Windows ANSI code page for the path.
        try:
            raw = path.encode("mbcs")
        except (LookupError, UnicodeError):
            raw = path.encode("utf-8")
        code = self.lib.dtrt_save(terrain, raw)
        if code != DTRT_OK:
            raise DtrtError("dtrt_save -> %s" % result_name(code))

    def free_terrain(self, terrain):
        self.lib.dtrt_free_terrain(terrain)

    def read_info(self, path):
        """Read a v4 .dtrt file's counts without loading the whole terrain.

        Returns dict(width, height, voxel_pool_count, chunk_count,
        mip_level_count, chunk_dim). Requires a DLL exporting dtrt_read_info
        (v4+); raises DtrtError otherwise.
        """
        if not hasattr(self.lib, "dtrt_read_info"):
            raise DtrtError("dtrt.dll trop ancienne (pas de dtrt_read_info) : reconstruis-la.")
        try:
            raw = path.encode("mbcs")
        except (LookupError, UnicodeError):
            raw = path.encode("utf-8")
        w = ctypes.c_uint32(); h = ctypes.c_uint32()
        pool = ctypes.c_uint32(); chunks = ctypes.c_uint32()
        mips = ctypes.c_uint8(); cdim = ctypes.c_uint8()
        code = self.lib.dtrt_read_info(
            raw, ctypes.byref(w), ctypes.byref(h),
            ctypes.byref(pool), ctypes.byref(chunks),
            ctypes.byref(mips), ctypes.byref(cdim))
        if code != DTRT_OK:
            raise DtrtError("dtrt_read_info -> %s" % result_name(code))
        return {
            "width": w.value, "height": h.value,
            "voxel_pool_count": pool.value, "chunk_count": chunks.value,
            "mip_level_count": mips.value, "chunk_dim": cdim.value,
        }

    def read_chunk_stats(self, path):
        """Chunk-usage stats for a .dtrt file (loads it internally).

        Returns dict(mip_levels, total_cells, unique_chunks, empty_chunks,
        empty_cells). Chunks are shared across mip levels, so counts are global.
        Requires a DLL exporting dtrt_read_chunk_stats (v4+).
        """
        if not hasattr(self.lib, "dtrt_read_chunk_stats"):
            raise DtrtError("dtrt.dll trop ancienne (pas de dtrt_read_chunk_stats) : reconstruis-la.")
        try:
            raw = path.encode("mbcs")
        except (LookupError, UnicodeError):
            raw = path.encode("utf-8")
        lvl = ctypes.c_uint32(); cells = ctypes.c_uint32()
        uniq = ctypes.c_uint32(); empty = ctypes.c_uint32(); ecells = ctypes.c_uint32()
        code = self.lib.dtrt_read_chunk_stats(
            raw, ctypes.byref(lvl), ctypes.byref(cells),
            ctypes.byref(uniq), ctypes.byref(empty), ctypes.byref(ecells))
        if code != DTRT_OK:
            raise DtrtError("dtrt_read_chunk_stats -> %s" % result_name(code))
        return {
            "mip_levels": lvl.value, "total_cells": cells.value,
            "unique_chunks": uniq.value, "empty_chunks": empty.value,
            "empty_cells": ecells.value,
        }


def read_dtrt_header(path):
    """Read the plaintext 16-byte .dtrt file header.

    Returns dict(version, uncompressed_size, compressed_size, file_size) or None.
    """
    try:
        with open(path, "rb") as f:
            head = f.read(16)
        if len(head) < 16 or head[:4] != b"DTRT":
            return None
        version, usize, csize = struct.unpack_from("<III", head, 4)
        return {
            "version": version,
            "uncompressed_size": usize,
            "compressed_size": csize,
            "file_size": os.path.getsize(path),
        }
    except OSError:
        return None
