# zstd vs lzma decompression benchmarks (amd64-linux.elf)

Two benchmarks for the `--zstd` method:

| script | measures |
|---|---|
| `startup.sh [binary...]` | Startup time of packed executables (`<binary> --version`) for none, `--nrv2e`, `--lzma` and `--zstd`, using hyperfine. The difference to "none" is the decompression cost users see. |
| `decoder.sh [binary...]` | In-process throughput of the zstd decoder: the prebuilt stub blobs `src/stub/src/arch/amd64/zstd_d_c{s,f}.S`, the same C source built with the host compiler, and the system libzstd as a reference. |

Requirements: a built `build/release/upx` (or set `UPX=`), `hyperfine`,
`python3`, `cc`, the `zstd` command line tool and `libzstd-dev`.

```sh
make
misc/benchmark/zstd/startup.sh             # default: cmake python3 git bash xz
misc/benchmark/zstd/decoder.sh             # default: cmake python3
```

## Results

Intel Xeon E3-1245 v6 @ 3.70GHz, Linux, warm page cache, default UPX level.

The amd64-linux.elf stub has two zstd decoders, built from
`src/stub/src/c/zstd_d_c.c` with the stub compiler (gcc 3.4.4):

| blob | build | code | used for |
|---|---|---:|---|
| `zstd_d_cs.S` (`ZSTD_DEC10`) | `-Os`, `UPX_ZSTD_FAST=0` | 6.2 KB | files up to 512 KiB, or `--small` |
| `zstd_d_cf.S` (`ZSTD_DEC20`) | `-O2`, `UPX_ZSTD_FAST=1` | 20.9 KB | larger files |

The fast decoder adds about 5.7 KB to a packed file (after the stub itself is
compressed), which is why small files keep the small one: with the fast
decoder, 16 KB programs and small shared libraries no longer compress.

arm64-linux.elf uses the same source and the same size rule, built with
the arm64 stub compiler (gcc 4.9.2): 6.2 KB small and 16.9 KB fast
(`src/stub/src/arch/arm64/v8/zstd_d_c{s,f}.S`). It has not been
benchmarked; all numbers here are amd64. For correctness tests under
qemu see `misc/testsuite/qemu_arm64_zstd_test.sh` and README.SRC.
arm64-win64.pe links the same two decoders.

### Startup time (`startup.sh`), fast decoder for files over 512 KiB

Median of at least 60 runs. "decomp ms" = start ms minus the unpacked binary.

| binary | size | method | packed | start ms | decomp ms | MB/s |
|---|---:|---|---:|---:|---:|---:|
| cmake | 14.25 MB | nrv2e | 5.71 MB | 69.3 | 62.4 | 228 |
| | | lzma | 4.15 MB | 294.7 | 287.8 | 50 |
| | | zstd | 4.85 MB | **42.0** | 35.1 | 406 |
| python3 | 7.48 MB | nrv2e | 3.05 MB | 31.2 | 30.4 | 246 |
| | | lzma | 2.39 MB | 165.0 | 164.2 | 46 |
| | | zstd | 2.88 MB | **17.4** | 16.6 | 452 |
| git | 4.55 MB | nrv2e | 2.29 MB | 24.7 | 23.8 | 191 |
| | | lzma | 1.88 MB | 125.8 | 124.9 | 36 |
| | | zstd | 2.13 MB | **13.5** | 12.6 | 361 |
| bash | 1.54 MB | nrv2e | 0.70 MB | 13.6 | 12.9 | 120 |
| | | lzma | 0.59 MB | 46.5 | 45.8 | 34 |
| | | zstd | 0.68 MB | **10.6** | 9.9 | 155 |
| xz | 0.10 MB | nrv2e | 0.04 MB | 1.5 | 0.8 | 123 |
| | | lzma | 0.04 MB | 3.7 | 3.0 | 34 |
| | | zstd (small) | 0.05 MB | 2.0 | 1.3 | 76 |

- For files over 512 KiB zstd starts programs 4.4-9.5x faster than lzma
  and 1.3-1.8x faster than nrv2e, with files 3-15% smaller than nrv2e
  and 13-21% larger than lzma.

### Decoder throughput (`decoder.sh`)

Best of 7 runs, input compressed with `zstd -15 --no-check`.

| decoder | code size | cmake | python3 |
|---|---:|---:|---:|
| stub blob `zstd_d_cs` (`-Os`, small) | 6.2 KB | 169 MB/s | 170 MB/s |
| stub blob `zstd_d_cf` (`-O2`, fast) | 20.9 KB | 574 MB/s | 591 MB/s |
| host gcc 15 `-Os`, `UPX_ZSTD_FAST=0` | 6.7 KB | 168 MB/s | 169 MB/s |
| host gcc 15 `-O2`, `UPX_ZSTD_FAST=1` | 21.9 KB | 758 MB/s | 802 MB/s |
| system libzstd (reference) | - | 887 MB/s | 949 MB/s |

- The fast stub blob is 3.4x faster than the small one. gcc 15 makes the
  same source another 1.35x faster, but the stubs are built with gcc 3.4.4.

### Method choice with `--brute`

`--brute` and `--all-methods` also try zstd and keep the smallest file,
counting the stub with its decompressor. Same host, packed sizes in bytes:

| binary | size | `--best --nrv2e` | `--best --lzma` | `--best --zstd` | `--brute` | `--brute --no-lzma` |
|---|---:|---:|---:|---:|---|---|
| true | 35 KB | **14728** | 14888 | 25784 | nrv2e | nrv2e |
| gzip | 98 KB | 56340 | **52052** | 57400 | lzma | nrv2e |
| bash | 1.5 MB | 699032 | **588044** | 630932 | lzma | zstd |
| git | 4.6 MB | 2244528 | **1875392** | 1975588 | lzma | zstd |
| python3.14 | 7.5 MB | 2981516 | **2392816** | 2583828 | lzma | zstd |

Each `--brute` result equals the smallest single-method size, so LZMA wins
plain `--brute`; `--brute --no-lzma` chooses zstd for larger files, where
its smaller data outweighs the larger decoder. Before zstd was added,
`--brute` compared only the compressed data and picked lzma for `true`
(14888 bytes).

### History

Before 2026-12-06 (commit "stub: use the fast zstd decoder") the stub
used only `zstd_d_cs`, and zstd started programs 1.4-1.6x slower than nrv2e
(cmake 104.4 ms, python3 50.3 ms, git 38.9 ms, bash 19.0 ms). The prebuilt
`zstd_d_cf.S` crashed: gcc 3.4.4 compiles `__builtin_ctzll` into a call of
the libgcc helper `__ctzdi2`, which a raw stub blob cannot link. Upstream
commit c2a612c made `zstd_d_c.c` use `bsf` for gcc < 4 on x86-64, and the
blob build in `src/stub/src/arch/amd64/Makefile.extra` now fails if an
object has relocations.
