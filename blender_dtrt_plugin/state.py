# state.py - tiny module-level cache shared between operators and the panel.
#
# Blender properties can't comfortably hold arbitrary Python objects, so the
# last rasterization result (columns + stats + warnings) lives here.

LAST_RESULT = None


def clear():
    global LAST_RESULT
    LAST_RESULT = None
