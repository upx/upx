/* compress_misa77.cpp --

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

#define UPX_MISA77_INTERFACE_ONLY 1
#include "../src/stub/src/c/misa77_d_c.c"
#undef UPX_MISA77_INTERFACE_ONLY
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4127) // W4: conditional expression is constant
#endif
namespace N_MISA77_F {
int upx_misa77_decompress(const unsigned char *, unsigned, unsigned char *, unsigned *, void *);
int upx_misa77_content_size(const unsigned char *src, unsigned src_len, unsigned *size);
#define UPX_MISA77_FAST 1
#include "../src/stub/src/c/misa77_d_c.c"
#undef UPX_MISA77_FAST
} // namespace N_MISA77_F
namespace N_MISA77_S {
int upx_misa77_decompress(const unsigned char *, unsigned, unsigned char *, unsigned *, void *);
int upx_misa77_content_size(const unsigned char *src, unsigned src_len, unsigned *size);
#define UPX_MISA77_FAST 0
#include "../src/stub/src/c/misa77_d_c.c"
#undef UPX_MISA77_FAST
} // namespace N_MISA77_S
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "../util/system_headers.h"
#include "../conf.h"
#include "compress.h"

void misa77_compress_config_t::reset() noexcept { mem_clear(this); }

unsigned upx_misa77_wrkmem_size(unsigned u_len) { return UPX_MISA77_WRKMEM_SIZE(u_len); }

#if WITH_MISA77
#include "../../misc/misa77/compress_misa77_enc.h"
#include "../util/membuffer.h"

static int convert_errno_from_misa77(int r) {
    switch (r) {
    case UPX_MISA77_E_OK:
        return UPX_E_OK;
    case UPX_MISA77_E_INPUT_OVERRUN:
        return UPX_E_INPUT_OVERRUN;
    case UPX_MISA77_E_OUTPUT_OVERRUN:
        return UPX_E_OUTPUT_OVERRUN;
    case UPX_MISA77_E_LOOKBEHIND_OVERRUN:
        return UPX_E_LOOKBEHIND_OVERRUN;
    default:
        break;
    }
    return UPX_E_ERROR;
}

/*************************************************************************
//
**************************************************************************/

int upx_misa77_compress(const upx_bytep src, unsigned src_len, upx_bytep dst, unsigned *dst_len,
                        upx_callback_t *cb_parm, int method, int level,
                        const upx_compress_config_t *cconf_parm, upx_compress_result_t *cresult) {
    assert(method == M_MISA77);
    assert(level > 0);
    assert(cresult != nullptr);
    UNUSED(cb_parm);
    int r = UPX_E_ERROR;
    const misa77_compress_config_t *const lcconf = cconf_parm ? &cconf_parm->conf_misa77 : nullptr;
    misa77_compress_result_t *const res = &cresult->result_misa77;
    res->reset();

    // map UPX level 1..10 to misa77 level; packing is done once, so lean strong
    static const int misa77_levels[10] = {11, 11, 11, 11, 11, 11, 12, 12, 13, 13};
    assert(level >= 1 && level <= 10);
    level = misa77_levels[level - 1];

    // cconf overrides
    if (lcconf) {
        UNUSED(lcconf);
    }

    // misa77 needs room for its bound, which is below UPX's (MemBuffer::getSizeForCompression)
    const unsigned long long bound = upx_misa77_enc_bound(src_len, level);
    if (bound == 0)
        return UPX_E_ERROR;
    if (bound > *dst_len)
        return UPX_E_OUTPUT_OVERRUN;
    const unsigned long long n = upx_misa77_enc_compress(src, src_len, dst, *dst_len, level);
    if (n == 0 || n > *dst_len) {
        *dst_len = 0;
        r = UPX_E_ERROR;
    } else {
        *dst_len = (unsigned) n;
        r = UPX_E_OK;
    }
    return r;
}

/*************************************************************************
//
**************************************************************************/

int upx_misa77_decompress(const upx_bytep src, unsigned src_len, upx_bytep dst, unsigned *dst_len,
                          int method, const upx_compress_result_t *cresult) {
    assert(method == M_MISA77);
    UNUSED(method);
    UNUSED(cresult);

    MemBuffer wrkmem(UPX_MISA77_WRKMEM_MAX);
    int r = N_MISA77_F::upx_misa77_decompress(src, src_len, dst, dst_len, wrkmem);
    r = convert_errno_from_misa77(r);
    return r;
}

/*************************************************************************
// test_overlap - see <ucl/ucl.h> for semantics
**************************************************************************/

int upx_misa77_test_overlap(const upx_bytep buf, const upx_bytep tbuf, const unsigned src_off,
                            const unsigned src_len, unsigned *dst_len, int method,
                            const upx_compress_result_t *cresult) {
    assert(method == M_MISA77);

#if 1
    // the overlap overhead must be at least the in-place margin of the decoder;
    // upx_test_overlap() asserts src_len < *dst_len and overhead > 0
    const unsigned overlap_overhead = src_off + src_len - *dst_len;
    if (overlap_overhead < UPX_MISA77_INPLACE_MARGIN(*dst_len))
        return UPX_E_ERROR;
#endif

    const unsigned saved_dst_len = *dst_len;
    MemBuffer b(src_off + src_len);
    {
        b.fill(0, src_off, 0xfb);
        memcpy(b + src_off, buf + src_off, src_len);
        int r = upx_misa77_decompress(raw_index_bytes(b, src_off, src_len), src_len,
                                      raw_bytes(b, *dst_len), dst_len, method, cresult);
        if (r != UPX_E_OK)
            return r;
        if (*dst_len != saved_dst_len)
            return UPX_E_ERROR;
        // NOTE: there is a very tiny possibility that decompression has
        //   succeeded but the data is not restored correctly because of
        //   in-place buffer overlapping, so we use an extra memcmp().
        if (tbuf != nullptr && memcmp(tbuf, b, *dst_len) != 0)
            return UPX_E_ERROR;
    }
    MemBuffer wrkmem(UPX_MISA77_WRKMEM_MAX);
    {
        b.fill(0, src_off, 0xfb);
        memcpy(b + src_off, buf + src_off, src_len);
        int r = N_MISA77_F::upx_misa77_decompress(raw_index_bytes(b, src_off, src_len), src_len,
                                                  raw_bytes(b, *dst_len), dst_len, wrkmem);
        if (r != UPX_E_OK)
            return r;
        if (*dst_len != saved_dst_len || (tbuf != nullptr && memcmp(tbuf, b, *dst_len) != 0))
            return UPX_E_ERROR;
    }
    {
        b.fill(0, src_off, 0xfb);
        memcpy(b + src_off, buf + src_off, src_len);
        int r = N_MISA77_S::upx_misa77_decompress(raw_index_bytes(b, src_off, src_len), src_len,
                                                  raw_bytes(b, *dst_len), dst_len, wrkmem);
        if (r != UPX_E_OK)
            return r;
        if (*dst_len != saved_dst_len || (tbuf != nullptr && memcmp(tbuf, b, *dst_len) != 0))
            return UPX_E_ERROR;
    }
    return UPX_E_OK;
}

/*************************************************************************
// misc
**************************************************************************/

int upx_misa77_init(void) { return 0; }

const char *upx_misa77_version_string(void) { return upx_misa77_enc_version_string(); }

#endif // WITH_MISA77

/* vim:set ts=4 sw=4 et: */
