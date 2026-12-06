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

## Results, 2026-12-06

Intel Xeon E3-1245 v6 @ 3.70GHz, Linux, warm page cache, default UPX level.

### Startup time (`startup.sh`)

Median of at least 60 runs. "decomp ms" = start ms minus the unpacked binary.

| binary | size | method | packed | start ms | decomp ms | MB/s |
|---|---:|---|---:|---:|---:|---:|
| cmake | 14.25 MB | nrv2e | 5.71 MB | 69.4 | 62.4 | 228 |
| | | lzma | 4.15 MB | 294.3 | 287.4 | 50 |
| | | zstd | 4.85 MB | 104.4 | 97.5 | 146 |
| python3 | 7.48 MB | nrv2e | 3.05 MB | 31.3 | 30.4 | 246 |
| | | lzma | 2.39 MB | 165.2 | 164.4 | 45 |
| | | zstd | 2.88 MB | 50.3 | 49.5 | 151 |
| git | 4.55 MB | nrv2e | 2.29 MB | 24.8 | 23.8 | 191 |
| | | lzma | 1.88 MB | 126.2 | 125.3 | 36 |
| | | zstd | 2.12 MB | 38.9 | 37.9 | 120 |
| bash | 1.54 MB | nrv2e | 0.70 MB | 13.6 | 12.8 | 120 |
| | | lzma | 0.59 MB | 46.5 | 45.8 | 34 |
| | | zstd | 0.68 MB | 19.0 | 18.2 | 85 |

- zstd starts programs about 3x faster than lzma (3.0-3.3x on the larger
  binaries) at 15-20% larger files.
- zstd is 1.4-1.6x slower than nrv2e, with 7-15% smaller files.

### Decoder throughput (`decoder.sh`)

Best of 7 runs, input compressed with `zstd -15 --no-check`.

| decoder | code size | cmake | python3 |
|---|---:|---:|---:|
| stub blob `zstd_d_cs` (`-Os`, gcc 3.4.4; in use) | 6.2 KB | 169 MB/s | 170 MB/s |
| host gcc 15 `-Os`, `UPX_ZSTD_FAST=0` | 6.7 KB | 168 MB/s | 169 MB/s |
| host gcc 15 `-O2`, `UPX_ZSTD_FAST=1` | 21.9 KB | 758 MB/s | 802 MB/s |
| system libzstd (reference) | - | 887 MB/s | 949 MB/s |
| stub blob `zstd_d_cf` (`-O2`, gcc 3.4.4) | - | crashes | crashes |

- The stub's in-process rate (about 170 MB/s) matches its end-to-end rate
  (about 150 MB/s), so startup time is dominated by the small `-Os` decoder.
- The fast build is 4.5x faster and within about 15% of libzstd. Estimated,
  not measured: packed cmake would start in about 25-30 ms, faster than nrv2e,
  for about 15 KB more stub code.
- The prebuilt fast blob `zstd_d_cf.S` segfaults during decoding (a load
  through a bad pointer). The same source built with a modern compiler works,
  so the blob's build is at fault; it must be fixed before the stub can use it.
