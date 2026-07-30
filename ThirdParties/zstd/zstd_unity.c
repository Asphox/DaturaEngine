// zstd_unity.c - single translation-unit build of zstd v1.5.6 (vendored in lib/).
//
// Voxtrot vendors zstd as one compile unit instead of adding ~25 separate
// .c files to the .vcxproj. This mirrors the official single-file amalgamation
// (build/single_file_libs): every lib/*.c is concatenated into one TU, which
// zstd is explicitly designed to support. Quote-includes inside each .c resolve
// relative to that file's own directory (MSVC + GCC behaviour), so the
// common/ compress/ decompress/ tree must keep its layout next to this file.
//
// Only the compressor + decompressor are pulled in (no dictBuilder, no legacy
// format support, no multithreaded entry points are enabled). The x86-64 BMI2
// Huffman-decode assembly (huf_decompress_amd64.S) is intentionally NOT vendored;
// MSVC has no inline-asm path for it and zstd falls back to the C decoder. We
// also define ZSTD_DISABLE_ASM defensively so the fallback is selected
// regardless of the detected toolchain.

#define ZSTD_DISABLE_ASM 1

// ---- common ----
#include "lib/common/debug.c"
#include "lib/common/entropy_common.c"
#include "lib/common/error_private.c"
#include "lib/common/fse_decompress.c"
#include "lib/common/pool.c"
#include "lib/common/threading.c"
#include "lib/common/xxhash.c"
#include "lib/common/zstd_common.c"

// ---- compress ----
// Gated out of the runtime engine build (Voxtrot-VS.exe defines
// DTR_DECOMPRESS_ONLY): the exe only ever *loads* .dtrt/.dtrs, so the zstd
// compressor (~260 KB of code) is not compiled in. The dtrt.dll and the test
// project do NOT define the macro and keep the full compress+decompress lib.
#ifndef DTR_DECOMPRESS_ONLY
#include "lib/compress/fse_compress.c"
#include "lib/compress/hist.c"
#include "lib/compress/huf_compress.c"
#include "lib/compress/zstd_compress.c"
#include "lib/compress/zstd_compress_literals.c"
#include "lib/compress/zstd_compress_sequences.c"
#include "lib/compress/zstd_compress_superblock.c"
#include "lib/compress/zstd_double_fast.c"
#include "lib/compress/zstd_fast.c"
#include "lib/compress/zstd_lazy.c"
#include "lib/compress/zstd_ldm.c"
#include "lib/compress/zstd_opt.c"
#include "lib/compress/zstdmt_compress.c"
#endif // DTR_DECOMPRESS_ONLY

// ---- decompress ----
#include "lib/decompress/huf_decompress.c"
#include "lib/decompress/zstd_ddict.c"
#include "lib/decompress/zstd_decompress.c"
#include "lib/decompress/zstd_decompress_block.c"
