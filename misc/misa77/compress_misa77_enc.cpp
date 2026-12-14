/* compress_misa77_enc.cpp -- the misa77 compressor, C interface

   This file is part of the UPX executable compressor.

   Copyright (C) Markus Franz Xaver Johannes Oberhumer
   All Rights Reserved.

   UPX and the UCL library are free software; you can redistribute them
   and/or modify them under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2 of
   the License, or (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; see the file COPYING.
   If not, write to the Free Software Foundation, Inc.,
   59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.

   Markus F.X.J. Oberhumer
   <markus@oberhumer.com>
 */

// NOTE: this file is part of the upx_vendor_misa77 library, not of upx itself
// (see CMakeLists.txt): misa77 needs C++20, upx is built as C++17.
//
// It builds misa77's baseline code path only, by including that one
// per-ISA file here: SSE2 on x86-64, NEON on arm64, portable C++ elsewhere.
// misa77's own compress() picks AVX2 at run time instead, which is barely
// faster at the entropy levels 11 to 13 that UPX uses and gives the same
// bytes; leaving it out also avoids its run-time CPU check (gcc/clang only)
// and the link order its AVX2 file needs (see vendor/misa77 CMakeLists.txt).
// The compressed output is the same on every host.

// misa77 assumes a little-endian host (CMakeLists.txt builds it only there)
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "misa77 needs a little-endian host"
#endif

#if defined(__x86_64__) || defined(_M_X64)
#include "isa/target_sse2.cpp"
#define UPX_MISA77_ENC misa77::compress_sse2
#elif defined(__aarch64__) || defined(_M_ARM64)
#include "isa/target_neon.cpp"
#define UPX_MISA77_ENC misa77::compress_neon
#else
#include "isa/target_portable.cpp"
#define UPX_MISA77_ENC misa77::compress_portable
#endif

#include <exception>

#include "compress_misa77_enc.h"

// only the entropy levels 11 to 13: the stub decoders know only that format
static bool upx_misa77_enc_level_ok(int level) {
    return level >= misa77::config::min_elz_level && level <= misa77::config::max_elz_level;
}

extern "C" unsigned long long upx_misa77_enc_bound(unsigned long long src_len, int level) {
    if (!upx_misa77_enc_level_ok(level) || src_len > misa77::max_src_size)
        return 0;
    return misa77::entropy::compressed_size_bound(src_len); // as misa77::compress_bound()
}

extern "C" unsigned long long upx_misa77_enc_compress(const unsigned char *src,
                                                      unsigned long long src_len,
                                                      unsigned char *dst,
                                                      unsigned long long dst_cap, int level) {
    if (!upx_misa77_enc_level_ok(level) || src_len > misa77::max_src_size)
        return 0;
    // the compressors use std::vector, which may throw
    try {
        return UPX_MISA77_ENC(src, src_len, dst, dst_cap, misa77::config((int8_t) level));
    } catch (const std::exception &) {
        return 0;
    }
}

extern "C" const char *upx_misa77_enc_version_string(void) { return MISA77_VERSION_STR; }

/* vim:set ts=4 sw=4 et: */
