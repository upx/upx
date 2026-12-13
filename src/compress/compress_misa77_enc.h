/* compress_misa77_enc.h -- the misa77 compressor, C interface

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

#pragma once

// implemented in compress_misa77_enc.cpp (C++20, library upx_vendor_misa77)

#ifdef __cplusplus
extern "C" {
#endif

// misa77::compress_bound(); 0 unless level is an entropy level (11 to 13)
unsigned long long upx_misa77_enc_bound(unsigned long long src_len, int level);
// misa77::compress(); returns the compressed size, 0 on failure
unsigned long long upx_misa77_enc_compress(const unsigned char *src, unsigned long long src_len,
                                           unsigned char *dst, unsigned long long dst_cap,
                                           int level);
const char *upx_misa77_enc_version_string(void);

#ifdef __cplusplus
}
#endif

/* vim:set ts=4 sw=4 et: */
