/* zstd_small.c -- small test program for "upx --zstd" (linux/amd64)

   Well under 512 KiB, so "upx --zstd" links the small zstd decoder
   (ZSTD_DEC10), just as with "--zstd --small".

   Freestanding: no C library, raw Linux syscalls, own _start. A static
   C library alone can exceed 512 KiB (glibc -static: ~800 KB stripped;
   zig's musl with debug info: ~900 KB), so with one the size, and with
   it the decoder this test checks, would depend on the toolchain.
   Build with -ffreestanding -fno-stack-protector, link with -nostdlib
   -static (see CMakeLists.txt).

   The table is compressible but not trivial; the program checks every
   entry, so a decompression error makes the packed program fail.
 */

#if !(defined(__linux__) && defined(__x86_64__))
#error "zstd_small.c: linux/amd64 only"
#endif

#define F(i)    (3u * (unsigned) (i) + ((unsigned) (i) >> 5))
#define X4(i)   F(i), F((i) + 1), F((i) + 2), F((i) + 3)
#define X16(i)  X4(i), X4((i) + 4), X4((i) + 8), X4((i) + 12)
#define X64(i)  X16(i), X16((i) + 16), X16((i) + 32), X16((i) + 48)
#define X256(i) X64(i), X64((i) + 64), X64((i) + 128), X64((i) + 192)
#define X1K(i)  X256(i), X256((i) + 256), X256((i) + 512), X256((i) + 768)
#define X4K(i)  X1K(i), X1K((i) + 1024), X1K((i) + 2048), X1K((i) + 3072)
#define X16K(i) X4K(i), X4K((i) + 4096), X4K((i) + 8192), X4K((i) + 12288)

static const unsigned table[] = {X16K(0)}; /* 64 KiB */

static void write_str(const char *s) {
    unsigned long n = 0;
    long r;
    while (s[n])
        n++;
    /* write(1, s, n) */
    __asm__ volatile("syscall"
                     : "=a"(r)
                     : "0"(1L), "D"(1L), "S"(s), "d"(n)
                     : "rcx", "r11", "memory");
    (void) r;
}

int zstd_small_main(void); /* called by _start below */
int zstd_small_main(void) {
    unsigned i, n = (unsigned) (sizeof(table) / sizeof(table[0]));
    for (i = 0; i < n; i++) {
        if (table[i] != F(i)) {
            write_str("zstd_small: BAD table\n");
            return 1;
        }
    }
    write_str("zstd_small: OK\n");
    return 0;
}

/* _start: align the stack, call zstd_small_main(), exit_group(result) */
__asm__(".text\n"
        ".globl _start\n"
        ".type _start,@function\n"
        "_start:\n"
        "    xorl %ebp,%ebp\n"
        "    andq $-16,%rsp\n"
        "    call zstd_small_main\n"
        "    movl %eax,%edi\n"
        "    movl $231,%eax\n"
        "    syscall\n"
        "    hlt\n");
