/* misa77_d_c.c -- small, freestanding misa77 decompressor for UPX stubs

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

/* Implements the decoding side of the misa77 "entropy" format: what
   misa77 0.9.0 (https://github.com/welcome-to-the-sunny-side/misa77,
   docs/format.md) emits at its high-compression levels 11 to 13. Streams
   in misa77's other two formats, "light" (levels 1 to 5) and "heavy"
   (level 6), are rejected (UPX_MISA77_E_UNSUPPORTED).

   It accepts exactly the streams that misa77's own decoder accepts, and
   decodes them to the same bytes.

   Design notes (why this plays well with UPX stubs):
     - Freestanding C: no #include at all, no libc calls, no malloc.
       This one file is the whole decoder, and also its own header
       (see "the public interface" below). The only state is the
       caller-supplied work memory, so the code is reentrant and position
       independent.
     - No static data at all, not even const tables: the command codebook
       is built from integer immediates. Built with the flags in
       CMakeLists.txt the object file has only a .text section and no
       relocations against data, so it can be pasted into a stub as one
       blob.
     - Output goes straight to dst, and matches copy from dst. Huffman
       coded streams are stored back to front over 12 interleaved bit
       strings, so a block's first command can only be decoded after its
       whole stream: a block's streams are decoded (or, if raw, copied)
       into the work memory, about three times the size of a block
       (256 KiB) at most, before its commands run. So a block's input has
       been read before its output is written, which keeps the margin for
       in-place decompression small.
     - All sizes and pointer arithmetic are 32-bit (UPX handles < 4 GiB).
*/

/*************************************************************************
// the public interface
//
// This file is also its own header: a caller does
//     #define UPX_MISA77_INTERFACE_ONLY 1
//     #include "misa77_d_c.c"
// and gets only this section (also from C++).
**************************************************************************/

#ifndef UPX_MISA77_INTERFACE_INCLUDED
#define UPX_MISA77_INTERFACE_INCLUDED 1

#ifdef __cplusplus
extern "C" {
#endif

/* Calling convention of the functions below: by default the target's.
   A program that calls a Win64 stub object (built with -mabi=ms, see
   README) from SysV code defines it as __attribute__((__ms_abi__)). */
#ifndef UPX_MISA77_CALL
#define UPX_MISA77_CALL
#endif

/* error codes, compatible with UCL_E_xxx where the meaning is the same */
#define UPX_MISA77_E_OK                 0
#define UPX_MISA77_E_ERROR              (-1)   /* corrupt input data */
#define UPX_MISA77_E_INPUT_OVERRUN      (-201) /* input truncated */
#define UPX_MISA77_E_OUTPUT_OVERRUN     (-202) /* output buffer too small */
#define UPX_MISA77_E_LOOKBEHIND_OVERRUN (-203) /* match offset out of range */
#define UPX_MISA77_E_UNSUPPORTED        (-207) /* misa77 light or heavy format */

/* Size of the work memory needed to decompress n bytes (the size of the
   original data): a fixed part and 25/8 of a block (256 KiB), or of n if
   that is smaller. At most UPX_MISA77_WRKMEM_MAX (808 KiB). The memory must
   be 8-byte aligned and need not be initialized. */
#define UPX_MISA77_WRKMEM_SIZE(n) (7712u + ((n) < 262144u ? (unsigned) (n) : 262144u) * 25u / 8u)
#define UPX_MISA77_WRKMEM_MAX     UPX_MISA77_WRKMEM_SIZE(262144u)

/* In-place decompression, UPX style: with the stream at the end of a
   buffer of n + margin bytes (or of src_len + margin bytes, if more), and
   dst at its start, this margin is enough for every stream from misa77's
   compressor. A block's input is read before its output is written, so
   only the 32 bytes of the raw prefix, which come first in the output but
   last in the stream, and the blocks that grow add to the margin; misa77
   stores a block that would grow by more than its mode byte. */
#define UPX_MISA77_INPLACE_MARGIN(n) (32u + (unsigned) (n) / 262144u)

/* Decompress the misa77 stream src[0 .. src_len-1] into dst. src_len
   must be the exact size of the stream: misa77 keeps the first and last
   bytes of the data at its end.
   On entry *dst_len is the capacity of dst, on return the number of bytes
   written. Returns UPX_MISA77_E_OK (0) or a negative error code.
   wrkmem: UPX_MISA77_WRKMEM_SIZE(original size) bytes, 8-byte aligned. */
int UPX_MISA77_CALL upx_misa77_decompress(const unsigned char *src, unsigned src_len,
                                          unsigned char *dst, unsigned *dst_len, void *wrkmem);

/* The size of the original data, from the 8-byte header.
   Returns 0 on success, UPX_MISA77_E_ERROR if the input is not a misa77
   entropy stream, UPX_MISA77_E_OUTPUT_OVERRUN if the size does not fit in
   32 bits. Not built with -DUPX_MISA77_CONTENT_SIZE=0 (the stub build). */
int UPX_MISA77_CALL upx_misa77_content_size(const unsigned char *src, unsigned src_len,
                                            unsigned *size);

#ifdef __cplusplus
}
#endif

#endif /* UPX_MISA77_INTERFACE_INCLUDED */

/*************************************************************************
// the implementation
**************************************************************************/

#ifndef UPX_MISA77_INTERFACE_ONLY

/* Provide upx_misa77_content_size(). A stub knows its sizes and can build
   with -DUPX_MISA77_CONTENT_SIZE=0. */
#ifndef UPX_MISA77_CONTENT_SIZE
#define UPX_MISA77_CONTENT_SIZE 1
#endif

/* Fast paths (12 bit strings decoded at once with 64-bit loads, copies
   that may write ahead inside the block). Off by default under -Os, where
   code size matters more. Both settings accept the same streams, produce
   the same output, and write only inside the block being decoded, so
   in-place margins do not depend on this. */
#ifndef UPX_MISA77_FAST
#if defined(__OPTIMIZE_SIZE__)
#define UPX_MISA77_FAST 0
#else
#define UPX_MISA77_FAST 1
#endif
#endif

/* The fast build on x86-64 (gcc 9 and later, clang) can also have an
   AVX2 version of the offset merge, which cpuid picks once per call, at
   the first block with 4096 offsets or more. Off by default;
   -DUPX_MISA77_AVX2=1 turns it on. The work memory has room for it
   either way. */
#ifndef UPX_MISA77_AVX2
#define UPX_MISA77_AVX2 0
#endif

typedef unsigned char byte;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
/* -DUPX_MISA77_TEST_UPTR16=1 (tests only): a 16-byte uptr, as with a CHERI
   capability, here an unsigned __int128 next to 8-byte pointers */
#ifndef UPX_MISA77_TEST_UPTR16
#define UPX_MISA77_TEST_UPTR16 0
#endif
#if UPX_MISA77_TEST_UPTR16
typedef unsigned __int128 uptr;
#elif defined(__UINTPTR_TYPE__)
typedef __UINTPTR_TYPE__ uptr;
#elif defined(_WIN64) /* LLP64: long is 32-bit */
typedef unsigned long long uptr;
#else
typedef unsigned long uptr;
#endif

typedef char upx_misa77_assert_u32[sizeof(u32) == 4 ? 1 : -1];
typedef char upx_misa77_assert_u64[sizeof(u64) == 8 ? 1 : -1];
typedef char
    upx_misa77_assert_uptr[sizeof(uptr) == (UPX_MISA77_TEST_UPTR16 ? 16 : sizeof(void *)) ? 1 : -1];

#if (defined(__GNUC__) || defined(__clang__)) && !defined(__OPTIMIZE_SIZE__)
#define INLINE static __inline__ __attribute__((__always_inline__))
#elif defined(__GNUC__) || defined(__clang__)
#define INLINE static __inline__
#else
#define INLINE static
#endif

/* -Os keeps the larger helpers out of line: inlined into their single
   caller they only make the code longer (register spills) */
#if defined(__OPTIMIZE_SIZE__) && (defined(__GNUC__) || defined(__clang__))
#define NOINLINE __attribute__((__noinline__))
#else
#define NOINLINE
#endif
/* and these always, as inlined they cost the hot code registers */
#if defined(__GNUC__) || defined(__clang__)
#define OUTOFLINE __attribute__((__noinline__))
#else
#define OUTOFLINE
#endif

#if UPX_MISA77_FAST && UPX_MISA77_AVX2 && defined(__x86_64__) &&                                   \
    (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 9))
#define AVX2_MERGE  1
#define AVX2_TARGET __attribute__((__noinline__, __target__("avx2,popcnt")))
#define AVX2_INLINE static __inline__ __attribute__((__always_inline__, __target__("avx2,popcnt")))
#else
#define AVX2_MERGE 0
#endif

#define E_OK         UPX_MISA77_E_OK
#define E_ERROR      UPX_MISA77_E_ERROR
#define E_INPUT      UPX_MISA77_E_INPUT_OVERRUN
#define E_OUTPUT     UPX_MISA77_E_OUTPUT_OVERRUN
#define E_LOOKBEHIND UPX_MISA77_E_LOOKBEHIND_OVERRUN

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        int r_ = (x);                                                                              \
        if (r_ != E_OK)                                                                            \
            return r_;                                                                             \
    } while (0)

/* the format (misa77's src/format.h, namespace entropy) */
#define FLAGS_ENTROPY 2          /* header byte 7: the format id, no other bits */
#define PREFIX        32         /* the first 32 bytes of the data, raw ... */
#define SUFFIX        48         /* ... and the last 48: the end of the stream */
#define SMALL_LIM     128        /* up to 128 bytes are stored raw after the header */
#define BLOCK_SIZE    (1u << 18) /* blocks are cut at multiples of 256 KiB */
#define CELL_SIZE     (1u << 12) /* DELTA cells are cut at multiples of 4 KiB */
#define MAX_CELLS     65         /* cells of a block: 64, and one more for the first */
#define MAX_STRIDE    32
#define MIN_DIS       32  /* offset v means distance v + 32; also the first distance */
#define FIRST_NEW     131 /* command codes >= 131 take a new distance */
#define HUF_LOG       11  /* longest Huffman code */
#define SPLIT         12  /* a Huffman stream is spread over 12 bit strings */
#define WRK_HEAD      6656u
#define OFF_CHUNK     128           /* the fast build merges 128 offsets at a time ... */
#define BATCH         64            /* ... and runs up to 64 commands without checks */
#define WRK_SLACK     32u           /* the fast build reads up to 16 bytes past the streams */
#define LIT_GAP       (16u * BATCH) /* ... and up to 976 bytes past the literals */

/* the ten streams of a coded block */
#define S_CMD 0
#define S_LIT 1
#define S_O1  2
#define S_O2L 3
#define S_O2H 4
#define S_O3L 5
#define S_O3M 6
#define S_O3H 7
#define S_F1  8
#define S_F2  9

/* The work memory: this header, then the streams of one block, with
   LIT_GAP bytes after the literals (fast build), and WRK_SLACK bytes. A block of len bytes has at
   most len commands, len literals, len offset bytes (a new distance needs a match of at least 3
   bytes, and takes at most 3 offset bytes) and len / 24 + 1 bytes in each flag stream: at most 25/8
   len bytes.
 */
typedef struct {
    u16 huf[1u << HUF_LOG]; /* Huffman decoding table: length | symbol << 8 */
    u16 cmd[256];           /* codebook: literals | match length << 8, per command code */
#if !UPX_MISA77_FAST
    byte nbits[256]; /* Huffman code length of each byte value */
#endif
    byte stride[MAX_CELLS + 7];
#if UPX_MISA77_FAST
    u32 offs[BATCH + OFF_CHUNK + BATCH + 1]; /* the next distances, merged */
#endif
#if AVX2_MERGE
    byte wide[3][OFF_CHUNK + 16]; /* merge_offsets_avx2(): the wide offsets, by byte */
    byte avx2;                    /* the CPU and the OS do AVX2: 0 no, 1 yes, 2 not asked */
#endif
} wrk_t;

typedef char upx_misa77_assert_wrk[sizeof(wrk_t) <= WRK_HEAD ? 1 : -1];

/*************************************************************************
// the entry point, first in the file and so (gcc: with
// -fno-toplevel-reorder) first in .text: a stub that pastes the object
// as a blob calls upx_misa77_decompress() at offset 0. decompress() is
// static, so the call to it needs no relocation.
**************************************************************************/

static int decompress(const byte *src, u32 src_len, byte *dst, u32 *dst_len, wrk_t *w);

int UPX_MISA77_CALL upx_misa77_decompress(const unsigned char *src, unsigned src_len,
                                          unsigned char *dst, unsigned *dst_len, void *wrkmem) {
    return decompress(src, src_len, dst, dst_len, (wrk_t *) wrkmem);
}

/*************************************************************************
// helpers
**************************************************************************/

INLINE u32 le16(const byte *p) { return p[0] | (u32) p[1] << 8; }
INLINE u32 le24(const byte *p) { return p[0] | (u32) p[1] << 8 | (u32) p[2] << 16; }

/* x86 loads and stores 4 and 8 bytes at any address: a packed struct
   says so to the compiler, with no call to memcpy (gcc 3.4) */
#if (defined(__i386__) || defined(__x86_64__)) && (defined(__GNUC__) || defined(__clang__))
#define X86 1
typedef struct {
    u32 v;
} __attribute__((__packed__, __may_alias__)) u32_any;
typedef struct {
    u64 v;
} __attribute__((__packed__, __may_alias__)) u64_any;
/* a register: 4 or 8 bytes; uptr when it is one, not where a pointer
   is wider (16 bytes for a CHERI capability) */
#if UPX_MISA77_TEST_UPTR16 || (defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ > 8)
typedef u64 word;
#else
typedef uptr word;
#endif
typedef struct {
    word v;
} __attribute__((__packed__, __may_alias__)) word_any;
#define LD32(p)    (((const u32_any *) (const void *) (p))->v)
#define LD64(p)    (((const u64_any *) (const void *) (p))->v)
#define ST64(p, x) (((u64_any *) (void *) (p))->v = (x))
#define LDW(p)     (((const word_any *) (const void *) (p))->v)
#define STW(p, x)  (((word_any *) (void *) (p))->v = (x))
#else
#define X86 0
#endif

#if UPX_MISA77_FAST
/* __builtin_memcpy with a fixed size is expanded inline, except where
   unaligned access is missing and the compiler gives up: gcc 4.1 calls
   memcpy on ARMv4/v5 (UPX's arm stubs), so there the bytes are copied */
#if (defined(__GNUC__) || defined(__clang__)) &&                                                   \
    !(defined(__arm__) && !defined(__ARM_FEATURE_UNALIGNED))
#define BUILTIN_MEMCPY 1
#else
#define BUILTIN_MEMCPY 0
#endif
/* and a u64 copied from memory has its first byte lowest */
#if BUILTIN_MEMCPY && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define LE_MEMCPY 1
#else
#define LE_MEMCPY 0
#endif

#if LE_MEMCPY
INLINE u64 le64(const byte *p) {
    u64 v;
    __builtin_memcpy(&v, p, 8);
    return v;
}
INLINE void put_le64(byte *p, u64 v) { __builtin_memcpy(p, &v, 8); }
#else
INLINE u64 le64(const byte *p) {
    return (p[0] | (u32) p[1] << 8 | (u32) p[2] << 16 | (u32) p[3] << 24) |
           (u64) (p[4] | (u32) p[5] << 8 | (u32) p[6] << 16 | (u32) p[7] << 24) << 32;
}
INLINE void put_le64(byte *p, u64 v) {
    u32 i;
    for (i = 0; i < 8; i++)
        p[i] = (byte) (v >> 8 * i);
}
#endif

/* the leading zero bits of v, which is not 0 */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ < 4 && defined(__x86_64__)
/* gcc 3.x lowers __builtin_clzll to a call of the libgcc helper __clzdi2 */
INLINE u32 clz64(u64 v) {
    u64 r;
    __asm__("bsrq %1,%0" : "=r"(r) : "rm"(v) : "cc");
    return (u32) r ^ 63;
}
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__LP64__) || defined(_WIN64))
INLINE u32 clz64(u64 v) { return (u32) __builtin_clzll(v); }
#else
/* elsewhere gcc may call __clzdi2 (32-bit ARM and MIPS) */
INLINE u32 clz64(u64 v) {
    u32 r = 0, x = (u32) (v >> 32);
    if (x == 0)
        x = (u32) v, r = 32;
    if (!(x >> 16))
        x <<= 16, r += 16;
    if (!(x >> 24))
        x <<= 8, r += 8;
    if (!(x >> 28))
        x <<= 4, r += 4;
    if (!(x >> 30))
        x <<= 2, r += 2;
    return r + (x >> 31 ^ 1);
}
#endif

/* the trailing zero bits of v, which is not 0 */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ < 4 && defined(__x86_64__)
INLINE u32 ctz64(u64 v) {
    u64 r;
    __asm__("bsfq %1,%0" : "=r"(r) : "rm"(v) : "cc");
    return (u32) r;
}
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__LP64__) || defined(_WIN64))
INLINE u32 ctz64(u64 v) { return (u32) __builtin_ctzll(v); }
#else
INLINE u32 ctz64(u64 v) { return 63 - clz64(v & (0u - v)); }
#endif

/* 16 bytes, d and s at least 16 apart */
INLINE void copy16(byte *d, const byte *s) {
#if BUILTIN_MEMCPY
    __builtin_memcpy(d, s, 16);
#else
    unsigned i;
    for (i = 0; i < 16; i++)
        d[i] = s[i];
#endif
}

#if BUILTIN_MEMCPY
/* d[i] = a[i] + b[i] for 8 bytes (d may be a), each byte on its own:
   any byte order */
INLINE u64 addb(u64 x, u64 y) {
    return ((x & 0x7f7f7f7f7f7f7f7full) + (y & 0x7f7f7f7f7f7f7f7full)) ^
           ((x ^ y) & 0x8080808080808080ull);
}
#endif

INLINE void add8(byte *d, const byte *a, const byte *b) {
#if BUILTIN_MEMCPY
    u64 x, y;
    __builtin_memcpy(&x, a, 8);
    __builtin_memcpy(&y, b, 8);
    x = addb(x, y);
    __builtin_memcpy(d, &x, 8);
#else
    unsigned i;
    for (i = 0; i < 8; i++)
        d[i] = (byte) (a[i] + b[i]);
#endif
}

/* x, but the compiler no longer knows that it is 0 or 1: so it cannot
   turn a select by x back into a branch, which random bits mispredict */
#if defined(__GNUC__) || defined(__clang__)
#define OPAQUE(x) __asm__("" : "+r"(x))
#else
#define OPAQUE(x) ((void) 0)
#endif

/* the same for 16 bytes: one vector add where the compiler has them */
#if BUILTIN_MEMCPY && (__GNUC__ >= 4 || defined(__clang__))
typedef byte v16_t __attribute__((__vector_size__(16)));
INLINE void add16(byte *d, const byte *a, const byte *b) {
    v16_t x, y;
    __builtin_memcpy(&x, a, 16);
    __builtin_memcpy(&y, b, 16);
    x += y;
    __builtin_memcpy(d, &x, 16);
}
#else
INLINE void add16(byte *d, const byte *a, const byte *b) {
    add8(d, a, b);
    add8(d + 8, a + 8, b + 8);
}
#endif
#endif

/* forward copy, d <= s (they may overlap: in place) or d >= s + n */
static NOINLINE void copy_fwd(byte *d, const byte *s, u32 n) {
#if UPX_MISA77_FAST
    /* a source ahead may overlap: each 16 bytes are read before they are
       written, and no write reaches bytes still to be read (in place, a
       stored block is only 9 bytes ahead of its place) */
    if (s >= d || s + 16 <= d)
        for (; n >= 16; n -= 16, d += 16, s += 16) {
#if BUILTIN_MEMCPY
            byte t[16];
            __builtin_memcpy(t, s, 16);
            __builtin_memcpy(d, t, 16);
#else
            copy16(d, s);
#endif
        }
#elif X86
    /* as above, 8 bytes at a time */
    if (s >= d || s + 8 <= d)
        for (; n >= 8; n -= 8, d += 8, s += 8)
            ST64(d, LD64(s));
#endif
    for (; n >= 8; n -= 8, d += 8, s += 8) {
        d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = s[3];
        d[4] = s[4], d[5] = s[5], d[6] = s[6], d[7] = s[7];
    }
    while (n--)
        *d++ = *s++;
}

/*************************************************************************
// the command codebook (misa77's src/codebook.h, namespace entropy)
//
// A command byte c names a number of literals (0 .. 15) and a match
// length (0 .. 32). Codes 0 .. 130 keep the repeat distance, codes
// 131 .. 255 take a new one. Within each group the codes are sorted by
// match length, then by literals. So for each match length, first of
// the 131 codes and then of the rest, a 16-bit mask of the literal
// counts that have a code describes the whole table: 66 masks, two per
// call of cb_add().
**************************************************************************/

#if UPX_MISA77_FAST && LE_MEMCPY
/* The fast build, little-endian: the 256 entries as 64 immediates, 4 at a
   time, which cb_add() below makes from the masks, in about 70 cycles
   instead of 3700 (a branch for each bit of the masks, and many of them
   mispredicted): a quarter of the time for a stream of 1 KiB. OPAQUE()
   keeps compilers from moving the values into .rodata. */
#define CB(i, v)                                                                                   \
    do {                                                                                           \
        u64 v_ = v;                                                                                \
        OPAQUE(v_);                                                                                \
        __builtin_memcpy(w->cmd + 4 * (i), &v_, 8);                                                \
    } while (0)
static OUTOFLINE void cb_init(wrk_t *w) {
    CB(0, 0x0004000300020001ull);
    CB(1, 0x0008000700060005ull);
    CB(2, 0x000c000b000a0009ull);
    CB(3, 0x0100000f000e000dull);
    CB(4, 0x0104010301020101ull);
    CB(5, 0x0108010701060105ull);
    CB(6, 0x010d010c010b0109ull);
    CB(7, 0x020202010200010full);
    CB(8, 0x020a020602040203ull);
    CB(9, 0x0303030203010300ull);
    CB(10, 0x0401040003090305ull);
    CB(11, 0x0408040404030402ull);
    CB(12, 0x050205010500040cull);
    CB(13, 0x0600050b05070503ull);
    CB(14, 0x0604060306020601ull);
    CB(15, 0x0705070207010700ull);
    CB(16, 0x0808080408010800ull);
    CB(17, 0x0a00090309010900ull);
    CB(18, 0x0b010b000a020a01ull);
    CB(19, 0x0c040c010c000b0full);
    CB(20, 0x0d020d010d000c0full);
    CB(21, 0x0e020e010e000d03ull);
    CB(22, 0x110010000f010f00ull);
    CB(23, 0x1202120112001101ull);
    CB(24, 0x1400130213011300ull);
    CB(25, 0x1501150014021401ull);
    CB(26, 0x1602160015031502ull);
    CB(27, 0x1701170016041603ull);
    CB(28, 0x1804180218001703ull);
    CB(29, 0x1a021a0019031900ull);
    CB(30, 0x1d001c001b011b00ull);
    CB(31, 0x1f001e021e011e00ull);
    CB(32, 0x0300200420001f01ull);
    CB(33, 0x0304030303020301ull);
    CB(34, 0x0308030703060305ull);
    CB(35, 0x030c030b030a0309ull);
    CB(36, 0x0400030f030e030dull);
    CB(37, 0x0404040304020401ull);
    CB(38, 0x0408040704060405ull);
    CB(39, 0x040c040b040a0409ull);
    CB(40, 0x050205010500040dull);
    CB(41, 0x0507050505040503ull);
    CB(42, 0x06010600050c050bull);
    CB(43, 0x0606060406030602ull);
    CB(44, 0x070207010700060aull);
    CB(45, 0x0800070507040703ull);
    CB(46, 0x0804080308020801ull);
    CB(47, 0x0902090109000808ull);
    CB(48, 0x0a020a010a000903ull);
    CB(49, 0x0b010b000a040a03ull);
    CB(50, 0x0c010c000b030b02ull);
    CB(51, 0x0d000c040c030c02ull);
    CB(52, 0x0e000d030d020d01ull);
    CB(53, 0x0f010f000e020e01ull);
    CB(54, 0x1004100110000f02ull);
    CB(55, 0x1103110111001008ull);
    CB(56, 0x1400130113001200ull);
    CB(57, 0x1500140c140b140aull);
    CB(58, 0x1604160015031501ull);
    CB(59, 0x1802180017011700ull);
    CB(60, 0x1903190119001804ull);
    CB(61, 0x1b011b001a021a00ull);
    CB(62, 0x1e021e001d001c00ull);
    CB(63, 0x2004200120001f01ull);
}
#undef CB
#else
static NOINLINE void cb_add(wrk_t *w, u32 *pc, u32 m) {
    u32 c = *pc & 255, k = *pc >> 8, lit;
    for (; m; m >>= 16, k++)
        for (lit = 0; lit < 16; lit++)
            if (m >> lit & 1) {
                w->cmd[c] = (u16) (lit | (k < 33 ? k : k - 33) << 8); /* no division: ARMv4 */
                c++;
            }
    /* k counts the masks: a zero high half must count too */
    *pc = (c & 255) | ((*pc >> 8) + 2) << 8;
}

static OUTOFLINE void cb_init(wrk_t *w) {
    u32 c = 0;
    /* keep the repeat distance: match lengths 0 and 1, 2 and 3, ..., 30 and 31 */
    cb_add(w, &c, 0xbbfffffeu);
    cb_add(w, &c, 0x022f045fu);
    cb_add(w, &c, 0x088f111fu);
    cb_add(w, &c, 0x0027001fu);
    cb_add(w, &c, 0x000b0113u);
    cb_add(w, &c, 0x80030007u);
    cb_add(w, &c, 0x000f8013u);
    cb_add(w, &c, 0x00030007u);
    cb_add(w, &c, 0x00030001u);
    cb_add(w, &c, 0x00070007u);
    cb_add(w, &c, 0x000f0007u);
    cb_add(w, &c, 0x000b001du);
    cb_add(w, &c, 0x00090015u);
    cb_add(w, &c, 0x00030005u);
    cb_add(w, &c, 0x00010001u);
    cb_add(w, &c, 0x00030007u);
    /* match length 32; and a new distance: match length 0 (none) */
    cb_add(w, &c, 0x00000011u);
    /* new distance: match lengths 1 and 2 (none), 3 and 4, ..., 31 and 32 */
    cb_add(w, &c, 0x00000000u);
    cb_add(w, &c, 0x3fffffffu);
    cb_add(w, &c, 0x045f18bfu);
    cb_add(w, &c, 0x011f003fu);
    cb_add(w, &c, 0x001f000fu);
    cb_add(w, &c, 0x001f000fu);
    cb_add(w, &c, 0x0007000fu);
    cb_add(w, &c, 0x01130007u);
    cb_add(w, &c, 0x0001000bu);
    cb_add(w, &c, 0x1c010003u);
    cb_add(w, &c, 0x0011000bu);
    cb_add(w, &c, 0x00150003u);
    cb_add(w, &c, 0x0005000bu);
    cb_add(w, &c, 0x00010003u);
    cb_add(w, &c, 0x00050001u);
    cb_add(w, &c, 0x00130002u);
}
#endif

/*************************************************************************
// Huffman coded streams
//
// [table][bit string 0] ... [bit string 11][u16 size of strings 0 .. 10]
// Symbol j is the byte m - 1 - j of the stream (m bytes), and is in bit
// string j % 12. A bit string is read from the least significant bit of
// its first byte on; each code comes most significant bit first, so a
// table indexed by the next 11 bits holds each code bit-reversed. Every
// bit string must be used up exactly (its last byte partly).
**************************************************************************/

#if UPX_MISA77_FAST
/* The table from its description: returns the size of the description,
   or 0. The byte values that have a code, then sorted by (length, byte
   value), the order of the codes; and the table built up by length: for
   each length l, the table of the codes up to l (2^l entries) is the one
   up to l - 1, twice, with the codes of length l written into it. Each
   code is written once, and the table is copied 16 bytes at a time,
   instead of writing each of its 2048 entries where it lands. */
static u32 huf_build(wrk_t *w, const byte *in, u32 size) {
    u16 *const t = w->huf;
    byte sym[256], len[256], sorted[512]; /* sorted from [256] on: length 0 */
    u32 c0[16], c1[16], cnt[16], p0[16], p1[16], n = 0, h, a, l, i, used, code = 0;
    if (size >= 1 + 128 && in[0] == 0) { /* flat: a nibble per byte value */
        u64 r = 0x0706050403020100ull;
        for (i = 0; i < 256; i += 8, r += 0x0808080808080808ull) {
            OPAQUE(r); /* or a compiler loads the bytes 0 .. 15 from .rodata */
            put_le64(sym + i, r);
        }
        for (i = 0; i < 128; i++) {
            len[2 * i] = in[1 + i] & 15;
            len[2 * i + 1] = in[1 + i] >> 4;
        }
        n = 256;
        used = 1 + 128;
    } else { /* sparse: a bitmap, then a nibble per byte value in it */
        if (size < 1 + 32 || in[0] != 1)
            return 0;
        for (a = 0; a < 256; a += 64) {
            u64 m = le64(in + 1 + a / 8);
            for (; m; m &= m - 1)
                sym[n++] = (byte) (a + ctz64(m)); /* its lowest bit */
        }
        used = 1 + 32 + (n + 1) / 2;
        if (size < used)
            return 0;
        for (i = 0; i < n; i++)
            len[i] = (byte) (in[1 + 32 + i / 2] >> (i & 1) * 4 & 15);
    }
    /* counted, and below sorted, by halves: two runs of stores that do
       not wait for each other */
    h = n / 2;
    for (l = 0; l < 16; l++)
        c0[l] = c1[l] = 0;
    for (i = 0; i < h; i++) {
        c0[len[i]]++;
        c1[len[h + i]]++;
    }
    if (h + i < n)
        c1[len[h + i]]++;
    for (l = 0; l < 16; l++)
        cnt[l] = c0[l] + c1[l];
    for (l = HUF_LOG + 1; l < 16; l++)
        if (cnt[l])
            return 0;
    for (l = 1, a = 0; l <= HUF_LOG; l++)
        a += cnt[l] << (HUF_LOG - l);
    if (a != (1u << HUF_LOG)) {
        /* a single byte value, with a 1-bit code: either bit value decodes it */
        if (n - cnt[0] != 1 || cnt[1] != 1)
            return 0;
        for (i = 0; len[i] != 1; i++)
            ;
        l = 1u | (u32) sym[i] << 8;
        for (i = 0; i < (1u << HUF_LOG); i++)
            t[i] = (u16) l;
        return used;
    }
    p0[0] = 256, p1[0] = 256 + c0[0];
    for (l = 1, a = 0; l <= HUF_LOG; l++) {
        p0[l] = a;
        p1[l] = a + c0[l];
        a += cnt[l];
    }
    for (i = 0; i < h; i++) {
        sorted[p0[len[i]]++] = sym[i];
        sorted[p1[len[h + i]]++] = sym[h + i];
    }
    if (h + i < n)
        sorted[p1[len[h + i]]++] = sym[h + i];
    for (l = 1, i = 0; l <= HUF_LOG; l++, code <<= 1) {
        const u32 half = 1u << (l - 1), end = i + cnt[l];
        u32 j;
        if (half >= 8)
            for (j = 0; j < half; j += 8)
                copy16((byte *) (t + half + j), (const byte *) (t + j));
        else
            for (j = 0; j < half; j++)
                t[half + j] = t[j];
        for (; i < end; i++, code++) {
            /* the code, bit-reversed: the decoder reads its first bit first */
            u32 r = code << (16 - l);
            r = (r >> 1 & 0x5555) | (r & 0x5555) << 1;
            r = (r >> 2 & 0x3333) | (r & 0x3333) << 2;
            r = (r >> 4 & 0x0f0f) | (r & 0x0f0f) << 4;
            r = (r >> 8 & 0x00ff) | (r & 0x00ff) << 8;
            t[r] = (u16) (l | (u32) sorted[i] << 8);
        }
    }
    return used;
}
#else
/* the code lengths: returns the size of the table description, or 0 */
static NOINLINE u32 huf_lengths(byte *len, const byte *in, u32 size) {
    u32 a, n, used;
    if (size >= 1 + 128 && in[0] == 0) { /* flat: a nibble per byte value */
        for (a = 0; a < 256; a++)
            len[a] = (byte) (in[1 + a / 2] >> (a & 1) * 4 & 15);
        return 1 + 128;
    }
    if (size < 1 + 32 || in[0] != 1) /* sparse: a bitmap, then nibbles */
        return 0;
    for (a = n = 0; a < 256; a++)
        n += in[1 + a / 8] >> (a & 7) & 1;
    used = 1 + 32 + (n + 1) / 2;
    if (size < used)
        return 0;
    for (a = n = 0; a < 256; a++) {
        len[a] = 0;
        if (in[1 + a / 8] >> (a & 7) & 1) {
            len[a] = (byte) (in[1 + 32 + n / 2] >> (n & 1) * 4 & 15);
            n++;
        }
    }
    return used;
}

/* the decoding table from the code lengths: a complete prefix code with
   codes of up to 11 bits, or a single byte value with a 1-bit code */
static NOINLINE int huf_table(wrk_t *w) {
    const byte *len = w->nbits;
    u16 *t = w->huf;
    u32 a, l, i, b, used = 0, cnt = 0, code = 0;
    u32 next[HUF_LOG + 1]; /* per length: the count, then the next code, bit-reversed */
    for (l = 0; l <= HUF_LOG; l++)
        next[l] = 0;
    for (a = 0; a < 256; a++) {
        l = len[a];
        if (l > HUF_LOG)
            return E_ERROR;
        if (l) {
            used += (1u << HUF_LOG) >> l;
            cnt++;
            next[l]++;
        }
    }
    if (used != (1u << HUF_LOG)) {
        if (cnt != 1 || used != (1u << HUF_LOG) / 2)
            return E_ERROR;
        for (a = 0; !len[a]; a++)
            ;
        /* either bit value decodes it */
        for (i = 0; i < (1u << HUF_LOG); i++)
            t[i] = (u16) (1u | a << 8);
        return E_OK;
    }
    /* canonical codes, in the order of (length, byte value): the first
       code of each length, bit-reversed, as the table holds them */
    for (l = 1; l <= HUF_LOG; l++) {
        u32 n = next[l], r = 0;
        for (b = 0; b < l; b++)
            r |= (code >> b & 1) << (l - 1 - b);
        next[l] = r;
        code = (code + n) << 1;
    }
    for (a = 0; a < 256; a++) {
        l = len[a];
        if (l) {
            u32 r = next[l];
            for (i = r; i < (1u << HUF_LOG); i += 1u << l)
                t[i] = (u16) (l | a << 8);
            /* the next code: 1 added to the bit-reversed code, from the top */
            for (b = 1u << (l - 1); r & b; b >>= 1)
                r ^= b;
            next[l] = r | b;
        }
    }
    return E_OK;
}
#endif

/* out[0 .. m-1] (m > 0) from the coded stream in[0 .. size-1] */
static OUTOFLINE int huf_stream(wrk_t *w, byte *out, u32 m, const byte *in, u32 size) {
    const byte *in0, *fields;
    u32 lim[SPLIT], bp[SPLIT], k, j; /* bit positions from in0 */
#if UPX_MISA77_FAST
    u32 n = huf_build(w, in, size);
    if (n == 0)
        return E_ERROR;
#else
    u32 n = huf_lengths(w->nbits, in, size);
    if (n == 0)
        return E_ERROR;
    CHECK(huf_table(w));
#endif
    in += n;
    size -= n;
    if (size < 2 * (SPLIT - 1))
        return E_ERROR;
    fields = in + size - 2 * (SPLIT - 1);
    in0 = in;
    for (k = 0; k < SPLIT; k++) {
        n = k < SPLIT - 1 ? le16(fields + 2 * k) : (u32) (fields - in);
        if (n > (u32) (fields - in))
            return E_ERROR;
        bp[k] = 8 * (u32) (in - in0);
        lim[k] = bp[k] + 8 * n;
        in += n;
    }
    j = 0;
#if UPX_MISA77_FAST
#define HUF_LOAD(k) v##k = (le64(in0 + bp[k] / 8) | (u64) 1 << 63) >> (bp[k] & 7)
#if LE_MEMCPY
/* the whole entry: its symbol byte lands on the symbol's place, its
   length byte on the place below, which a later symbol overwrites */
#define HUF_PUT(p) (e16 = (u16) e, __builtin_memcpy((p) -1, &e16, 2))
#else
#define HUF_PUT(p) (e16 = (u16) e, *(p) = (byte) (e16 >> 8))
#endif
#if defined(__x86_64__) && !defined(_ILP32) && (defined(__clang__) || __GNUC__ >= 4) &&            \
    !defined(__BMI2__)
/* in this order: a shift by cl waits for the flags of the instruction
   before it, which compilers take from another string, chaining them
   (not with gcc 3.4: it takes no array as a memory operand) */
#define HUF_SYM(k, r)                                                                              \
    do {                                                                                           \
        __asm__("movl %k1, %k0\n\tandl $2047, %k0\n\tmovzwl (%2,%q0,2), %k0\n\tshrq %%cl, %1"      \
                : "=&c"(e), "+r"(v##k)                                                             \
                : "r"(h), "m"(w->huf)                                                              \
                : "cc");                                                                           \
        HUF_PUT(o - (r * SPLIT + k));                                                              \
    } while (0)
#else
#define HUF_SYM(k, r)                                                                              \
    do {                                                                                           \
        e = h[v##k & ((1u << HUF_LOG) - 1)];                                                       \
        v##k >>= e & 63;                                                                           \
        HUF_PUT(o - (r * SPLIT + k));                                                              \
    } while (0)
#endif
#define HUF_ROW(r)                                                                                 \
    HUF_SYM(0, r);                                                                                 \
    HUF_SYM(1, r);                                                                                 \
    HUF_SYM(2, r);                                                                                 \
    HUF_SYM(3, r);                                                                                 \
    HUF_SYM(4, r);                                                                                 \
    HUF_SYM(5, r);                                                                                 \
    HUF_SYM(6, r);                                                                                 \
    HUF_SYM(7, r);                                                                                 \
    HUF_SYM(8, r);                                                                                 \
    HUF_SYM(9, r);                                                                                 \
    HUF_SYM(10, r);                                                                                \
    HUF_SYM(11, r)
#define HUF_SAVE(k) bp[k] = (bp[k] & ~7u) + clz64(v##k)
    /* 5 symbols from each bit string per round, each string refilled
       once with a 64-bit load: 5 codes of up to 11 bits fit into the 56
       bits below the marker after a shift of up to 7. A round starts only
       if no string has used more than its bits, so the loads read at most
       7 bytes past a string (see below), and only if a symbol is left for
       after it, so a symbol written with its length byte stays inside out
       (and is overwritten). A round takes at most 55 bits of a string: n
       counts the rounds that may still start without that check. */
    for (n = 0; m - j > 5 * SPLIT; j += 5 * SPLIT, n--) {
        byte *o = out + m - 1 - j;
        if (!n) {
            u32 room = ~0u;
            for (k = 0; k < SPLIT; k++) {
                if (bp[k] > lim[k])
                    break;
                if (lim[k] - bp[k] < room)
                    room = lim[k] - bp[k];
            }
            if (k < SPLIT)
                break;
            n = room / (5 * HUF_LOG) + 1;
        }
        /* all 12 strings at once, in registers: their codes do not depend
           on each other. On top of each container a marker bit, whose
           leading zeros count the bits used. */
        {
            const u16 *const h = w->huf;
            u64 v0, v1, v2, v3, v4, v5, v6, v7, v8, v9, v10, v11;
            u32 e;
            u16 e16;
            HUF_LOAD(0), HUF_LOAD(1), HUF_LOAD(2), HUF_LOAD(3), HUF_LOAD(4), HUF_LOAD(5);
            HUF_LOAD(6), HUF_LOAD(7), HUF_LOAD(8), HUF_LOAD(9), HUF_LOAD(10), HUF_LOAD(11);
            HUF_ROW(0);
            HUF_ROW(1);
            HUF_ROW(2);
            HUF_ROW(3);
            HUF_ROW(4);
            HUF_SAVE(0), HUF_SAVE(1), HUF_SAVE(2), HUF_SAVE(3), HUF_SAVE(4), HUF_SAVE(5);
            HUF_SAVE(6), HUF_SAVE(7), HUF_SAVE(8), HUF_SAVE(9), HUF_SAVE(10), HUF_SAVE(11);
        }
    }
#undef HUF_LOAD
#undef HUF_PUT
#undef HUF_ROW
#undef HUF_SAVE
#undef HUF_SYM
#else
    /* rows of 12 symbols (the last may be shorter), one from each bit
       string, unchecked: a row starts only if no string has used more
       than its bits, so it reads at most 4 bytes past a string (the 22
       bytes of the size fields follow the last). A row takes at most 11
       bits of a string, so n counts the rows that may still start before
       the bounds are looked at again; the check at the end finds a
       string that went past its end. */
    out += m - 1;
#if X86 && defined(__x86_64__)
    /* x86-64: two rows at a time, both symbols of a string from one 4-byte
       load (>= 25 bits after the shift, two codes of <= 11): symbols k
       and k + 12. A string takes at most 22 bits of a double row. */
    for (n = 0; j < m; j += 2 * SPLIT, n--) {
        u32 r = m - j < 2 * SPLIT ? m - j : 2 * SPLIT, r1 = r < SPLIT ? r : SPLIT;
        byte *o = out;
        if (!n) {
            u32 room = ~0u;
            for (k = 0; k < SPLIT; k++) {
                if (bp[k] > lim[k])
                    return E_ERROR;
                if (lim[k] - bp[k] < room)
                    room = lim[k] - bp[k];
            }
            n = room / (2 * HUF_LOG) + 1;
        }
        k = 0;
        do { /* r1 > 0 */
            u32 b = bp[k], v = LD32(in0 + b / 8) >> (b & 7), e = w->huf[v & ((1u << HUF_LOG) - 1)];
            *o = (byte) (e >> 8);
            if (k + SPLIT < r) {
                v >>= e & 255;
                b += e & 255;
                e = w->huf[v & ((1u << HUF_LOG) - 1)];
                o[-SPLIT] = (byte) (e >> 8);
            }
            bp[k] = b + (e & 255);
            o--;
        } while (++k < r1);
        out -= r;
    }
#else
    for (n = 0; j < m; j += SPLIT, n--) {
        u32 r = m - j < SPLIT ? m - j : SPLIT;
        if (!n) {
            u32 room = ~0u;
            for (k = 0; k < SPLIT; k++) {
                if (bp[k] > lim[k])
                    return E_ERROR;
                if (lim[k] - bp[k] < room)
                    room = lim[k] - bp[k];
            }
#if X86
            n = room / HUF_LOG + 1;
#else
            /* room / 16 rather than / HUF_LOG: fewer rows, but no division,
               which gcc 4.1 -Os on ARM makes a call to __udivsi3 */
            n = room / 16 + 1;
#endif
        }
        k = 0;
        do { /* r > 0 */
            u32 b = bp[k], e;
#if X86 /* i386: two rows at a time are no faster, with fewer registers */
            e = w->huf[LD32(in0 + b / 8) >> (b & 7) & ((1u << HUF_LOG) - 1)];
#else
            e = w->huf[le24(in0 + b / 8) >> (b & 7) & ((1u << HUF_LOG) - 1)];
#endif
            bp[k] = b + (e & 255);
            *out-- = (byte) (e >> 8);
        } while (++k < r);
    }
#endif
#endif
#if UPX_MISA77_FAST
    k = 0; /* j is a multiple of SPLIT */
    /* Symbol by symbol, checked: a bit string has used at most all its
       bits before each code is read. That reads at most 3 bytes past its
       end (the fast build up to 7), and the 22 bytes of the size fields
       follow the last one. Its bytes past the end do not change a code
       that ends inside it. */
    for (; j < m; j++) {
        u32 b = bp[k], e;
        e = w->huf[le24(in0 + b / 8) >> (b & 7) & ((1u << HUF_LOG) - 1)];
        b += e & 255;
        if (b > lim[k])
            return E_ERROR;
        bp[k] = b;
        out[m - 1 - j] = (byte) (e >> 8);
        if (++k == SPLIT)
            k = 0;
    }
#endif
    for (k = 0; k < SPLIT; k++)
        if ((bp[k] + 7) / 8 != lim[k] / 8)
            return E_ERROR;
    return E_OK;
}

/*************************************************************************
// blocks
**************************************************************************/

/* the set bits of p[0 .. n-1] */
static NOINLINE u32 popcount(const byte *p, u32 n) {
    u32 c = 0, b;
    while (n--) {
        b = *p++;
        b -= b >> 1 & 0x55;
        b = (b & 0x33) + (b >> 2 & 0x33);
        c += (b + (b >> 4)) & 15;
    }
    return c;
}

/* where run_commands() is in the offset streams */
typedef struct {
    u32 fi, wi;     /* the next bit in the flag streams */
    u32 j1, j2, j3; /* the next 1, 2 and 3-byte offset */
} offsets_t;

#if UPX_MISA77_FAST

/* set bits in x */
INLINE u32 pop64(u64 x) {
    x -= x >> 1 & 0x5555555555555555ull;
    x = (x & 0x3333333333333333ull) + (x >> 2 & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
    return (u32) ((x * 0x0101010101010101ull) >> 56);
}

/* set bits in the n bits from bit pos of p, read 8 bytes at a time */
INLINE u32 flag_bits(const byte *p, u32 pos, u32 n) {
    u32 c = 0;
    while (n) {
        u32 k = n < 56 ? n : 56;
        c += pop64(le64(p + pos / 8) >> (pos & 7) & (((u64) 1 << k) - 1));
        pos += k;
        n -= k;
    }
    return c;
}

/* x = c ? y : x, without a branch: compilers turn selects by random flag
   bits into branches */
#if (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__) && !defined(_ILP32)
#define SELECT(x, y, c) __asm__("testl %2, %2\n\tcmovnel %1, %0" : "+r"(x) : "r"(y), "r"(c) : "cc")
#else
#define SELECT(x, y, c)                                                                            \
    do {                                                                                           \
        u32 m_ = 0u - (c);                                                                         \
        OPAQUE(m_);                                                                                \
        x ^= (x ^ (y)) & m_;                                                                       \
    } while (0)
#endif

/* The next n offsets, as minus their distances, into d[0 .. n-1].
   coded_block() has checked that the flag streams name exactly the
   offsets there are, so the 1-byte stream is read only up to its end, and
   each flag stream at most 8 bytes past it: still inside the work memory,
   as the streams are stored in order and WRK_SLACK bytes follow the last
   one. The wide offsets of the n are put together first, from their 2 or
   3 streams, in loops that compilers vectorize. Then, for up to 56 offsets
   at a time, by the flags in 64 bits: the 1-byte offsets go to the places
   of the 0 bits, one by one, and the wide ones to those of the 1 bits,
   each a 2 or a 3-byte offset by its second flag, without a branch. That
   takes fewer instructions than finding the width of each offset in turn,
   and its branches are predicted but for the end of each loop. */
/* once per 128 offsets */
static OUTOFLINE void merge_offsets(u32 *d, const byte *const *q, offsets_t *s, u32 n) {
    u32 w2[OFF_CHUNK + 1], w3[OFF_CHUNK + 1]; /* and one entry past them: read, not used */
    const u32 nw = flag_bits(q[S_F1], s->fi, n), n3 = flag_bits(q[S_F2], s->wi, nw);
    const byte *p1 = q[S_O1] + s->j1;
    const u32 *x2 = w2, *x3 = w3;
    u32 *const de = d + n, i;
    {
        const byte *l = q[S_O2L] + s->j2, *h = q[S_O2H] + s->j2;
        for (i = 0; i < nw - n3; i++)
            w2[i] = l[i] | (u32) h[i] << 8;
        w2[i] = 0;
        s->j2 += i;
    }
    {
        const byte *l = q[S_O3L] + s->j3, *m = q[S_O3M] + s->j3, *h = q[S_O3H] + s->j3;
        for (i = 0; i < n3; i++)
            w3[i] = l[i] | (u32) m[i] << 8 | (u32) h[i] << 16;
        w3[i] = 0;
        s->j3 += i;
    }
    while (d != de) {
        /* at least 57 bits of each flag stream: 56 offsets */
        u32 k = (u32) (de - d) < 56 ? (u32) (de - d) : 56;
        u64 mk = ((u64) 1 << k) - 1;
        u64 f1 = le64(q[S_F1] + s->fi / 8) >> (s->fi & 7) & mk; /* 2 or 3 bytes */
        u64 f2 = le64(q[S_F2] + s->wi / 8) >> (s->wi & 7);      /* 3 bytes, if 2 or 3 */
        u64 m;
        s->fi += k;
        s->wi += pop64(f1);
        for (m = ~f1 & mk; m; m &= m - 1)
            d[ctz64(m)] = 0u - (*p1++ + MIN_DIS);
        for (m = f1; m; m &= m - 1) {
            u32 b = (u32) f2 & 1, v2 = *x2, v3 = *x3;
            SELECT(v2, v3, b);
            d[ctz64(m)] = 0u - (v2 + MIN_DIS);
            f2 >>= 1;
            x2 += b ^ 1;
            x3 += b;
        }
        d += k;
    }
    s->j1 = (u32) (p1 - q[S_O1]);
}

#if AVX2_MERGE

typedef char v16qi __attribute__((__vector_size__(16)));
typedef long long v2di __attribute__((__vector_size__(16)));
typedef unsigned char v8qu __attribute__((__vector_size__(8)));
typedef u32 v8su __attribute__((__vector_size__(32)));

/* bit i of x -> 0xff in byte i */
INLINE u64 spread8(u64 x) {
    u64 y = (x * 0x0101010101010101ull) & 0x8040201008040201ull;
    return ((((y + 0x7f7f7f7f7f7f7f7full) | y) & 0x8080808080808080ull) >> 7) * 0xff;
}

/* pshufb indices for 8 lanes: lane i takes the next byte of a (index:
   its rank among the lanes not in m), or, if byte i of m is 0xff, the
   next byte of b (index 8 + its rank in m); *pc = the lanes in m */
INLINE u64 lanes(u64 m, u32 *pc) {
    u64 ones = m & 0x0101010101010101ull, inc = ones * 0x0101010101010101ull, ex = inc - ones;
    *pc = (u32) (inc >> 56);
    return (m & (ex + 0x0808080808080808ull)) | (~m & (0x0706050403020100ull - ex));
}

/* 8 bytes: lane i is byte x_i of a (0 to 7) or of b (8 to 15) */
AVX2_INLINE u64 pick8(u64 a, u64 b, u64 x) {
    v2di v = {(long long) a, (long long) b}, i = {(long long) x, 0};
    return (u64) ((v2di) __builtin_ia32_pshufb128((v16qi) v, (v16qi) i))[0];
}

INLINE void put64(byte *p, u64 v) { __builtin_memcpy(p, &v, 8); }

/* merge_offsets(), 8 offsets at a time with pshufb, as misa77's AVX2
   kernel does: first the wide offsets among the n into three byte
   planes in flag order, then the 1-byte offsets woven with them, and
   widened to 32 bits. The lane indices come from a multiply (prefix
   counts), not from a table. Reads up to 8 bytes past each stream, and
   writes d[] up to the next multiple of 8. */
static AVX2_TARGET void merge_offsets_avx2(wrk_t *w, u32 *d, const byte *const *q, offsets_t *s,
                                           u32 n) {
    const byte *p1 = q[S_O1] + s->j1, *p2 = q[S_O2L] + s->j2, *p3 = q[S_O3L] + s->j3;
    const u32 h2 = (u32) (q[S_O2H] - q[S_O2L]);
    const u32 m3 = (u32) (q[S_O3M] - q[S_O3L]), h3 = (u32) (q[S_O3H] - q[S_O3L]);
    byte *const lo = w->wide[0], *const mid = w->wide[1], *const hi = w->wide[2];
    const u32 fi = s->fi, wi = s->wi;
    u32 nw = 0, i, t;
    for (i = 0; i < n; i += 56) {
        u32 k = n - i < 56 ? n - i : 56;
        u64 f = le64(q[S_F1] + (fi + i) / 8) >> ((fi + i) & 7);
        nw += (u32) __builtin_popcountll(f & ((1ull << k) - 1));
    }
    /* the wide offsets: 2-byte ones from p2, 3-byte ones from p3 */
    for (i = 0; i < nw; i += 8) {
        u32 k = nw - i < 8 ? nw - i : 8, c3;
        u64 g = le64(q[S_F2] + (wi + i) / 8) >> ((wi + i) & 7);
        u64 x = lanes(spread8(g & ((1u << k) - 1)), &c3);
        put64(lo + i, pick8(le64(p2), le64(p3), x));
        put64(mid + i, pick8(le64(p2 + h2), le64(p3 + m3), x));
        put64(hi + i, pick8(0, le64(p3 + h3), x));
        p2 += k - c3;
        p3 += c3;
    }
    /* all of them, as minus their distances */
    for (i = t = 0; i < n; i += 8) {
        u32 k = n - i < 8 ? n - i : 8, cw;
        u64 f = le64(q[S_F1] + (fi + i) / 8) >> ((fi + i) & 7);
        u64 x = lanes(spread8(f & ((1u << k) - 1)), &cw);
        v8su v = __builtin_convertvector((v8qu) pick8(le64(p1), le64(lo + t), x), v8su) |
                 __builtin_convertvector((v8qu) pick8(0, le64(mid + t), x), v8su) << 8 |
                 __builtin_convertvector((v8qu) pick8(0, le64(hi + t), x), v8su) << 16;
        v = (0u - MIN_DIS) - v;
        __builtin_memcpy(d + i, &v, 32);
        p1 += k - cw;
        t += cw;
    }
    s->fi = fi + n, s->wi = wi + nw;
    s->j1 = (u32) (p1 - q[S_O1]), s->j2 = (u32) (p2 - q[S_O2L]), s->j3 = (u32) (p3 - q[S_O3L]);
}

/* AVX2 and the OS saving the ymm registers (OSXSAVE, AVX, XCR0 bits 1
   and 2) */
static int cpu_has_avx2(void) {
#if defined(__AVX2__)
    return 1;
#else
    u32 a, b, c, d;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0u), "c"(0u));
    if (a < 7)
        return 0;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1u), "c"(0u));
    if ((c >> 27 & 3) != 3)
        return 0;
    __asm__ __volatile__("xgetbv" : "=a"(a), "=d"(d) : "c"(0u));
    if ((a & 6) != 6)
        return 0;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7u), "c"(0u));
    return b >> 5 & 1;
#endif
}

#endif /* AVX2_MERGE */

/* a pointer difference: so is minus a distance, kept that way to address
   a match source as o + nd */
#if defined(_WIN64)
typedef long long sptr;
#else
typedef long sptr;
#endif

/* k > 0 commands, unchecked but for the distance: run_commands() has
   made sure that they have room for their wild writes inside the block,
   literals to read, and distances in op[] (or that a command beyond them
   reads an entry of w->offs and fails afterwards). 16 literal bytes and
   32 match bytes at once; a match source is at least 32 bytes behind.
   SUB: each literal is a difference to the byte one repeat distance
   (before this command) behind it. */
INLINE int batch(const u16 *cb, const byte **pcp, const byte **plp, byte **po, const u32 **pop,
                 sptr *pnd, const byte *dst, u32 k, u32 sub) {
    const byte *cp = *pcp, *const end = cp + k, *lp = *plp;
    byte *o = *po;
    const u32 *op = *pop;
    sptr nd = *pnd; /* minus the repeat distance */
    int r = E_OK;
    do {
        u32 c = *cp++, e = cb[c];
        sptr d = (int) *op; /* minus the next distance, if the command takes one */
        if (sub)
            add16(o, lp, o + nd);
        else
            copy16(o, lp);
        o += e & 255;
        lp += e & 255;
        nd = c >= FIRST_NEW ? d : nd;
        op += c >= FIRST_NEW;
        if ((sptr) (o - dst) + nd < 0) {
            r = E_LOOKBEHIND;
            break;
        }
        copy16(o, o + nd);
        copy16(o + 16, o + nd + 16);
        o += e >> 8;
    } while (cp < end);
    *pcp = cp, *plp = lp, *po = o, *pop = op, *pnd = nd;
    return r;
}

/* After the last distance: a batch whose commands take more distances than
   there are (a corrupt stream) reads up to BATCH entries past them before
   it fails. The work memory may hold anything there, a distance ahead of
   the output too: these fail the lookbehind check (or, past 2 GiB of
   output, read inside dst). */
INLINE void no_offsets(u32 *p) {
    u32 i;
    for (i = 0; i < BATCH; i++)
        p[i] = 0x80000000u;
}

/* the commands of a coded block: dst[bs .. be-1] */
static OUTOFLINE int run_commands(wrk_t *w, const byte *const *q, const u32 *cnt, u32 sub,
                                  byte *dst, u32 bs, u32 be, u32 *prep) {
    const byte *cp = q[S_CMD], *const ce = cp + cnt[S_CMD];
    const byte *lp = q[S_LIT], *const le = lp + cnt[S_LIT];
    byte *o = dst + bs;
    byte *const oe = dst + be;
    sptr nd = -(sptr) *prep; /* minus the repeat distance */
    u32 left = cnt[S_O1] + cnt[S_O2L] + cnt[S_O3L];
    const u32 *op = w->offs, *ope = w->offs; /* the merged distances not used yet */
    offsets_t s;
    s.fi = s.wi = s.j1 = s.j2 = s.j3 = 0;

    if (!left)
        no_offsets(w->offs);
#if AVX2_MERGE
    /* cpuid costs hundreds of cycles (more in a VM): only for a block
       with many offsets, once per call */
    if (w->avx2 == 2 && left >= 4096)
        w->avx2 = (byte) cpu_has_avx2();
#endif
    while (cp < ce) {
        u32 k = (u32) (ce - cp) < BATCH ? (u32) (ce - cp) : BATCH;
        if ((u32) (ope - op) < k && left) {
            /* fewer than k distances left: keep them, and merge more */
            u32 n = left < OFF_CHUNK ? left : OFF_CHUNK, r = (u32) (ope - op), i;
            for (i = 0; i < r; i++)
                w->offs[i] = op[i];
#if AVX2_MERGE
            if (w->avx2 == 1)
                merge_offsets_avx2(w, w->offs + r, q, &s, n);
            else
#endif
                merge_offsets(w->offs + r, q, &s, n);
            left -= n;
            op = w->offs;
            ope = op + r + n;
            if (!left)
                no_offsets(w->offs + r + n);
        }
        /* A command writes at most 47 bytes past its start, and reads 16
           literal bytes, of which it uses at most 15. A batch starts with
           lp <= le, so its reads end at most 15 * 64 + 1 bytes past le,
           inside the LIT_GAP bytes there, even if its commands take more
           literals than there are (it then fails below). */
        if ((u32) (oe - o) < 48 * k) {
            /* the block's end: the commands that write before oe */
            const u32 n_max = (u32) (oe - o);
            u32 n = 47, i;
            for (i = 0; i < k; i++) {
                u32 e = w->cmd[cp[i]];
                n += (e & 255) + (e >> 8);
                if (n > n_max)
                    break;
            }
            k = i;
        }
        if (k) {
            CHECK(sub ? batch(w->cmd, &cp, &lp, &o, &op, &nd, dst, k, 1)
                      : batch(w->cmd, &cp, &lp, &o, &op, &nd, dst, k, 0));
            if (op > ope || lp > le)
                return E_ERROR;
        } else { /* one command, exactly */
            u32 c = *cp++, nl = w->cmd[c] & 255, ml = w->cmd[c] >> 8, i;
            if (nl + ml > (u32) (oe - o) || nl > (u32) (le - lp))
                return E_ERROR;
            if (sub) {
                const byte *r = o + nd;
                for (i = 0; i < nl; i++)
                    o[i] = (byte) (lp[i] + r[i]);
            } else
                for (i = 0; i < nl; i++)
                    o[i] = lp[i];
            o += nl;
            lp += nl;
            if (c >= FIRST_NEW) {
                if (op == ope)
                    return E_ERROR;
                nd = (int) *op++;
            }
            if ((sptr) (o - dst) + nd < 0)
                return E_LOOKBEHIND;
            copy_fwd(o, o + nd, ml);
            o += ml;
        }
    }
    if (o != oe || lp != le || left || op != ope)
        return E_ERROR;
    *prep = (u32) -nd;
    return E_OK;
}

#else /* !UPX_MISA77_FAST */

/* the commands of a coded block: dst[bs .. be-1] */
static OUTOFLINE int run_commands(wrk_t *w, const byte *const *q, const u32 *cnt, u32 sub,
                                  byte *dst, u32 bs, u32 be, u32 *prep) {
    const byte *cp = q[S_CMD], *const ce = cp + cnt[S_CMD];
    const byte *lp = q[S_LIT], *const le = lp + cnt[S_LIT];
    const byte *p1 = q[S_O1], *p2 = q[S_O2L], *p3 = q[S_O3L];
    byte *o = dst + bs;
    byte *const oe = dst + be;
    u32 rep = *prep, fi = 0, wi = 0;
    const u32 off_cnt = cnt[S_O1] + cnt[S_O2L] + cnt[S_O3L];

    while (cp < ce) {
        u32 c = *cp++, nl = w->cmd[c] & 255, ml = w->cmd[c] >> 8, i;
#if X86
        /* with 48 bytes of the block left: 16 bytes of literals and 32 of
           the match, as the bytes past them are written again later. A
           match reads only behind o (its distance is at least 32). */
        const u32 room = (u32) (oe - o) >= 48;
#endif
        /* The literals are checked once, at the end: until then they may
           read past theirs, by at most the block's length (and 15 bytes),
           which stays inside the work memory. */
        if (nl + ml > (u32) (oe - o))
            return E_ERROR;
            /* literals; SUB: each one is a difference to the byte one repeat
               distance (before this command) behind it */
#if X86
        if (room) {
            if (sub) {
                /* each byte on its own (rep >= 32 > 16); written out, as
                   gcc 3.4 does not unroll the loop */
                const word h = ~(word) 0 / 255 * 128;
                const byte *r = o - rep;
                word x, y;
#define SUB_WORD(k)                                                                                \
    (x = LDW(lp + (k)), y = LDW(r + (k)), STW(o + (k), ((x & ~h) + (y & ~h)) ^ ((x ^ y) & h)))
                SUB_WORD(0);
                if (sizeof(word) < 16)
                    SUB_WORD(sizeof(word));
                if (sizeof(word) < 8) {
                    SUB_WORD(8);
                    SUB_WORD(12);
                }
#undef SUB_WORD
            } else {
                ST64(o, LD64(lp));
                ST64(o + 8, LD64(lp + 8));
            }
        } else
#endif
            if (sub) {
            const byte *r = o - rep;
            for (i = 0; i < nl; i++)
                o[i] = (byte) (lp[i] + r[i]);
        } else
            for (i = 0; i < nl; i++)
                o[i] = lp[i];
        o += nl;
        lp += nl;
        if (c >= FIRST_NEW) {
            /* the next offset: 1, 2 or 3 bytes, as the flags say */
            if (fi == off_cnt)
                return E_ERROR;
            if (q[S_F1][fi / 8] >> (fi & 7) & 1) {
                if (q[S_F2][wi / 8] >> (wi & 7) & 1) {
                    rep = p3[0] | (u32) p3[cnt[S_O3L]] << 8 | (u32) p3[2 * cnt[S_O3L]] << 16;
                    p3++;
                } else {
                    rep = p2[0] | (u32) p2[cnt[S_O2L]] << 8;
                    p2++;
                }
                wi++;
            } else
                rep = *p1++;
            fi++;
            rep += MIN_DIS;
        }
        if (rep > (u32) (o - dst))
            return E_LOOKBEHIND;
            /* the distance is at least 32 and a match at most 32 bytes long */
#if X86
        if (room) {
            const byte *r = o - rep;
            ST64(o, LD64(r));
            ST64(o + 8, LD64(r + 8));
            ST64(o + 16, LD64(r + 16));
            ST64(o + 24, LD64(r + 24));
        } else
#endif
            copy_fwd(o, o - rep, ml);
        o += ml;
    }
    if (o != oe || lp != le || fi != off_cnt)
        return E_ERROR;
    *prep = rep;
    return E_OK;
}

#endif /* UPX_MISA77_FAST */

/* a coded block at *pp (its mode byte), for dst[bs .. bs+len-1] */
static NOINLINE int coded_block(wrk_t *w, const byte **pp, const byte *pend, byte *dst, u32 bs,
                                u32 len, u32 *prep) {
    const byte *p = *pp;
    const byte *q[10];
    u32 cnt[10], stored[10], mode, coded, s, off_cnt, wide_cnt, cells = 0;
    byte *wp = (byte *) w + WRK_HEAD;
    const u32 be = bs + len;

    if ((u32) (pend - p) < 18)
        return E_INPUT;
    mode = p[0];
    cnt[S_CMD] = le24(p + 1);
    cnt[S_LIT] = le24(p + 4);
    cnt[S_O1] = le24(p + 7);
    cnt[S_O2L] = cnt[S_O2H] = le24(p + 10);
    cnt[S_O3L] = cnt[S_O3M] = cnt[S_O3H] = le24(p + 13);
    coded = le16(p + 16);
    p += 18;
    wide_cnt = cnt[S_O2L] + cnt[S_O3L];
    off_cnt = cnt[S_O1] + wide_cnt;
    cnt[S_F1] = (off_cnt + 7) / 8;
    cnt[S_F2] = (wide_cnt + 7) / 8;
    /* the counts are < 2^24, so the sums do not overflow */
    if (cnt[S_CMD] < 1 || cnt[S_CMD] > len || cnt[S_LIT] > len || off_cnt > cnt[S_CMD] ||
        3 * off_cnt > len || mode > 3 || coded >> 10)
        return E_ERROR;

    /* DELTA: a stride per cell, copied: the output may overwrite them in place */
    if (mode & 2) {
        cells = (be - 1) / CELL_SIZE - bs / CELL_SIZE + 1;
        if ((u32) (pend - p) < cells)
            return E_INPUT;
        for (s = 0; s < cells; s++) {
            if (p[s] > MAX_STRIDE)
                return E_ERROR;
            w->stride[s] = p[s];
        }
        p += cells;
    }

    /* the stored size of each coded stream; an empty stream is never coded */
    for (s = 0; s < 10; s++) {
        stored[s] = cnt[s];
        if (coded >> s & 1) {
            if (cnt[s] == 0)
                return E_ERROR;
            if ((u32) (pend - p) < 3)
                return E_INPUT;
            stored[s] = le24(p);
            p += 3;
        }
    }
    /* The streams, decoded or copied into the work memory: the block's
       input is then read before its output is written, which keeps the
       in-place margin small. */
    for (s = 0; s < 10; s++) {
        if ((u32) (pend - p) < stored[s])
            return E_INPUT;
        if (coded >> s & 1)
            CHECK(huf_stream(w, wp, cnt[s], p, stored[s]));
        else
            copy_fwd(wp, p, cnt[s]);
        q[s] = wp;
        wp += cnt[s];
#if UPX_MISA77_FAST
        if (s == S_LIT)
            wp += LIT_GAP;
#endif
        p += stored[s];
    }
    /* the bits past the last flag are 0 */
    if (((off_cnt & 7) && q[S_F1][off_cnt / 8] >> (off_cnt & 7)) ||
        ((wide_cnt & 7) && q[S_F2][wide_cnt / 8] >> (wide_cnt & 7)))
        return E_ERROR;
    /* flags for exactly the offsets there are: then an offset is there
       for each flag (of the 1-byte ones, the flags 0, as many as they) */
    if (popcount(q[S_F1], cnt[S_F1]) != wide_cnt || popcount(q[S_F2], cnt[S_F2]) != cnt[S_O3L])
        return E_ERROR;

    CHECK(run_commands(w, q, cnt, mode & 1, dst, bs, be, prep));

    /* DELTA: x[i] += x[i - stride] in each cell with a stride, ascending */
    for (s = 0; s < cells; s++) {
        u32 st = w->stride[s];
        u32 b = (bs / CELL_SIZE + s) * CELL_SIZE, e = b + CELL_SIZE;
        if (b < bs)
            b = bs;
        if (e > be || e < b)
            e = be;
#if UPX_MISA77_FAST
        /* 16 or 8 bytes at a time, which never read what they write */
        if (st >= 16)
            for (; e - b >= 16; b += 16)
                add16(dst + b, dst + b, dst + b - st);
        if (st >= 8)
            for (; e - b >= 8; b += 8)
                add8(dst + b, dst + b, dst + b - st);
#if LE_MEMCPY
        if (st <= 2 && st && e - b >= 8) {
            /* Strides 1 and 2, 8 bytes at a time: prefix sums of the even
               and of the odd bytes, each in 16-bit lanes (at most 3 * 255
               + 2 * 255 + 255: no carry into the next lane), by a multiply.
               Only the running sum c of all bytes so far (stride 1), or of
               the even and the odd ones (stride 2), goes from one 8 bytes
               to the next: one add. */
            const u64 lo = 0x00ff00ff00ff00ffull;
            u64 ones = 0x0001000100010001ull;
            u32 c = dst[b - 1], c2 = dst[b - 2]; /* b >= PREFIX */
            OPAQUE(ones);                        /* or compilers shift and add, which takes more */
            for (; e - b >= 8; b += 8) {
                u64 x, ev, od;
                __builtin_memcpy(&x, dst + b, 8);
                ev = x & lo;
                od = x >> 8 & lo;
                if (st == 1) {
                    /* byte 2k: c + bytes 0 .. 2k, byte 2k + 1: c + bytes 0 .. 2k + 1 */
                    u64 pe = (ev + c) * ones, po = od * ones;
                    c = (c + (u32) (((ev + od) * ones) >> 48)) & 255; /* all 8 bytes */
                    x = ((pe + (po << 16)) & lo) | ((pe + po) & lo) << 8;
                } else {
                    u64 pe = (ev + c2) * ones, po = (od + c) * ones;
                    x = (pe & lo) | (po & lo) << 8;
                    c2 = (u32) (pe >> 48) & 255;
                    c = (u32) (po >> 48) & 255;
                }
                __builtin_memcpy(dst + b, &x, 8);
            }
        }
        if (st > 2 && st < 8 && e - b >= 8) {
            /* 8 bytes at a time all the same, as prefix sums by doubling
               (add the bytes st back, then 2 st back, ...), plus the last
               st bytes before them, repeated every st bytes */
            u32 sh = 8 * st, k;
            u64 prev, x, r;
            __builtin_memcpy(&prev, dst + b - 8, 8); /* b >= PREFIX */
            for (; e - b >= 8; b += 8) {
                __builtin_memcpy(&x, dst + b, 8);
                r = prev >> (64 - sh);
                for (k = sh; k < 64; k <<= 1) {
                    x = addb(x, x << k);
                    r |= r << k;
                }
                prev = addb(x, r);
                __builtin_memcpy(dst + b, &prev, 8);
            }
        }
#endif
#endif
        if (st)
            for (; b < e; b++)
                dst[b] = (byte) (dst[b] + dst[b - st]);
    }
    *pp = p;
    return E_OK;
}

/*************************************************************************
// the stream
//
// [u56 size n][flags 0x02][blocks][first 32 bytes][last 48 bytes]
// or, for n <= 128: [u56 size n][flags 0x02][n bytes]
**************************************************************************/

static int decompress(const byte *src, u32 src_len, byte *dst, u32 *dst_len, wrk_t *w) {
    const byte *p = src + 8, *pend;
    u32 n, out, body_end, rep = 0; /* MIN_DIS once the codebook is there */

    if (src_len < 8)
        return E_INPUT;
    if (src[7] != FLAGS_ENTROPY)
        /* light (0x00) or heavy (0x01, 0x05) */
        return src[7] == 0 || src[7] == 1 || src[7] == 5 ? UPX_MISA77_E_UNSUPPORTED : E_ERROR;
    if (src[4] | src[5] | src[6])
        return E_OUTPUT;
    n = src[0] | (u32) src[1] << 8 | (u32) src[2] << 16 | (u32) src[3] << 24;
    if (n > *dst_len)
        return E_OUTPUT;
    if (n <= SMALL_LIM) {
        if (src_len - 8 < n)
            return E_INPUT;
        copy_fwd(dst, p, n);
        *dst_len = n;
        return E_OK;
    }
    if (src_len - 8 < PREFIX + SUFFIX)
        return E_INPUT;
    pend = src + src_len - (PREFIX + SUFFIX);
    /* the first block's matches, SUB literals and strides reach into the prefix */
    copy_fwd(dst, pend, PREFIX);
#if !UPX_MISA77_FAST /* the fast build waits for a coded block: small stored streams */
    cb_init(w);
    rep = MIN_DIS;
#endif
    body_end = n - SUFFIX;
    for (out = PREFIX; out < body_end;) {
        u32 len = BLOCK_SIZE - out % BLOCK_SIZE;
        if (len > body_end - out)
            len = body_end - out;
        if (p >= pend)
            return E_INPUT;
        if (*p & 4) { /* stored */
            if (*p != 4)
                return E_ERROR;
            if ((u32) (pend - p) - 1 < len)
                return E_INPUT;
            copy_fwd(dst + out, p + 1, len);
            p += 1 + len;
        } else {
#if UPX_MISA77_FAST
            if (rep == 0) { /* the codebook, before the first coded block */
                cb_init(w);
                rep = MIN_DIS;
#if AVX2_MERGE
                w->avx2 = 2; /* not asked yet */
#endif
            }
#endif
            CHECK(coded_block(w, &p, pend, dst, out, len, &rep));
        }
        out += len;
    }
    if (p != pend)
        return E_ERROR;
    copy_fwd(dst + body_end, src + src_len - SUFFIX, SUFFIX);
    *dst_len = n;
    return E_OK;
}

#if UPX_MISA77_CONTENT_SIZE
int UPX_MISA77_CALL upx_misa77_content_size(const unsigned char *src, unsigned src_len,
                                            unsigned *size) {
    if (src_len < 8 || src[7] != FLAGS_ENTROPY)
        return E_ERROR;
    if (src[4] | src[5] | src[6])
        return E_OUTPUT;
    *size = src[0] | (u32) src[1] << 8 | (u32) src[2] << 16 | (u32) src[3] << 24;
    return E_OK;
}
#endif

/* leave only the UPX_MISA77_* macros defined, for a file that includes this one */
#undef AVX2_INLINE
#undef AVX2_MERGE
#undef AVX2_TARGET
#undef BATCH
#undef BLOCK_SIZE
#undef BUILTIN_MEMCPY
#undef CELL_SIZE
#undef CHECK
#undef E_ERROR
#undef E_INPUT
#undef E_LOOKBEHIND
#undef E_OK
#undef E_OUTPUT
#undef FIRST_NEW
#undef FLAGS_ENTROPY
#undef HUF_LOG
#undef INLINE
#undef LD32
#undef LD64
#undef LDW
#undef LE_MEMCPY
#undef LIT_GAP
#undef MAX_CELLS
#undef MAX_STRIDE
#undef MIN_DIS
#undef NOINLINE
#undef OFF_CHUNK
#undef OPAQUE
#undef OUTOFLINE
#undef PREFIX
#undef SELECT
#undef SMALL_LIM
#undef SPLIT
#undef ST64
#undef STW
#undef SUFFIX
#undef S_CMD
#undef S_F1
#undef S_F2
#undef S_LIT
#undef S_O1
#undef S_O2H
#undef S_O2L
#undef S_O3H
#undef S_O3L
#undef S_O3M
#undef WRK_HEAD
#undef WRK_SLACK
#undef X86

#endif /* UPX_MISA77_INTERFACE_ONLY */
