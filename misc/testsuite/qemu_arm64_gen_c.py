#!/usr/bin/env python3
# vim:set ts=4 sw=4 et:
#
# Generate C sources with a compressible NBYTES table that checks itself.
#   usage: qemu_arm64_gen_c.py prog OUT.c NBYTES SEED
#          qemu_arm64_gen_c.py lib  OUT.c NBYTES SEED NAME
# prog: freestanding aarch64 Linux program (raw syscalls, no libc); prints
#       "OK" and exits 7 when given one argument, exits 1 on a bad table.
# lib:  shared library source with "int NAME_check(void)", which returns 1
#       if the table is intact and the constructor has run.
# Used by qemu_arm64_zstd_test.sh.
#

import random
import sys

WORDS = [b"zstd", b"upx", b"arm64", b"decoder", b"stub", b"block", b"frame", b"huffman", b"literal"]


def table(n, seed):
    rnd = random.Random(seed)
    buf = bytearray()
    while len(buf) < n:
        r = rnd.random()
        if r < 0.6:
            buf += rnd.choice(WORDS) + b" "
        elif r < 0.9:
            buf += bytes([rnd.randrange(256)])
        else:
            buf += bytes(rnd.randrange(1, 40))
    buf = bytes(buf[:n])
    h = 2166136261
    for b in buf:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    lines = [",".join(str(b) for b in buf[i : i + 32]) + "," for i in range(0, n, 32)]
    return "static const unsigned char table[%d] = {\n%s\n};\n" % (n, "\n".join(lines)), h


CHECK = """
static int table_ok(void) {
    unsigned h = 2166136261u;
    for (unsigned long i = 0; i < sizeof(table); i++)
        h = (h ^ table[i]) * 16777619u;
    return h == 0x%08xu;
}
"""

PROG = r"""
static long sys3(long nr, long a, long b, long c) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}
__attribute__((noreturn)) static void quit(int code) {
    for (;;)
        sys3(93, code, 0, 0);
}
void cmain(long argc) {
    if (!table_ok()) {
        sys3(64, 1, (long) "BAD\n", 4);
        quit(1);
    }
    sys3(64, 1, (long) "OK\n", 3);
    quit(argc == 2 ? 7 : 0); /* exit code 7 with one argument: argv intact */
}
__asm__(".text\n.globl _start\n_start:\n  ldr x0,[sp]\n  bl cmain\n");
"""

LIB = """
static int inited;
__attribute__((constructor)) static void ctor(void) { inited = 1; }
int %s_check(void) { return inited && table_ok(); }
"""


def main():
    a = sys.argv[1:]
    if not ((len(a) == 4 and a[0] == "prog") or (len(a) == 5 and a[0] == "lib")):
        sys.exit("usage: qemu_arm64_gen_c.py prog|lib OUT.c NBYTES SEED [NAME]")
    src, h = table(int(a[2]), int(a[3]))
    src += CHECK % h
    src += PROG if a[0] == "prog" else LIB % a[4]
    with open(a[1], "w") as f:
        f.write(src)


if __name__ == "__main__":
    main()
