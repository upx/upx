/* bench_decoder.c -- throughput of zstd decoders used or usable by UPX stubs

   Decodes one zstd file (a single frame, as produced by "zstd --no-check")
   with each decoder linked in and prints the best of 7 runs.

   The decoders are provided by decoder.sh:
     dec_a, dec_b: two builds of src/stub/src/c/zstd_d_c.c
                   (prebuilt stub blobs, or compiled from source)
     libzstd:      the system library, as a reference

   usage: bench_decoder FILE.zst UNCOMPRESSED_SIZE [INDEX]
   With INDEX only that decoder runs, so a crash in one does not hide the others.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <zstd.h>

#ifndef NAME_A
#define NAME_A "dec_a"
#endif
#ifndef NAME_B
#define NAME_B "dec_b"
#endif

typedef int (*dec_t)(const unsigned char *, unsigned, unsigned char *, unsigned *);
int dec_a(const unsigned char *, unsigned, unsigned char *, unsigned *);
int dec_b(const unsigned char *, unsigned, unsigned char *, unsigned *);

static int dec_lib(const unsigned char *s, unsigned sl, unsigned char *d, unsigned *dl) {
    size_t r = ZSTD_decompress(d, *dl, s, sl);
    if (ZSTD_isError(r))
        return -1;
    *dl = (unsigned) r;
    return 0;
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s FILE.zst UNCOMPRESSED_SIZE [INDEX]\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    unsigned char *src = malloc(n);
    if (fread(src, 1, n, f) != (size_t) n)
        return 1;
    fclose(f);
    unsigned ulen = (unsigned) atol(argv[2]);
    unsigned char *dst = malloc(ulen);

    static const struct {
        const char *name;
        dec_t fn;
    } v[] = {{NAME_A, dec_a}, {NAME_B, dec_b}, {"libzstd (system)", dec_lib}};
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int i = 0; i < 3; i++) {
        if (argc > 3 && atoi(argv[3]) != i)
            continue;
        double best = 1e9;
        for (int k = 0; k < 7; k++) {
            unsigned dl = ulen;
            double t = now();
            int r = v[i].fn(src, (unsigned) n, dst, &dl);
            t = now() - t;
            if (r != 0 || dl != ulen) {
                printf("%-34s error %d, length %u\n", v[i].name, r, dl);
                best = 0;
                break;
            }
            if (t < best)
                best = t;
        }
        if (best > 0)
            printf("%-34s %7.1f ms  %6.0f MB/s\n", v[i].name, best * 1e3, ulen / best / 1e6);
    }
    return 0;
}
