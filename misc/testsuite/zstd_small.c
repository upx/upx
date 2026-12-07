/* zstd_small.c -- small test program for "upx --zstd"

   Usually well under 512 KiB, so "upx --zstd" links the small zstd
   decoder (ZSTD_DEC10), just as with "--zstd --small". A static C
   library can make it bigger (glibc -static: ~800 KB stripped); then
   --zstd must use the fast decoder, and zstd_check_small_decoder.cmake
   checks that instead.

   The table is compressible but not trivial; the program checks every
   entry, so a decompression error makes the packed program fail.
 */

#include <stdio.h>

#define F(i)    (3u * (unsigned) (i) + ((unsigned) (i) >> 5))
#define X4(i)   F(i), F((i) + 1), F((i) + 2), F((i) + 3)
#define X16(i)  X4(i), X4((i) + 4), X4((i) + 8), X4((i) + 12)
#define X64(i)  X16(i), X16((i) + 16), X16((i) + 32), X16((i) + 48)
#define X256(i) X64(i), X64((i) + 64), X64((i) + 128), X64((i) + 192)
#define X1K(i)  X256(i), X256((i) + 256), X256((i) + 512), X256((i) + 768)
#define X4K(i)  X1K(i), X1K((i) + 1024), X1K((i) + 2048), X1K((i) + 3072)
#define X16K(i) X4K(i), X4K((i) + 4096), X4K((i) + 8192), X4K((i) + 12288)

static const unsigned table[] = {X16K(0)}; /* 64 KiB */

int main(void) {
    unsigned i, n = (unsigned) (sizeof(table) / sizeof(table[0]));
    for (i = 0; i < n; i++) {
        if (table[i] != F(i)) {
            fputs("zstd_small: BAD table\n", stdout);
            return 1;
        }
    }
    fputs("zstd_small: OK\n", stdout);
    return 0;
}
