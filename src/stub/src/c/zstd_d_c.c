/* zstd_d_c.c -- small, freestanding Zstandard decompressor for UPX stubs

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

/* Implements the decoding side of RFC 8878 (Zstandard frames), without
   dictionaries.

   Design notes (why this plays well with UPX stubs):
     - Freestanding C: no #include at all, no libc calls, no malloc.
       This one file is the whole decoder, and also its own header
       (see "the public interface" below). The only state is the caller-supplied work memory
       (or a local on the stack), so the code is reentrant and position
       independent.
     - No static data at all, not even const tables: the predefined FSE
       distributions and the length code tables are computed from
       integer immediates. Built with the flags in CMakeLists.txt the
       object file has only a .text section and no relocations against
       data, so it can be pasted into a stub as one blob.
     - Output goes straight to dst. Matches copy from dst (the whole
       frame is the window). Huffman literals are decoded lazily from the
       four streams while executing sequences, and sequences are executed
       as they are decoded: there is no 128 KiB literals buffer and no
       sequence buffer.
     - All sizes and pointer arithmetic are 32-bit (UPX handles < 4 GiB);
       64-bit integers are used only for the frame content size, the
       optional XXH64 checksum and the bit container.
*/

/*************************************************************************
// the public interface
//
// This file is also its own header: a caller does
//     #define UPX_ZSTD_INTERFACE_ONLY 1
//     #include "zstd_d_c.c"
// and gets only this section (also from C++).
**************************************************************************/

#ifndef UPX_ZSTD_INTERFACE_INCLUDED
#define UPX_ZSTD_INTERFACE_INCLUDED 1

#ifdef __cplusplus
extern "C" {
#endif

/* Calling convention of the functions below: by default the target's.
   A program that calls a Win64 stub object (built with -mabi=ms, see
   README) from SysV code defines it as __attribute__((__ms_abi__)). */
#ifndef UPX_ZSTD_CALL
#define UPX_ZSTD_CALL
#endif

/* error codes, compatible with UCL_E_xxx where the meaning is the same */
#define UPX_ZSTD_E_OK                 0
#define UPX_ZSTD_E_ERROR              (-1)   /* corrupt input data */
#define UPX_ZSTD_E_INPUT_OVERRUN      (-201) /* input truncated */
#define UPX_ZSTD_E_OUTPUT_OVERRUN     (-202) /* output buffer too small */
#define UPX_ZSTD_E_LOOKBEHIND_OVERRUN (-203) /* match offset out of range */
#define UPX_ZSTD_E_UNSUPPORTED        (-207) /* dictionary frame */
#define UPX_ZSTD_E_CHECKSUM           (-208) /* content checksum mismatch */

/* size of the work memory needed by upx_zstd_decompress_wrk();
   the memory must be 8-byte aligned and need not be initialized */
#define UPX_ZSTD_WRKMEM_SIZE 14400u

/* Decompress all zstd frames (skippable frames are skipped) in
   src[0 .. src_len-1] into dst.
   On entry *dst_len is the capacity of dst, on return the number of bytes
   written. Returns UPX_ZSTD_E_OK (0) or a negative error code.
   upx_zstd_decompress() keeps its work memory on the stack
   (about UPX_ZSTD_WRKMEM_SIZE bytes). */
int UPX_ZSTD_CALL upx_zstd_decompress(const unsigned char *src, unsigned src_len,
                                      unsigned char *dst, unsigned *dst_len);
int UPX_ZSTD_CALL upx_zstd_decompress_wrk(const unsigned char *src, unsigned src_len,
                                          unsigned char *dst, unsigned *dst_len, void *wrkmem);

/* Sum of the Frame_Content_Size fields of all frames in src.
   Returns 0 on success, UPX_ZSTD_E_ERROR if a frame does not record
   its size or the input is not zstd, UPX_ZSTD_E_OUTPUT_OVERRUN if the
   total does not fit in 32 bits. Only parses headers (walks blocks).
   Not built with -DUPX_ZSTD_CONTENT_SIZE=0 (the stub build). */
int UPX_ZSTD_CALL upx_zstd_content_size(const unsigned char *src, unsigned src_len, unsigned *size);

#ifdef __cplusplus
}
#endif

#endif /* UPX_ZSTD_INTERFACE_INCLUDED */

/*************************************************************************
// the implementation
**************************************************************************/

#ifndef UPX_ZSTD_INTERFACE_ONLY

/* Verify the optional XXH64 content checksum. UPX checks its own
   checksums, so a stub can build with -DUPX_ZSTD_CHECKSUM=0. */
#ifndef UPX_ZSTD_CHECKSUM
#define UPX_ZSTD_CHECKSUM 1
#endif

/* Provide upx_zstd_content_size(). A stub knows its sizes and can build
   with -DUPX_ZSTD_CONTENT_SIZE=0. */
#ifndef UPX_ZSTD_CONTENT_SIZE
#define UPX_ZSTD_CONTENT_SIZE 1
#endif

/* Fast paths (4-way Huffman decoding into a literals area inside dst,
   copies that may write a few bytes ahead, unchecked bit reads). Off by
   default under -Os, where code size matters more. Both settings produce
   the same output and write only what the exact decoder may write, so
   in-place margins do not depend on this. */
#ifndef UPX_ZSTD_FAST
#if defined(__OPTIMIZE_SIZE__)
#define UPX_ZSTD_FAST 0
#else
#define UPX_ZSTD_FAST 1
#endif
#endif

typedef unsigned char byte;
typedef unsigned short u16;
typedef short s16;
typedef unsigned int u32;
typedef unsigned long long u64;
/* -DUPX_ZSTD_TEST_UPTR16=1 (tests only): a 16-byte uptr, as with a CHERI
   capability, here an unsigned __int128 next to 8-byte pointers */
#ifndef UPX_ZSTD_TEST_UPTR16
#define UPX_ZSTD_TEST_UPTR16 0
#endif
#if UPX_ZSTD_TEST_UPTR16
typedef unsigned __int128 uptr;
#elif defined(__UINTPTR_TYPE__)
typedef __UINTPTR_TYPE__ uptr;
#elif defined(_WIN64) /* LLP64: long is 32-bit */
typedef unsigned long long uptr;
#else
typedef unsigned long uptr;
#endif

typedef char upx_zstd_assert_u32[sizeof(u32) == 4 ? 1 : -1];
typedef char upx_zstd_assert_u64[sizeof(u64) == 8 ? 1 : -1];
typedef char
    upx_zstd_assert_uptr[sizeof(uptr) == (UPX_ZSTD_TEST_UPTR16 ? 16 : sizeof(void *)) ? 1 : -1];

#if (defined(__GNUC__) || defined(__clang__)) && !defined(__OPTIMIZE_SIZE__)
#define INLINE static __inline__ __attribute__((__always_inline__))
#elif defined(__GNUC__) || defined(__clang__)
#define INLINE static __inline__
#else
#define INLINE static
#endif

/* The size build keeps functions out of line: inlining the bit reader
   at every call, or the block decoder into the frame loop, costs more
   (code copies, register spills) than the calls. SMALLFN: a helper that
   the fast build inlines. */
#if !UPX_ZSTD_FAST && (defined(__GNUC__) || defined(__clang__))
#define NOINLINE __attribute__((__noinline__))
#else
#define NOINLINE
#endif
#if UPX_ZSTD_FAST
#define SMALLFN INLINE
#else
#define SMALLFN static NOINLINE
#endif

/* Fast build on x86-64: the hot functions are compiled twice, once for
   BMI2 (shifts that need no cl, bzhi), and cpuid picks one per call.
   Off by default; -DUPX_ZSTD_BMI2=1 turns it on. With -mbmi2 it is not
   needed. */
#ifndef UPX_ZSTD_BMI2
#define UPX_ZSTD_BMI2 0
#endif
#if UPX_ZSTD_FAST && UPX_ZSTD_BMI2 && defined(__x86_64__) && !defined(__BMI2__) &&                 \
    (defined(__GNUC__) || defined(__clang__))
#define BMI2_DISPATCH 1
#define BMI2_TARGET   __attribute__((__noinline__, __target__("bmi2")))
#else
#define BMI2_DISPATCH 0
#endif
/* fast sequence decoding: compute bit masks (BMI2: bzhi; not x86: cheap
   shifts) or load them from a table (x86 without BMI2) */
#if BMI2_DISPATCH
#define SEQ_BZHI bmi2
#elif defined(__BMI2__) || !(defined(__i386__) || defined(__x86_64__))
#define SEQ_BZHI 1
#else
#define SEQ_BZHI 0
#endif

#define E_OK         UPX_ZSTD_E_OK
#define E_ERROR      UPX_ZSTD_E_ERROR
#define E_INPUT      UPX_ZSTD_E_INPUT_OVERRUN
#define E_OUTPUT     UPX_ZSTD_E_OUTPUT_OVERRUN
#define E_LOOKBEHIND UPX_ZSTD_E_LOOKBEHIND_OVERRUN

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        int r_ = (x);                                                                              \
        if (r_ != E_OK)                                                                            \
            return r_;                                                                             \
    } while (0)

#define BLOCK_MAX   (1u << 17)
#define HUF_MAX_LOG 11
#define LL_MAX_LOG  9
#define ML_MAX_LOG  9
#define OF_MAX_LOG  8
#define LL_MAX_SYM  35
#define ML_MAX_SYM  52
#define OF_MAX_SYM  31

/* one cell of an FSE decoding table for sequences: the next state is
   next + read(nb); the decoded value is xbase + read(xbits) */
typedef struct {
    u32 xbase;
    u16 next;
    byte nb;
    byte xbits;
} cell_t;

/* Huffman table entry: the fast build keeps nbBits in the low bits, so it
   can shift by the entry itself; the size build the symbol (smaller code) */
#if UPX_ZSTD_FAST
#define HUF_ENTRY(sym, nb) ((nb) | (sym) << 8)
#define HUF_SYM(e)         ((byte) ((e) >> 8))
#define HUF_NB(e)          ((e) &15)
#else
#define HUF_ENTRY(sym, nb) ((sym) | (nb) << 8)
#define HUF_SYM(e)         ((byte) (e))
#define HUF_NB(e)          ((e) >> 8)
#endif

typedef struct {
    u16 huf[1u << HUF_MAX_LOG]; /* HUF_ENTRY(symbol, nbBits) */
    cell_t ll[1u << LL_MAX_LOG];
    cell_t of[1u << OF_MAX_LOG];
    cell_t ml[1u << ML_MAX_LOG];
    u32 rep[3];
    byte log[4]; /* LL, OF, ML, HUF */
    byte valid;  /* bit n: log[n] table is valid */
#if BMI2_DISPATCH
    byte bmi2; /* the CPU has BMI2: 0 no, 1 yes, 2 not asked yet */
#endif
} wrk_t;

typedef char upx_zstd_assert_wrk[sizeof(wrk_t) <= UPX_ZSTD_WRKMEM_SIZE ? 1 : -1];

/*************************************************************************
// the entry points, first in the file and so (gcc: with
// -fno-toplevel-reorder) first in .text: a stub that pastes the object
// as a blob calls upx_zstd_decompress() at offset 0. decompress() is
// static, so the calls to it need no relocation.
**************************************************************************/

static int decompress(const byte *src, u32 src_len, byte *dst, u32 *dst_len, wrk_t *w);

int UPX_ZSTD_CALL upx_zstd_decompress(const unsigned char *src, unsigned src_len,
                                      unsigned char *dst, unsigned *dst_len) {
    wrk_t w;
    return decompress(src, src_len, dst, dst_len, &w);
}

int UPX_ZSTD_CALL upx_zstd_decompress_wrk(const unsigned char *src, unsigned src_len,
                                          unsigned char *dst, unsigned *dst_len, void *wrkmem) {
    return decompress(src, src_len, dst, dst_len, (wrk_t *) wrkmem);
}

/*************************************************************************
// helpers
**************************************************************************/

/* little-endian, n <= 4 bytes */
SMALLFN u32 rdle(const byte *p, unsigned n) {
    u32 v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

INLINE u32 le16(const byte *p) { return p[0] | (u32) p[1] << 8; }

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
#define LD32(p)    (((const u32_any *) (const void *) (p))->v)
#define ST32(p, x) (((u32_any *) (void *) (p))->v = (x))
#define LD64(p)    (((const u64_any *) (const void *) (p))->v)
#define ST64(p, x) (((u64_any *) (void *) (p))->v = (x))
/* a register: 4 or 8 bytes; uptr when it is one, not where a pointer
   is wider (16 bytes for a CHERI capability) */
#if UPX_ZSTD_TEST_UPTR16 || (defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ > 8)
typedef u64 word;
#else
typedef uptr word;
#endif
typedef struct {
    word v;
} __attribute__((__packed__, __may_alias__)) word_any;
#define STW(p, x) (((word_any *) (void *) (p))->v = (x))
#else
#define X86 0
#endif

/* __builtin_memcpy with a fixed size is expanded inline, except where
   unaligned access is missing and the compiler gives up: gcc 4.1 calls
   memcpy on ARMv4/v5 (UPX's arm stubs), so there the bytes are copied */
#if (defined(__GNUC__) || defined(__clang__)) &&                                                   \
    !(defined(__arm__) && !defined(__ARM_FEATURE_UNALIGNED))
#define BUILTIN_MEMCPY 1
#else
#define BUILTIN_MEMCPY 0
#endif

#if UPX_ZSTD_FAST && BUILTIN_MEMCPY && defined(__BYTE_ORDER__) &&                                  \
    __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
/* fast build, little-endian: one unaligned load each (compilers do not
   always merge the byte loads below, e.g. once inlined into le64) */
INLINE u32 le32(const byte *p) {
    u32 v;
    __builtin_memcpy(&v, p, 4);
    return v;
}
INLINE u64 le64(const byte *p) {
    u64 v;
    __builtin_memcpy(&v, p, 8);
    return v;
}
#else
INLINE u32 le32(const byte *p) {
    return p[0] | (u32) p[1] << 8 | (u32) p[2] << 16 | (u32) p[3] << 24;
}
#if UPX_ZSTD_FAST || UPX_ZSTD_CHECKSUM
INLINE u64 le64(const byte *p) { return le32(p) | (u64) le32(p + 4) << 32; }
#endif
#endif

#if UPX_ZSTD_FAST && (defined(__GNUC__) || defined(__clang__))
INLINE unsigned highbit(u32 v) { return 31 - (unsigned) __builtin_clz(v); } /* v != 0 */
#else
static unsigned highbit(u32 v) /* v != 0; a loop: no clz helper call */
{
    unsigned r = 0;
    while (v >>= 1)
        r++;
    return r;
}
#endif

#if UPX_ZSTD_FAST
/* count of trailing zero bits, v != 0 (the fast Huffman decoder) */
#ifdef __cplusplus /* this file also compiles as C++ */
#define UPX_ZSTD_EXTERN_C extern "C"
#else
#define UPX_ZSTD_EXTERN_C
#endif
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ < 4 && defined(__x86_64__)
/* gcc 3.x (the amd64 stub compiler) lowers __builtin_ctzll to a call of
   the libgcc helper __ctzdi2, which a stub blob cannot link: use bsf */
INLINE unsigned ctz64(u64 v) {
    u64 r;
    __asm__("bsfq %1,%0" : "=r"(r) : "rm"(v) : "cc");
    return (unsigned) r;
}
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__LP64__) || defined(_WIN64))
INLINE unsigned ctz64(u64 v) { return (unsigned) __builtin_ctzll(v); }
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
/* MSVC Win64: the intrinsic, declared here instead of with <intrin.h> */
UPX_ZSTD_EXTERN_C unsigned char _BitScanForward64(unsigned long *index, unsigned __int64 mask);
#pragma intrinsic(_BitScanForward64)
INLINE unsigned ctz64(u64 v) {
    unsigned long r;
    _BitScanForward64(&r, v);
    return (unsigned) r;
}
#elif defined(_MSC_VER)
UPX_ZSTD_EXTERN_C unsigned char _BitScanForward(unsigned long *index, unsigned long mask);
#pragma intrinsic(_BitScanForward)
INLINE unsigned ctz64(u64 v) {
    unsigned long r;
    if (_BitScanForward(&r, (unsigned long) v))
        return (unsigned) r;
    _BitScanForward(&r, (unsigned long) (v >> 32));
    return 32 + (unsigned) r;
}
#else
INLINE unsigned ctz64(u64 v) {
    unsigned r = 0;
    u32 w = (u32) v;
    if (w == 0) {
        w = (u32) (v >> 32);
        r = 32;
    }
    while (!(w & 1)) {
        w >>= 1;
        r++;
    }
    return r;
}
#endif
#endif

#if UPX_ZSTD_FAST || !X86 /* the x86 stub copies words */
INLINE void copy8(byte *d, const byte *s) {
#if BUILTIN_MEMCPY
    __builtin_memcpy(d, s, 8);
#else
    unsigned i;
    for (i = 0; i < 8; i++)
        d[i] = s[i];
#endif
}
#endif

#if X86 && !UPX_ZSTD_FAST
/* a match closer than 8 (runs), n > 16: its first P bytes one by one, P
   the multiple of the distance in 8 .. 14; then each 8 bytes from P
   back, which are final. Out of copy_fwd(): its registers would cost
   every call. */
static NOINLINE void copy_near(byte *d, const byte *s, u32 n) {
    u32 P = (u32) (d - s), i;
    while (P < 8)
        P += (u32) (d - s);
    for (i = 0; i < P; i++)
        d[i] = s[i];
    for (; i + 8 <= n; i += 8)
        ST64(d + i, LD64(d + i - P));
    for (; i < n; i++)
        d[i] = d[i - P];
}
#endif

/* forward copy, d <= s or d >= s + n (also correct for in-place use) */
SMALLFN void copy_fwd(byte *d, const byte *s, u32 n) {
#if X86 && !UPX_ZSTD_FAST
    /* 8 bytes at a time, the last 8 (or the last 4 of 4 .. 7) again from
       their end: they overlap bytes already copied, which hold their
       final values (d and s are at least 8 apart), and nothing past d + n
       is written */
    if ((uptr) s - (uptr) d >= 8 && (uptr) d - (uptr) s >= 8) {
        if (n >= 8) {
            byte *de = d + n - 8;
            const byte *se = s + n - 8;
            for (; n > 8; n -= 8, d += 8, s += 8)
                ST64(d, LD64(s));
            ST64(de, LD64(se));
            return;
        }
        if (n >= 4) {
            u32 x = LD32(s), y = LD32(s + n - 4);
            ST32(d, x);
            ST32(d + n - 4, y);
            return;
        }
    } else if (d > s && n > 16) {
        copy_near(d, s, n);
        return;
    }
#else
    if ((uptr) s - (uptr) d >= 8 && (uptr) d - (uptr) s >= 8)
        for (; n >= 8; n -= 8, d += 8, s += 8)
            copy8(d, s);
#endif
    while (n--)
        *d++ = *s++;
}

/* a raw block: like copy_fwd, but the fast build copies 32 bytes at a
   time while d and s are far apart (-O3 vectorizes copy_fwd's loops,
   -O2 does not). Not in copy_fwd itself: the check would cost the many
   short literal copies. */
INLINE void copy_raw(byte *d, const byte *s, u32 n) {
#if UPX_ZSTD_FAST && BUILTIN_MEMCPY
    if ((uptr) s - (uptr) d >= 32 && (uptr) d - (uptr) s >= 32)
        for (; n >= 32; n -= 32, d += 32, s += 32) {
            __builtin_memcpy(d, s, 16);
            __builtin_memcpy(d + 16, s + 16, 16);
        }
#endif
    copy_fwd(d, s, n);
}

/* n copies of c (RLE blocks and literals) */
INLINE void fill(byte *d, byte c, u32 n) {
#if X86 && !UPX_ZSTD_FAST
    /* a word at a time */
    word v = c * (~(word) 0 / 255);
    for (; n >= sizeof(word); n -= sizeof(word), d += sizeof(word))
        STW(d, v);
#endif
#if UPX_ZSTD_FAST
    /* 16 at a time without the vectorizer (and without memset) */
    u64 v = c * 0x0101010101010101ull;
    for (; n >= 16; n -= 16, d += 16) {
        copy8(d, (const byte *) &v);
        copy8(d + 8, (const byte *) &v);
    }
#endif
    while (n--)
        *d++ = c;
}

#if UPX_ZSTD_FAST
/* copy n bytes in 8-byte chunks, 16 per step: may write up to 15 bytes
   past d + n; d and s must be at least 8 apart (d < s or d >= s + 8).
   Most literal runs and matches are short: the first 16 bytes need no
   loop. */
/* 16 bytes through a temporary: correct for any overlap */
INLINE void copy16(byte *d, const byte *s) {
#if BUILTIN_MEMCPY
    byte t[16];
    __builtin_memcpy(t, s, 16);
    __builtin_memcpy(d, t, 16);
#else
    copy8(d, s);
    copy8(d + 8, s + 8);
#endif
}

/* like copy_wild, for d and s at least 16 apart (d + 16 <= s or s + 16 <= d) */
INLINE void copy_wild16(byte *d, const byte *s, u32 n) {
    byte *e = d + n;
    copy16(d, s);
    if (n > 16) {
        d += 16;
        s += 16;
        do {
            copy16(d, s);
            d += 16;
            s += 16;
        } while (d < e);
    }
}

INLINE void copy_wild(byte *d, const byte *s, u32 n) {
    byte *e = d + n;
    copy8(d, s);
    copy8(d + 8, s + 8);
    if (n > 16) {
        d += 16;
        s += 16;
        do {
            copy8(d, s);
            copy8(d + 8, s + 8);
            d += 16;
            s += 16;
        } while (d < e);
    }
}

/* match of ml bytes at distance off >= 1; may write up to 15 bytes past */
INLINE void copy_match_wild(byte *op, u32 off, u32 ml) {
    const byte *m = op - off;
    if (off >= 16)
        copy_wild16(op, m, ml);
    else if (off >= 8)
        copy_wild(op, m, ml);
    else {
        /* a multiple of the period that is >= 8 */
        u32 d = off, i;
        while (d < 8)
            d += off;
        if (ml <= d) {
            for (i = 0; i < ml; i++)
                op[i] = m[i];
        } else {
            for (i = 0; i < d; i++)
                op[i] = m[i];
            copy_wild(op + d, op, ml - d);
        }
    }
}
#endif

/*************************************************************************
// backward bit stream (FSE, Huffman); bits are read from the end
**************************************************************************/

/* A 64-bit container in both builds. The size build refills inside
   every read, byte by byte to >= 56 bits; the fast build refills
   explicitly (FILL), 32 bits at a time. In place, the margin a stream
   needs depends on when its bytes are read: with the same container on
   every target, a margin found on a 64-bit host is also safe for a
   32-bit stub (with a register-sized one, i386 needed up to 579 B more
   and could return wrong output). */
typedef u64 bc_t;
#if UPX_ZSTD_FAST
#define FILL(b) br_fill(b)
#else
#define FILL(b) ((void) 0)
#endif
#define BC_BITS 64

typedef struct {
    bc_t c;        /* container: the low n bits are the unread ones */
    int n;         /* may go negative when reading past the start */
    const byte *p; /* next byte to load is p[-1] */
    const byte *s; /* start of the stream */
} br_t;

/* afterwards n >= BC_BITS - 8 unless the stream is exhausted */
SMALLFN void br_fill(br_t *b) {
#if UPX_ZSTD_FAST
    if (b->n < 32 && b->p - b->s >= 4) {
        b->p -= 4;
        b->c = (b->c << 32) | le32(b->p);
        b->n += 32;
        return;
    }
#endif
    while (b->n < BC_BITS - 8 && b->p > b->s) {
        b->c = (b->c << 8) | *--b->p;
        b->n += 8;
    }
}

#if UPX_ZSTD_FAST
/* the size build's refill, byte by byte to >= 56 bits: in place, where
   the fast build must read no byte later than the size build does */
SMALLFN void br_fill_bytes(br_t *b) {
    while (b->n < BC_BITS - 8 && b->p > b->s) {
        b->c = (b->c << 8) | *--b->p;
        b->n += 8;
    }
}
#endif

/* peek k <= 31 bits; bits beyond the start of the stream read as 0 */
INLINE u32 br_look(const br_t *b, unsigned k) {
    int n = b->n - (int) k;
    u32 v;
#if !UPX_ZSTD_FAST && !defined(__i386__) && !defined(_M_IX86)
    if (sizeof(void *) == 4) {
        /* the size build on 32-bit targets other than x86, in 32-bit
           halves: at -Os gcc may turn a 64-bit shift by a variable count
           into a call to a libgcc helper (__lshrdi3 on MIPS), which a
           stub cannot link */
        u32 lo = (u32) b->c, hi = (u32) (b->c >> 32);
        if (n >= 32)
            v = hi >> (n - 32);
        else if (n > 0)
            v = lo >> n | hi << (32 - n);
        else if (n > -32)
            v = lo << -n;
        else
            v = 0;
        return v & ((1u << k) - 1);
    }
#endif
    if (n >= 0)
        v = (u32) (b->c >> n);
    else if (n > -32)
        v = (u32) (b->c << -n);
    else
        v = 0;
    return v & ((1u << k) - 1);
}

INLINE void br_skip(br_t *b, unsigned k) {
    b->n -= (int) k;
    if (b->n < -64)
        b->n = -64;
}

/* k <= 31 bits; the fast build: the caller refills */
SMALLFN u32 br_read(br_t *b, unsigned k) {
    u32 v;
#if X86 && !UPX_ZSTD_FAST
    /* br_fill(), without the call */
    while (b->n < BC_BITS - 8 && b->p > b->s) {
        b->c = (b->c << 8) | *--b->p;
        b->n += 8;
    }
#elif !UPX_ZSTD_FAST
    br_fill(b);
#endif
    v = br_look(b, k);
    br_skip(b, k);
    return v;
}

INLINE int br_done(const br_t *b) { return b->n == 0 && b->p == b->s; }

static int br_init(br_t *b, const byte *src, u32 size) {
    byte last;
    if (size == 0)
        return E_INPUT;
    last = src[size - 1];
    if (last == 0)
        return E_ERROR;
    b->s = src;
    b->p = src + size;
    b->c = 0;
    b->n = 0;
    br_fill(b);
    b->n -= 8 - (int) highbit(last); /* zero padding and the end mark */
    br_fill(b);
    return E_OK;
}

/*************************************************************************
// FSE tables
**************************************************************************/

#if UPX_ZSTD_FAST
/* refill to >= 56 bits from the 8 bytes below p; needs p - s >= 8 */
#define BR_FILL56(b)                                                                               \
    if ((b).n <= 55) {                                                                             \
        unsigned nb_ = (unsigned) (63 - (b).n) >> 3;                                               \
        (b).c = ((b).c << (8 * nb_)) | (le64((b).p - 8) >> (64 - 8 * nb_));                        \
        (b).p -= nb_;                                                                              \
        (b).n += (int) (8 * nb_);                                                                  \
    }
#endif

/* read k <= 16 bits at bit position pos of a little-endian stream */
static u32 fwd_bits(const byte *src, u32 size, u32 pos, unsigned k) {
    u32 i = pos >> 3, v = 0;
    unsigned j;
    for (j = 0; j < 4; j++)
        if (i + j < size)
            v |= (u32) src[i + j] << (8 * j);
    return (v >> (pos & 7)) & ((1u << k) - 1);
}

/* FSE_Table_Description -> normalized counts */
static int fse_read_ncount(const byte *src, u32 size, s16 *norm, unsigned *maxsym, unsigned *plog,
                           unsigned maxlog, u32 *used) {
    u32 pos = 4;
    int remaining, threshold, nbits;
    unsigned sym = 0, log, prev0 = 0;

    if (size < 1)
        return E_INPUT;
    log = (src[0] & 15) + 5;
    if (log > maxlog)
        return E_ERROR;
    remaining = (1 << log) + 1;
    threshold = 1 << log;
    nbits = (int) log + 1;
    while (remaining > 1) {
        int max, count;
        u32 v;
        if (prev0) {
            u32 r, i;
            do { /* 2-bit repeat flags: number of further zero counts */
                if (pos > size * 8)
                    return E_ERROR;
                r = fwd_bits(src, size, pos, 2);
                pos += 2;
                for (i = 0; i < r; i++) {
                    if (sym > *maxsym)
                        return E_ERROR;
                    norm[sym++] = 0;
                }
            } while (r == 3);
        }
        if (sym > *maxsym || pos > size * 8)
            return E_ERROR;
        max = 2 * threshold - 1 - remaining;
        v = fwd_bits(src, size, pos, (unsigned) nbits);
        if ((int) (v & (u32) (threshold - 1)) < max) {
            count = (int) (v & (u32) (threshold - 1));
            pos += (u32) nbits - 1;
        } else {
            count = (int) (v & (u32) (2 * threshold - 1));
            if (count >= threshold)
                count -= max;
            pos += (u32) nbits;
        }
        count--; /* -1 means "less than 1" */
        remaining -= count < 0 ? -count : count;
        norm[sym++] = (s16) count;
        prev0 = (count == 0);
        while (remaining < threshold) {
            nbits--;
            threshold >>= 1;
        }
    }
    if (remaining != 1 || pos > size * 8)
        return E_ERROR;
    *maxsym = sym - 1;
    *plog = log;
    *used = (pos + 7) >> 3;
    return E_OK;
}

/* build a decoding table; the symbol is left in cell.xbase */
static int fse_build(cell_t *t, const s16 *norm, unsigned maxsym, unsigned log) {
    u16 next[64];
    u32 size = 1u << log, mask = size - 1, pos = 0, i;
    u32 step = (size >> 1) + (size >> 3) + 3;
    int high = (int) size - 1;
    unsigned s;

    for (s = 0; s <= maxsym; s++) {
        if (norm[s] == -1) {
            t[high--].xbase = s;
            next[s] = 1;
        } else
            next[s] = (u16) norm[s];
    }
    for (s = 0; s <= maxsym; s++) {
        int k;
        for (k = 0; k < norm[s]; k++) {
            t[pos].xbase = s;
            do
                pos = (pos + step) & mask;
            while ((int) pos > high);
        }
    }
    if (pos != 0)
        return E_ERROR;
    for (i = 0; i < size; i++) {
        u32 x = next[t[i].xbase]++;
        unsigned nb = log - highbit(x);
        t[i].nb = (byte) nb;
        t[i].next = (u16) ((x << nb) - size);
    }
    return E_OK;
}

/* predefined distributions, run-length coded: one byte per run,
   count << 3 | (value + 1), up to 4 runs per word; returns maxsym */
static NOINLINE unsigned unpack_norm(s16 *norm, u32 a, u32 b, u32 c) {
    unsigned n = 0;
    for (; a; a = b, b = c, c = 0)
        for (; a; a >>= 8) {
            unsigned k = (a >> 3) & 31;
            while (k--)
                norm[n++] = (s16) ((int) (a & 7) - 1);
        }
    return n - 1;
}

#if !UPX_ZSTD_FAST
/* value base and extra bits of LL (kind 0), OF (1) and ML (2) codes.
   LL codes >= 16 and ML codes >= 32 have 1,1,1,1,2,2,3,3,4 extra bits
   (ML: then 4,5), then bits jump by 2 and grow by 1; each base is the
   previous base plus 1 << previous bits */
static NOINLINE void code_info(unsigned kind, u32 s, cell_t *c) {
    u32 first = 16, base = 16, lim = 9, bits = 0, i;
    if (kind == 1) {
        c->xbits = (byte) s;
        c->xbase = 1u << s;
        return;
    }
    if (kind == 2)
        first = 32, base = 35, lim = 11;
    if (s < first)
        base = s + base - first;
    else
        for (i = 0;; i++) {
            bits = i < 4 ? 1 : i < lim ? i >> 1 : i - (lim >> 1) + 1;
            if (i == s - first)
                break;
            base += 1u << bits;
        }
    c->xbits = (byte) bits;
    c->xbase = base;
}
#endif

#if UPX_ZSTD_FAST
/* code_info() of symbols 0 .. maxsym at once, each base from the last */
static void code_infos(unsigned kind, unsigned maxsym, cell_t *c) {
    u32 first = 16, base = 16, lim = 9, bits = 0, s;
    if (kind == 2)
        first = 32, base = 35, lim = 11;
    for (s = 0; s <= maxsym; s++) {
        if (kind == 1) {
            c[s].xbits = (byte) s;
            c[s].xbase = 1u << s;
            continue;
        }
        if (s < first) {
            c[s].xbits = 0;
            c[s].xbase = s + base - first;
            continue;
        }
        if (s > first)
            base += 1u << bits;
        bits = s - first < 4 ? 1 : s - first < lim ? (s - first) >> 1 : s - first - (lim >> 1) + 1;
        c[s].xbits = (byte) bits;
        c[s].xbase = base;
    }
}
#endif

/* set up the LL/OF/ML decoding table for one block */
static NOINLINE int seq_table(wrk_t *w, unsigned kind, unsigned mode, const byte **pip,
                              const byte *iend) {
    cell_t *t = kind == 0 ? w->ll : kind == 1 ? w->of : w->ml;
    unsigned maxsym = kind == 0 ? LL_MAX_SYM : kind == 1 ? OF_MAX_SYM : ML_MAX_SYM;
    unsigned log, i;
    s16 norm[64];

    if (mode == 3) { /* repeat */
        return (w->valid & (1u << kind)) ? E_OK : E_ERROR;
    }
    if (mode == 1) { /* RLE */
        if (*pip >= iend)
            return E_INPUT;
        if (**pip > maxsym)
            return E_ERROR;
        t[0].xbase = *(*pip)++;
        t[0].next = 0;
        t[0].nb = 0;
        log = 0;
    } else {
        if (mode == 0) { /* predefined */
            log = 6;
            if (kind == 0)
                maxsym = unpack_norm(norm, 0x1a5b0c0du, 0x2a0b0c4bu, 0x20u);
            else if (kind == 1)
                maxsym = unpack_norm(norm, 0x287a1b32u, 0, 0), log = 5;
            else
                maxsym = unpack_norm(norm, 0x330c0d0au, 0x3832fau, 0);
        } else { /* FSE compressed */
            u32 used;
            CHECK(fse_read_ncount(*pip, (u32) (iend - *pip), norm, &maxsym, &log,
                                  kind == 1 ? OF_MAX_LOG : LL_MAX_LOG, &used));
            *pip += used;
        }
        CHECK(fse_build(t, norm, maxsym, log));
    }
#if UPX_ZSTD_FAST
    {
        cell_t info[64];
        code_infos(kind, maxsym, info);
        for (i = 0; i < (1u << log); i++) {
            const cell_t *c = &info[t[i].xbase];
            t[i].xbase = c->xbase;
            t[i].xbits = c->xbits;
        }
    }
#else
    for (i = 0; i < (1u << log); i++)
        code_info(kind, t[i].xbase, &t[i]);
#endif
    w->log[kind] = (byte) log;
    w->valid |= (byte) (1u << kind);
    return E_OK;
}

/*************************************************************************
// Huffman tree description
**************************************************************************/

static NOINLINE int huf_read(wrk_t *w, const byte *src, u32 size, u32 *used) {
    byte wt[256];
    u32 rank[16], total = 0, rest, n = 0, i;
    unsigned hb, maxbits, lastw;

    if (size < 1)
        return E_INPUT;
    hb = src[0];
    if (hb < 128) { /* FSE compressed weights */
        cell_t t[64];
        s16 norm[16];
        unsigned maxsym = 15, log;
        u32 u, s1, s2;
        br_t b;
        if (hb == 0)
            return E_ERROR;
        if (hb + 1 > size)
            return E_INPUT;
        CHECK(fse_read_ncount(src + 1, hb, norm, &maxsym, &log, 6, &u));
        CHECK(fse_build(t, norm, maxsym, log));
        if (u >= hb)
            return E_ERROR;
        CHECK(br_init(&b, src + 1 + u, hb - u));
        s1 = br_read(&b, log);
        s2 = br_read(&b, log);
        for (;;) { /* two interleaved states, alternating */
            u32 x = s1;
            if (n >= 254)
                return E_ERROR;
            wt[n++] = (byte) t[x].xbase;
            s1 = s2;
            s2 = t[x].next + br_read(&b, t[x].nb);
            FILL(&b);
            if (b.n < 0) {
                wt[n++] = (byte) t[s1].xbase;
                break;
            }
        }
        *used = 1 + hb;
    } else { /* direct 4-bit weights */
        n = hb - 127;
        if (1 + (n + 1) / 2 > size)
            return E_INPUT;
        for (i = 0; i < n; i++)
            wt[i] = (byte) ((i & 1) ? src[1 + i / 2] & 15 : src[1 + i / 2] >> 4);
        *used = 1 + (n + 1) / 2;
    }

    for (i = 0; i < 16; i++)
        rank[i] = 0;
    for (i = 0; i < n; i++) {
        if (wt[i] > HUF_MAX_LOG)
            return E_ERROR;
        rank[wt[i]]++;
        if (wt[i])
            total += 1u << (wt[i] - 1);
    }
    if (total == 0)
        return E_ERROR;
    maxbits = highbit(total) + 1;
    if (maxbits > HUF_MAX_LOG)
        return E_ERROR;
    rest = (1u << maxbits) - total;
    if (rest & (rest - 1))
        return E_ERROR;
    lastw = highbit(rest) + 1;
    wt[n++] = (byte) lastw;
    rank[lastw]++;
    if (rank[1] < 2 || (rank[1] & 1))
        return E_ERROR;

    /* fill the table: longer codes (smaller weights) come first. It is
       always indexed by HUF_MAX_LOG bits (codes shorter than maxbits
       repeat 2^(HUF_MAX_LOG - maxbits) times more): the fast decoder then
       looks up with a constant shift */
    lastw = HUF_MAX_LOG - maxbits;
    for (i = 1, total = 0; i <= maxbits; i++) {
        u32 c = rank[i];
        rank[i] = total;
        total += c << (i - 1 + lastw);
    }
    for (i = 0; i < n; i++) {
        unsigned wi = wt[i];
        if (wi) {
            u32 len = 1u << (wi - 1 + lastw), j = rank[wi];
            u16 e = (u16) HUF_ENTRY(i, maxbits + 1 - wi);
            rank[wi] += len;
            while (len--)
                w->huf[j++] = e;
        }
    }
    w->log[3] = HUF_MAX_LOG;
    w->valid |= 8;
    return E_OK;
}

/*************************************************************************
// Huffman streams
**************************************************************************/

/* decode k symbols from one stream; the caller checks br_done().
   fast: refill ahead, 4 symbols at a time. Not for lazy decoding: in
   place, output may overwrite consumed input, and the exact decoder's
   read timing is what UPX's overlap test measures; reading at different
   times (even earlier, but then fewer bits ahead) changes what is safe. */
static NOINLINE void huf_stream(const u16 *huf, unsigned log, br_t *pb, byte *op, u32 k, int fast) {
#if UPX_ZSTD_FAST
    br_t b = *pb; /* a local copy, kept in registers */
#define HUF_BR (&b)
    /* away from the stream start a refill gives >= 32 bits, enough for
       two symbols of <= 11 bits: no zero-padding logic needed */
    u32 mask = (1u << log) - 1;
    while (fast && k >= 4 && b.p - b.s >= 8) {
        unsigned i;
        BR_FILL56(b)
        for (i = 0; i < 4; i++) { /* >= 56 bits: 4 symbols of <= 11 */
            u32 e = huf[(u32) (b.c >> (b.n - (int) log)) & mask];
            b.n -= (int) HUF_NB(e);
            op[i] = HUF_SYM(e);
        }
        op += 4;
        k -= 4;
    }
    /* lazy (in place): refill before every symbol, branchless, to >= 57
       bits: never later than the exact decoder's refills (>= 56 bits).
       The refill reloads up to 8 bytes it already holds: only while all
       of them lie at or above op, where the output has not written yet. */
    while (!fast && k && b.n >= 0 && b.p - b.s >= 8 && (uptr) b.p >= (uptr) op + 8) {
        unsigned m = (unsigned) (64 - b.n) >> 3;
        u32 e;
        b.p -= m;
        b.n += (int) (8 * m);
        b.c = le64(b.p);
        e = huf[(u32) (b.c >> (b.n - (int) log)) & mask];
        b.n -= (int) HUF_NB(e);
        *op++ = HUF_SYM(e);
        k--;
    }
#elif X86
    /* the reader in scalars, which gcc 3.4 keeps in registers (a local
       br_t stays in memory); x86 shifts a u64 by a variable inline */
    bc_t c = pb->c;
    int n = pb->n;
    const byte *p = pb->p, *const s = pb->s;
    (void) fast;
    while (k--) {
        int m;
        u32 v, e;
        while (n < BC_BITS - 8 && p > s) { /* br_fill() */
            c = (c << 8) | *--p;
            n += 8;
        }
        m = n - (int) log; /* br_look() */
        v = m >= 0 ? (u32) (c >> m) : m > -32 ? (u32) (c << -m) : 0;
        e = huf[v & ((1u << log) - 1)];
        *op++ = HUF_SYM(e);
        n -= (int) HUF_NB(e); /* br_skip() */
        if (n < -64)
            n = -64;
    }
    pb->c = c, pb->n = n, pb->p = p;
#else
    /* not x86: a local copy, field by field (gcc 3.4 copied a whole
       20-byte struct on i386 with a call to memcpy). Reading through pb
       instead is about 100 B smaller but 20% slower on Huffman literals:
       each output byte store might change *pb, so gcc reloads it. */
    br_t bl;
#define HUF_BR (&bl)
    bl.c = pb->c, bl.n = pb->n, bl.p = pb->p, bl.s = pb->s;
    (void) fast;
#endif
#if UPX_ZSTD_FAST || !X86
    while (k--) {
        u32 e;
#if UPX_ZSTD_FAST
        if (!fast) /* lazy: like the exact decoder, never a byte later */
            br_fill_bytes(HUF_BR);
        else
#endif
            br_fill(HUF_BR);
        e = huf[br_look(HUF_BR, log)];
        *op++ = HUF_SYM(e);
        br_skip(HUF_BR, HUF_NB(e));
    }
#if UPX_ZSTD_FAST
    *pb = b;
#else
    pb->c = bl.c, pb->n = bl.n, pb->p = bl.p, pb->s = bl.s;
#endif
#endif
#undef HUF_BR
}

/*************************************************************************
// literals: decoded on demand while executing sequences
**************************************************************************/

typedef struct {
    br_t b;        /* current Huffman stream */
    const byte *p; /* raw literals, or start of the next Huffman stream */
    u32 left;      /* literals not yet consumed */
    u32 sleft;     /* literals left in the current Huffman stream */
    u32 ssize[4];  /* compressed sizes of the Huffman streams */
    u32 scount[4]; /* literals in each Huffman stream */
    byte type, rle, ns, cur;
} lit_t;

static NOINLINE int lit_init(wrk_t *w, lit_t *L, const byte *src, u32 size, u32 *used) {
    u32 b0, sf, hs, regen;
    if (size < 1)
        return E_INPUT;
    b0 = src[0];
    L->type = (byte) (b0 & 3);
    sf = (b0 >> 2) & 3;
    if (L->type <= 1) { /* raw or RLE */
        hs = (sf & 1) ? 2 + (sf >> 1) : 1;
        if (hs > size)
            return E_INPUT;
        regen = rdle(src, hs) >> (hs == 1 ? 3 : 4);
        L->p = src + hs;
        L->left = regen;
        if (L->type == 0) {
            if (regen > size - hs)
                return E_INPUT;
            *used = hs + regen;
        } else {
            if (hs + 1 > size)
                return E_INPUT;
            L->rle = src[hs];
            *used = hs + 1;
        }
    } else { /* Huffman compressed or treeless */
        /* two sizes of 10, 14 or 18 bits after the 4-bit header */
        u32 bits, csize, u = 0;
        hs = sf < 2 ? 3 : sf + 2;
        bits = 4 * hs - 2;
        if (hs > size)
            return E_INPUT;
        regen = (rdle(src, hs - 1) >> 4) & ((1u << bits) - 1);
        csize = rdle(src + 1, hs - 1) >> (bits - 4);
        if (csize > size - hs)
            return E_INPUT;
        src += hs;
        if (L->type == 2)
            CHECK(huf_read(w, src, csize, &u));
        else if (!(w->valid & 8))
            return E_ERROR;
        src += u;
        csize -= u;
        L->left = regen;
        L->sleft = 0;
        L->cur = 0;
        if (sf == 0) {
            L->ns = 1;
            L->ssize[0] = csize;
            L->scount[0] = regen;
            L->p = src;
        } else {
            u32 seg = (regen + 3) >> 2, s1, s2, s3;
            if (csize < 6)
                return E_ERROR;
            s1 = le16(src), s2 = le16(src + 2), s3 = le16(src + 4);
            if (s1 + s2 + s3 > csize - 6 || 3 * seg > regen)
                return E_ERROR;
            L->ns = 4;
            L->ssize[0] = s1, L->ssize[1] = s2, L->ssize[2] = s3;
            L->ssize[3] = csize - 6 - s1 - s2 - s3;
            L->scount[0] = L->scount[1] = L->scount[2] = seg;
            L->scount[3] = regen - 3 * seg;
            L->p = src + 6;
        }
        *used = hs + u + csize;
    }
    /* RLE and Huffman literals can claim up to 2^20 - 1 and 2^18 - 1;
       they are part of the block, so at most BLOCK_MAX */
    return L->left > BLOCK_MAX ? E_ERROR : E_OK;
}

static int lit_copy(const wrk_t *w, lit_t *L, byte *op, u32 n) {
    if (n > L->left)
        return E_ERROR;
    L->left -= n;
    if (L->type == 0) {
#if UPX_ZSTD_FAST
        /* literals decoded ahead may already be where they belong (a
           block of literals only, or the last ones): copy_fwd would
           move them onto themselves a byte at a time */
        if (op != L->p)
#endif
            copy_fwd(op, L->p, n);
        L->p += n;
        return E_OK;
    }
    if (L->type == 1) {
        fill(op, L->rle, n);
        return E_OK;
    }
    while (n) {
        u32 k;
        if (L->sleft == 0) { /* next stream */
            if (L->cur >= L->ns)
                return E_ERROR;
            CHECK(br_init(&L->b, L->p, L->ssize[L->cur]));
            L->p += L->ssize[L->cur];
            L->sleft = L->scount[L->cur++];
            if (L->sleft == 0 && !br_done(&L->b))
                return E_ERROR;
            continue;
        }
        k = n < L->sleft ? n : L->sleft;
        n -= k;
        L->sleft -= k;
        huf_stream(w->huf, w->log[3], &L->b, op, k, 0);
        op += k;
        if (L->sleft == 0 && !br_done(&L->b))
            return E_ERROR;
    }
    return E_OK;
}

#if UPX_ZSTD_FAST
/* decode all Huffman literals to out[0 .. L->left-1], the four streams
   interleaved; afterwards the literals look like raw ones */
INLINE int lit_decode_all_t(const wrk_t *w, lit_t *L, byte *out) {
    const u16 *huf = w->huf;
    unsigned log = w->log[3], j;
    u32 mask = (1u << log) - 1, done = 0;
    br_t b[4];
    const byte *p = L->p;

    for (j = 0; j < L->ns; j++) {
        CHECK(br_init(&b[j], p, L->ssize[j]));
        p += L->ssize[j];
    }
    if (L->ns == 4 && b[0].n >= 0 && b[1].n >= 0 && b[2].n >= 0 && b[3].n >= 0) {
        /* Left-aligned windows: c holds the 8 bytes at q, with a marker
           bit set at the bottom, shifted left by the bits consumed; the
           count of trailing zeros is that number. A reload moves q back
           by whole bytes and needs no branch; 5 symbols of <= 11 bits
           fit (<= 7 + 55 consumed, so neither the marker nor bit 0 is
           ever looked up). The table has 2^11 entries, so the lookup is
           a constant shift. */
        u32 seg = L->scount[0], lim = L->scount[3];
        unsigned k;
        byte *o0 = out, *o1 = out + seg, *o2 = o1 + seg, *o3 = o2 + seg;
        const byte *q0, *q1, *q2, *q3;
        u64 c0, c1, c2, c3;
        (void) mask;
#define HUF_INIT(j)                                                                                \
    k = (unsigned) (b[j].n + 7) >> 3;                                                              \
    q##j = b[j].p + k - 8;                                                                         \
    c##j = (le64(q##j) | 1) << (8 * k - (unsigned) b[j].n)
#define HUF_LOAD(j)                                                                                \
    do {                                                                                           \
        unsigned z_ = ctz64(c##j);                                                                 \
        q##j -= z_ >> 3;                                                                           \
        c##j = (le64(q##j) | 1) << (z_ & 7);                                                       \
    } while (0)
#define HUF_DEC(j, i)                                                                              \
    do {                                                                                           \
        u32 e_ = huf[c##j >> (64 - HUF_MAX_LOG)];                                                  \
        c##j <<= e_ & 63; /* nbBits */                                                             \
        o##j[i] = HUF_SYM(e_);                                                                     \
    } while (0)
#define HUF_SYM4(i)                                                                                \
    HUF_DEC(0, i);                                                                                 \
    HUF_DEC(1, i);                                                                                 \
    HUF_DEC(2, i);                                                                                 \
    HUF_DEC(3, i)
#define HUF_DONE(j) b[j].p = q##j, b[j].c = le64(q##j), b[j].n = 64 - (int) ctz64(c##j)
        HUF_INIT(0);
        HUF_INIT(1);
        HUF_INIT(2);
        HUF_INIT(3);
        for (;;) {
            /* iterations that need no checks: an iteration needs 8 bytes
               above each stream start and moves q back by <= 7 */
            u32 it = (lim - done) / 5;
#define HUF_ROOM(j)                                                                                \
    if (q##j - b[j].s < 8)                                                                         \
        it = 0;                                                                                    \
    else if ((u32) (q##j - b[j].s - 8) / 7 + 1 < it)                                               \
    it = (u32) (q##j - b[j].s - 8) / 7 + 1
            HUF_ROOM(0);
            HUF_ROOM(1);
            HUF_ROOM(2);
            HUF_ROOM(3);
#undef HUF_ROOM
            if (it == 0)
                break;
            done += 5 * it;
            do {
                HUF_LOAD(0);
                HUF_LOAD(1);
                HUF_LOAD(2);
                HUF_LOAD(3);
                HUF_SYM4(0);
                HUF_SYM4(1);
                HUF_SYM4(2);
                HUF_SYM4(3);
                HUF_SYM4(4);
                o0 += 5, o1 += 5, o2 += 5, o3 += 5;
            } while (--it);
        }
        HUF_DONE(0);
        HUF_DONE(1);
        HUF_DONE(2);
        HUF_DONE(3);
#undef HUF_DEC
#undef HUF_DONE
#undef HUF_INIT
#undef HUF_LOAD
#undef HUF_SYM4
    }
    for (j = 0; j < L->ns; j++) {
        huf_stream(huf, log, &b[j], out + j * L->scount[0] + done, L->scount[j] - done, 1);
        if (!br_done(&b[j]))
            return E_ERROR;
    }
    L->type = 0;
    L->p = out;
    return E_OK;
}

/* not inlined: in decode_block it costs the sequence loop registers */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((__noinline__))
#endif
static int
lit_decode_all(const wrk_t *w, lit_t *L, byte *out) {
    return lit_decode_all_t(w, L, out);
}
#if BMI2_DISPATCH
static BMI2_TARGET int lit_decode_all_bmi2(const wrk_t *w, lit_t *L, byte *out) {
    return lit_decode_all_t(w, L, out);
}
#endif
#endif

/*************************************************************************
// compressed block
**************************************************************************/

/* maxout: upper bound of this block's output (frame content size or
   BLOCK_MAX); inplace: src lies inside dst. The fast build has one
   instance per constant bmi2 and safe (see decode_block_safe). */
#if UPX_ZSTD_FAST
INLINE int decode_block_t(int bmi2, int safe, wrk_t *w, const byte *ip, u32 size, byte *fstart,
                          byte **pop, byte *oend, u32 maxout, int inplace, const byte *src_end) {
#else
static NOINLINE int decode_block(wrk_t *w, const byte *ip, u32 size, byte *fstart, byte **pop,
                                 byte *oend, u32 maxout, int inplace, const byte *src_end) {
#endif
    const byte *iend = ip + size;
    byte *op = *pop;
    lit_t L;
    u32 used, nseq, modes;
#if UPX_ZSTD_FAST
    /* Never write at or above wlimit: the end of dst, or for in-place
       decompression the start of this block, which is still to be read.
       litend bounds over-reads of the literals. */
    byte *wlimit = oend;
    const byte *litend = src_end;
    int buffered = 0, overflow = E_ERROR;
    (void) bmi2; /* used only with BMI2_DISPATCH */
    if (inplace)
        wlimit = (uptr) ip > (uptr) op && (uptr) ip < (uptr) oend ? (byte *) (uptr) ip : op;
#else
    (void) maxout, (void) inplace, (void) src_end;
#endif

    CHECK(lit_init(w, &L, ip, size, &used));
#if UPX_ZSTD_FAST
    if (L.type >= 2) {
        /* Decode the literals into the top of the area this block will
           write: [op, op + room) holds the whole block output. Output
           can then never overtake unread literals (checked below).
           room must be a true bound: in place, the block may legitimately
           write over input it has consumed, so do not buffer there. */
        u32 room = maxout;
        int ok = 1;
        if ((u32) (wlimit - op) < room) {
            if (inplace)
                ok = 0;
            else { /* dst is the bound: overflowing it is an output overrun */
                room = (u32) (wlimit - op);
                overflow = E_OUTPUT;
            }
        }
        if (ok && L.left <= room) {
#if BMI2_DISPATCH
            if (bmi2)
                CHECK(lit_decode_all_bmi2(w, &L, op + room - L.left));
            else
#endif
                CHECK(lit_decode_all(w, &L, op + room - L.left));
            litend = op + room;
            buffered = 1;
        }
    }
#endif
    ip += used;
    if (ip >= iend)
        return E_INPUT;
    nseq = *ip++;
    if (nseq >= 128) {
        if (nseq < 255) {
            if (ip >= iend)
                return E_INPUT;
            nseq = ((nseq - 128) << 8) + *ip++;
        } else {
            if (iend - ip < 2)
                return E_INPUT;
            nseq = le16(ip) + 0x7f00;
            ip += 2;
        }
    }
    if (nseq) {
        const cell_t *tll, *tof, *tml;
        u32 sll, sof, sml, *rep = w->rep;
#if UPX_ZSTD_FAST && defined(__GNUC__) && !defined(__clang__)
        /* the repeat offsets in registers: stores to dst may alias rep[].
           gcc gains 2-4%; clang loses ~10% (register pressure) */
        u32 r0 = rep[0], r1 = rep[1], r2 = rep[2];
#define R0 r0
#define R1 r1
#define R2 r2
#else
#define R0 rep[0]
#define R1 rep[1]
#define R2 rep[2]
#endif
#if defined(__GNUC__) && !defined(__clang__)
#define REP_SEL(i) ((i) == 1 ? R1 : R2) /* gcc: faster, and a smaller stub */
#else
#define REP_SEL(i) rep[i] /* clang: faster (rep[] is current when used) */
#endif
        br_t b;

#if UPX_ZSTD_FAST
        /* x86 without BMI2: a mask needs a shift through cl, a load from
           this table is cheaper (no static data: filled per block) */
        u32 bmask[32], i_;
        /* safe: the branchless refills need 24 bytes, and once the
           output comes near the bitstream, they are not used again */
        uptr fast_br;
        if (!SEQ_BZHI)
            for (i_ = 0; i_ < 32; i_++)
                bmask[i_] = (1u << i_) - 1;
#define SEQ_MASK(k) (SEQ_BZHI ? (1u << (k)) - 1 : bmask[k])
#endif
        if (ip >= iend)
            return E_INPUT;
        modes = *ip++;
        if (modes & 3)
            return E_ERROR;
        for (used = 0; used < 3; used++) /* LL, OF, ML */
            CHECK(seq_table(w, used, (modes >> (6 - 2 * used)) & 3, &ip, iend));
        tll = w->ll, tof = w->of, tml = w->ml;

        CHECK(br_init(&b, ip, (u32) (iend - ip)));
#if UPX_ZSTD_FAST
        fast_br = (uptr) b.s + 24;
#endif
        sll = br_read(&b, w->log[0]);
        sof = br_read(&b, w->log[1]);
        sml = br_read(&b, w->log[2]);
        for (;;) {
            const cell_t *cl = tll + sll, *co = tof + sof, *cm = tml + sml;
            u32 off, ll, ml;
#if UPX_ZSTD_FAST
            if (safe ? (uptr) b.p >= fast_br : b.p - b.s >= 24) {
                /* Branchless refills: step back the whole bytes consumed
                   (<= 8) and load the 8 bytes there; afterwards 56 <= n
                   <= 63, as after br_fill. Refill again only if the extra
                   bits (<= 31 + 16 + 16) or the state bits (<= 9 + 9 + 8)
                   may not be there. At most 3 refills per sequence: >= 24
                   bytes needed. n never reaches 64, where a 0-bit read
                   (here or in br_read) would shift by 64: undefined. */
#define SEQ_FILL()                                                                                 \
    do {                                                                                           \
        unsigned m_ = (unsigned) (63 - b.n) >> 3;                                                  \
        b.p -= m_;                                                                                 \
        b.n += (int) (8 * m_);                                                                     \
        b.c = le64(b.p);                                                                           \
    } while (0)
#define SEQ_READ(k) (b.n -= (int) (k), (u32) (b.c >> b.n) & SEQ_MASK(k))
                SEQ_FILL();
                off = co->xbase + SEQ_READ(co->xbits);
                if (co->xbits + cm->xbits + cl->xbits > 56)
                    SEQ_FILL();
                ml = cm->xbase + SEQ_READ(cm->xbits);
                ll = cl->xbase + SEQ_READ(cl->xbits);
                if (--nseq) {
                    if (b.n < 26)
                        SEQ_FILL();
                    sll = cl->next + SEQ_READ(cl->nb);
                    sml = cm->next + SEQ_READ(cm->nb);
                    sof = co->next + SEQ_READ(co->nb);
                }
#undef SEQ_FILL
#undef SEQ_MASK
#undef SEQ_READ
            } else
#endif
            {
                FILL(&b);
                off = co->xbase + br_read(&b, co->xbits);
                FILL(&b);
                ml = cm->xbase + br_read(&b, cm->xbits);
                ll = cl->xbase + br_read(&b, cl->xbits);
                if (--nseq) {
                    FILL(&b);
                    sll = cl->next + br_read(&b, cl->nb);
                    sml = cm->next + br_read(&b, cm->nb);
                    sof = co->next + br_read(&b, co->nb);
                }
            }

            /* repeat offsets */
            if (off > 3) {
                off -= 3;
                R2 = R1;
                R1 = R0;
                R0 = off;
            } else {
                u32 idx = off - 1 + (ll == 0);
                if (idx == 0)
                    off = R0;
                else {
                    off = idx == 3 ? R0 - 1 : REP_SEL(idx);
                    if (idx != 1)
                        R2 = R1;
                    R1 = R0;
                    R0 = off;
                }
            }

            /* literals, then match */
#if UPX_ZSTD_FAST
            {
                /* buffered: output must stay below the unread literals */
                uptr wl = buffered ? (uptr) L.p : (uptr) wlimit;
                /* the common case, one set of checks: raw (or buffered)
                   literals, and literals and match with 16 bytes to spare
                   (this implies ml <= oend - op) */
                if (L.type == 0 && ll <= L.left && (uptr) op + ll + ml + 16 <= wl &&
                    (uptr) L.p + ll + 16 <= (uptr) litend && off - 1 < (u32) (op + ll - fstart)) {
                    copy_wild16(op, L.p, ll); /* L.p >= op + ll + 16 or disjoint */
                    L.p += ll;
                    L.left -= ll;
                    op += ll;
                    copy_match_wild(op, off, ml);
                    op += ml;
                    if (!nseq)
                        break;
                    continue;
                }
                if (L.type == 0 && ll <= L.left && (uptr) op + ll + 16 <= wl &&
                    (uptr) L.p + ll + 16 <= (uptr) litend) {
                    copy_wild16(op, L.p, ll); /* L.p >= op + ll + 16 or disjoint */
                    L.p += ll;
                    L.left -= ll;
                    op += ll;
                    ll = 0;
                }
            }
#endif
#if UPX_ZSTD_FAST
            /* In place, the output may overwrite bitstream bytes once they
               are read. The exact decoder refills byte by byte to >= 56
               bits before every read; the reads above refill later (FILL
               below 32 bits) and reload bytes already held (SEQ_FILL), so
               they could read a byte after the output overwrote it. The
               writes above stay below the block start, below the whole
               bitstream. Writes that stay 8 bytes below the next byte to
               read cannot touch a byte still to be read either: the exact
               decoder holds less than 8 bytes more, and it reads every
               later byte after these writes too. Otherwise, from here on,
               load bytes no later than the exact decoder and never reload:
               before every such sequence's writes, refill as it does. */
            if (safe && (fast_br == ~(uptr) 0 || (uptr) op + ll + ml + 8 > (uptr) b.p)) {
                fast_br = ~(uptr) 0;
                br_fill_bytes(&b);
            }
#endif
            if (ll) {
                if (ll > (u32) (oend - op))
                    return E_OUTPUT;
                CHECK(lit_copy(w, &L, op, ll));
                op += ll;
            }
            if (ml > (u32) (oend - op))
                return E_OUTPUT;
            if (off == 0 || off > (u32) (op - fstart))
                return E_LOOKBEHIND;
#if UPX_ZSTD_FAST
            if (buffered && ml > (u32) (L.p - op))
                return overflow; /* block larger than its bound */
            if ((uptr) op + ml + 16 <= (buffered ? (uptr) L.p : (uptr) wlimit)) {
                copy_match_wild(op, off, ml);
                op += ml;
            } else
#endif
            {
#if UPX_ZSTD_FAST
                if (off < 8 && ml >= 16) {
                    /* exact, near the end of the space: repeat the
                       period byte-wise up to a multiple >= 8, then copy
                       8 bytes at a time from that distance */
                    u32 d = off, i;
                    while (d < 8)
                        d += off;
                    for (i = 0; i < d; i++)
                        op[i] = (op - off)[i];
                    copy_fwd(op + d, op, ml - d);
                } else
#endif
                    copy_fwd(op, op - off, ml); /* 8 at a time if off >= 8 */
                op += ml;
            }
            if (!nseq)
                break;
        }
#if UPX_ZSTD_FAST && defined(__GNUC__) && !defined(__clang__)
        rep[0] = r0, rep[1] = r1, rep[2] = r2;
#endif
#undef R0
#undef R1
#undef R2
#undef REP_SEL
        if (!br_done(&b))
            return E_ERROR;
    } else if (ip != iend)
        return E_ERROR;

    if (L.left > (u32) (oend - op))
        return E_OUTPUT;
    used = L.left;
    CHECK(lit_copy(w, &L, op, used));
    *pop = op + used;
    return E_OK;
}

#if UPX_ZSTD_FAST
#if BMI2_DISPATCH
static int
#else
static NOINLINE int
#endif
decode_block(wrk_t *w, const byte *ip, u32 size, byte *fstart, byte **pop, byte *oend, u32 maxout,
             int inplace, const byte *src_end) {
    return decode_block_t(0, 0, w, ip, size, fstart, pop, oend, maxout, inplace, src_end);
}

/* in place, for a block whose output may reach its own input: reads the
   sequence bitstream no later than the exact decoder once the output
   comes near it. Its own instance: the checks in the sequence loop cost
   the others about 10% on Huffman-coded literals. */
static NOINLINE int decode_block_safe(wrk_t *w, const byte *ip, u32 size, byte *fstart, byte **pop,
                                      byte *oend, u32 maxout, const byte *src_end) {
    return decode_block_t(0, 1, w, ip, size, fstart, pop, oend, maxout, 1, src_end);
}
#endif

#if BMI2_DISPATCH
static BMI2_TARGET int decode_block_bmi2(wrk_t *w, const byte *ip, u32 size, byte *fstart,
                                         byte **pop, byte *oend, u32 maxout, int inplace,
                                         const byte *src_end) {
    return decode_block_t(1, 0, w, ip, size, fstart, pop, oend, maxout, inplace, src_end);
}

/* CPUID.(EAX=7,ECX=0):EBX bit 8; GPRs only, so no OS support is needed */
static int cpu_has_bmi2(void) {
    u32 a, b, c, d;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0u), "c"(0u));
    if (a < 7)
        return 0;
    __asm__ __volatile__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7u), "c"(0u));
    return (b >> 8) & 1;
}
#endif

/*************************************************************************
// XXH64 (content checksum)
**************************************************************************/

#if UPX_ZSTD_CHECKSUM
#define P1 0x9E3779B185EBCA87ull
#define P2 0xC2B2AE3D27D4EB4Full
#define P3 0x165667B19E3779F9ull
#define P4 0x85EBCA77C2B2AE63ull
#define P5 0x27D4EB2F165667C5ull

INLINE u64 rotl64(u64 x, unsigned r) { return (x << r) | (x >> (64 - r)); }
static u64 xxh_round(u64 acc, u64 in) {
    acc += in * P2;
    return rotl64(acc, 31) * P1;
}
static u64 xxh_merge(u64 h, u64 v) { return (h ^ xxh_round(0, v)) * P1 + P4; }

static u32 xxh64_low32(const byte *p, u32 len) {
    const byte *e = p + len;
    u64 h;
    if (len >= 32) {
        u64 v1 = P1 + P2, v2 = P2, v3 = 0, v4 = 0 - P1;
        do {
            v1 = xxh_round(v1, le64(p));
            v2 = xxh_round(v2, le64(p + 8));
            v3 = xxh_round(v3, le64(p + 16));
            v4 = xxh_round(v4, le64(p + 24));
            p += 32;
        } while (e - p >= 32);
        h = rotl64(v1, 1) + rotl64(v2, 7) + rotl64(v3, 12) + rotl64(v4, 18);
        h = xxh_merge(h, v1);
        h = xxh_merge(h, v2);
        h = xxh_merge(h, v3);
        h = xxh_merge(h, v4);
    } else
        h = P5;
    h += len;
    for (; e - p >= 8; p += 8)
        h = rotl64(h ^ xxh_round(0, le64(p)), 27) * P1 + P4;
    if (e - p >= 4) {
        h = rotl64(h ^ (u64) le32(p) * P1, 23) * P2 + P3;
        p += 4;
    }
    while (p < e)
        h = rotl64(h ^ *p++ * P5, 11) * P1;
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    h ^= h >> 32;
    return (u32) h;
}
#endif

/*************************************************************************
// frames
**************************************************************************/

#define MAGIC      0xFD2FB528u
#define SKIP_MAGIC 0x184D2A50u

/* parse a frame header; returns the header size in *hsize */
static int frame_header(const byte *ip, u32 avail, u32 *hsize, u64 *fcs, unsigned *flags) {
    u32 fhd, n = 5, fcs_size, did_size;
    if (avail < 5)
        return E_INPUT;
    if (le32(ip) != MAGIC)
        return E_ERROR;
    fhd = ip[4];
    if (fhd & 8) /* reserved bit */
        return E_ERROR;
    if (!(fhd & 0x20)) /* Window_Descriptor */
        n++;
    did_size = (fhd & 3) == 3 ? 4 : (fhd & 3);
    fcs_size = (fhd >> 6) ? 1u << (fhd >> 6) : (fhd >> 5) & 1;
    if (avail < n + did_size + fcs_size)
        return E_INPUT;
    if (rdle(ip + n, did_size))
        return UPX_ZSTD_E_UNSUPPORTED;
    n += did_size;
    *fcs = rdle(ip + n, fcs_size == 8 ? 4 : fcs_size);
    if (fcs_size == 8)
        *fcs |= (u64) rdle(ip + n + 4, 4) << 32;
    if (fcs_size == 2)
        *fcs += 256;
    n += fcs_size;
    *flags = (fcs_size ? 1u : 0u) | ((fhd & 4) ? 2u : 0u);
    *hsize = n;
    return E_OK;
}

static NOINLINE int decode_frame(wrk_t *w, const byte **pip, const byte *iend, byte **pop,
                                 byte *oend, int inplace) {
    const byte *ip = *pip;
    byte *fstart = *pop, *op = fstart;
    u32 hsize;
    u64 fcs;
    unsigned flags, last = 0;

    if (iend - ip < 4)
        return E_INPUT;
    if ((le32(ip) & 0xFFFFFFF0u) == SKIP_MAGIC) {
        u32 sz;
        if (iend - ip < 8)
            return E_INPUT;
        sz = le32(ip + 4);
        if (sz > (u32) (iend - ip) - 8)
            return E_INPUT;
        *pip = ip + 8 + sz;
        return E_OK;
    }
    CHECK(frame_header(ip, (u32) (iend - ip), &hsize, &fcs, &flags));
    ip += hsize;
    if ((flags & 1) && fcs > (u64) (oend - op))
        return E_OUTPUT;

    w->valid = 0;
    w->rep[0] = 1, w->rep[1] = 4, w->rep[2] = 8;
    while (!last) {
        u32 bh, type, bsize;
        if (iend - ip < 3)
            return E_INPUT;
        bh = rdle(ip, 3);
        ip += 3;
        last = bh & 1;
        type = (bh >> 1) & 3;
        bsize = bh >> 3;
        if (bsize > BLOCK_MAX || type == 3)
            return E_ERROR;
        if (type == 1) { /* RLE */
            if (ip >= iend)
                return E_INPUT;
            if (bsize > (u32) (oend - op))
                return E_OUTPUT;
            fill(op, *ip, bsize);
            op += bsize;
            ip++;
            continue;
        }
        if (bsize > (u32) (iend - ip))
            return E_INPUT;
        if (type == 0) { /* raw */
            if (bsize > (u32) (oend - op))
                return E_OUTPUT;
            copy_raw(op, ip, bsize);
            op += bsize;
        } else {
            u32 maxout = BLOCK_MAX;
            if ((flags & 1) && fcs - (u64) (op - fstart) < maxout)
                maxout = (u32) (fcs - (u64) (op - fstart));
            int r;
#if UPX_ZSTD_FAST
            if (inplace && (uptr) ip < (uptr) op + maxout + 8) {
                /* in place, this block's output may reach its input */
                r = decode_block_safe(w, ip, bsize, fstart, &op, oend, maxout, iend);
            } else {
#if BMI2_DISPATCH
                if (w->bmi2 == 2) /* cpuid only once a block needs it */
                    w->bmi2 = (byte) cpu_has_bmi2();
                if (w->bmi2)
                    r = decode_block_bmi2(w, ip, bsize, fstart, &op, oend, maxout, inplace, iend);
                else
#endif
                    r = decode_block(w, ip, bsize, fstart, &op, oend, maxout, inplace, iend);
            }
#else
            r = decode_block(w, ip, bsize, fstart, &op, oend, maxout, inplace, iend);
#endif
            if (r != E_OK) {
                *pop = op;
                return r;
            }
        }
        ip += bsize;
    }
    *pop = op;
    if ((flags & 1) && fcs != (u64) (op - fstart))
        return E_ERROR;
    if (flags & 2) {
        if (iend - ip < 4)
            return E_INPUT;
#if UPX_ZSTD_CHECKSUM
        if (le32(ip) != xxh64_low32(fstart, (u32) (op - fstart)))
            return UPX_ZSTD_E_CHECKSUM;
#endif
        ip += 4;
    }
    *pip = ip;
    return E_OK;
}

/*************************************************************************
// API
**************************************************************************/

static int decompress(const byte *src, u32 src_len, byte *dst, u32 *dst_len, wrk_t *w) {
    const byte *ip = src, *iend = src + src_len;
    byte *op = dst, *oend = dst + *dst_len;
    int r = src_len ? E_OK : E_INPUT;
    /* src overlaps dst: UPX style in-place decompression */
    int inplace = (uptr) iend > (uptr) dst && (uptr) src < (uptr) oend;
#if BMI2_DISPATCH
    w->bmi2 = 2;
#endif
    while (r == E_OK && ip < iend)
        r = decode_frame(w, &ip, iend, &op, oend, inplace);
    *dst_len = (u32) (op - dst);
    return r;
}

#if UPX_ZSTD_CONTENT_SIZE
int UPX_ZSTD_CALL upx_zstd_content_size(const unsigned char *src, unsigned src_len,
                                        unsigned *size) {
    const byte *ip = src, *iend = src + src_len;
    u64 total = 0;
    if (src_len == 0)
        return E_INPUT;
    while (ip < iend) {
        u32 hsize, avail = (u32) (iend - ip);
        u64 fcs;
        unsigned flags, last = 0;
        if (avail >= 8 && (le32(ip) & 0xFFFFFFF0u) == SKIP_MAGIC) {
            if (le32(ip + 4) > avail - 8)
                return E_INPUT;
            ip += 8 + le32(ip + 4);
            continue;
        }
        CHECK(frame_header(ip, avail, &hsize, &fcs, &flags));
        if (!(flags & 1))
            return E_ERROR;
        total += fcs;
        if (total > 0xFFFFFFFFu)
            return E_OUTPUT;
        ip += hsize;
        while (!last) {
            u32 bh, bsize;
            if (iend - ip < 3)
                return E_INPUT;
            bh = rdle(ip, 3);
            last = bh & 1;
            bsize = ((bh >> 1) & 3) == 1 ? 1 : bh >> 3;
            ip += 3;
            if (bsize > (u32) (iend - ip))
                return E_INPUT;
            ip += bsize;
        }
        if (flags & 2) {
            if (iend - ip < 4)
                return E_INPUT;
            ip += 4;
        }
    }
    *size = (unsigned) total;
    return E_OK;
}
#endif

/* This file is also #included by programs (tools, tests, the benchmark):
   do not leak the implementation's macros into them. The UPX_ZSTD_*
   configuration macros stay defined; they name this build's settings. */
#undef BC_BITS
#undef BLOCK_MAX
#undef BMI2_DISPATCH
#undef BMI2_TARGET
#undef BR_FILL56
#undef BUILTIN_MEMCPY
#undef CHECK
#undef E_ERROR
#undef E_INPUT
#undef E_LOOKBEHIND
#undef E_OK
#undef E_OUTPUT
#undef FILL
#undef HUF_ENTRY
#undef HUF_MAX_LOG
#undef HUF_NB
#undef HUF_SYM
#undef INLINE
#undef LD32
#undef LD64
#undef LL_MAX_LOG
#undef LL_MAX_SYM
#undef MAGIC
#undef ML_MAX_LOG
#undef ML_MAX_SYM
#undef NOINLINE
#undef OF_MAX_LOG
#undef OF_MAX_SYM
#undef P1
#undef P2
#undef P3
#undef P4
#undef P5
#undef SEQ_BZHI
#undef SKIP_MAGIC
#undef SMALLFN
#undef ST32
#undef ST64
#undef STW
#undef UPX_ZSTD_EXTERN_C
#undef X86

#endif /* UPX_ZSTD_INTERFACE_ONLY */

/* vim:set ts=4 sw=4 et: */
