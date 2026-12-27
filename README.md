[![CI](https://github.com/yuchdev/EncryptionDetect/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/yuchdev/EncryptionDetect/actions/workflows/ci.yml?query=branch%3Amaster)

## Calculate Shannon's entropy

* C++ application, could accept a file or distribution with provided parameters, and calculate its entropy according to Shannon's defenition
* We take a probability to meet any byte in the file, multiply to its logarithm and accumulate for all possible bytes (yeah, 0x0 to 0xFF)
* See more detailed explanation in Wiki
* In case of a file we can do estimation about format
* We support uniform and normal distribution. In case of normal distribution we could assign mean and standard deviation
* Application made with a research purpose

## Report (`-f` / `-r`)

`entropy_calculator -f file` (or `-r uniform|normal -s N`) prints one report on stdout (the banner and progress go to stderr; `-q` suppresses both; Ctrl+C exits 130 with `cancelled`; unreadable files exit 2, see below):

```
File:        sample.bin
Size:        1,048,576 bytes
Entropy:     7.999812 bits/byte
Chi-square:  248.3 (p = 0.61)
Mean:        127.49
Serial corr: 0.0004
Format:      none detected
Verdict:     Encrypted (confidence 0.97)
Evidence:    entropy within 4 sigma of 8.0 for N=1 MiB; chi-square consistent
             with uniform; no compression signature
Min compressed size: 1,048,551 bytes
```

* The file is read once; statistics, the magic signature (first 64 bytes) and the classifier verdict come from that single pass. `-r` prints `Source:` instead of `File:` and classifies with the generator hint (uniform data is `Random`, not `Encrypted`)
* `--format text|json|jsonl|csv` (default `text`): `json` is always ONE array of row objects (even for one file; changed from the 04.6 single object), `jsonl` is one object per line in input order, `csv` is RFC 4180 (CRLF) with a header row. Every row has `schema` (1), `seq`, `path`, `status` (`ok|error|skipped`), `error`, `reason` and the report fields (null on error/skipped rows); invalid UTF-8 in a path becomes U+FFFD plus `path_b64`; numbers round-trip, NaN/inf become `null`. With `--blocks`, json/jsonl nest a `regions` array in each file object; `csv` with `--blocks` and unknown formats exit 1. CSV cells starting with `=`, `+`, `-`, `@` are not altered (see the doc). stdout is pure data; banner/progress/errors go to stderr. Field table, examples and the version rule: [docs/output_schema.md](docs/output_schema.md)
* There is no `--legacy` mode: the old line-oriented output was removed in 04.6; parse `--format json` instead

## Directories and file lists (`-f dir`, `-R`, `--files-from`)

```
entropy_calculator -f dir                       # direct files of dir
entropy_calculator -R -f dir --include '*.bin' --exclude 'cache' --max-size 10m
entropy_calculator --files-from list.txt        # or '-' for stdin; one path per line
```

* One result per input item, in sorted (byte-wise, relative path) order for directories and in input order for `--files-from`. With more than one row the report is repeated with `==> path <==` separators; a single file prints exactly the plain report
* `--include/--exclude` (repeatable, need a directory): globs `*` `?` `[a-c]` `[!a]` `\x`, `**` as a whole segment; no `/` in the pattern = match the file name, otherwise the relative path; case-sensitive; exclude wins; excluded directories are not entered
* `--max-size N` (inclusive, `k/m/g`): larger files are `skipped` (reason `exceeds-max-size`). `--follow-symlinks`: symlinks are skipped by default (reason `symlink-not-followed`); with the flag, loops and already-visited directories are scanned once. Dangling links are errors. FIFOs, devices and `/proc` files are never opened (`not-regular-file`)
* Unreadable files give an `Error:` line on stderr and the scan continues. Exit codes: 0 all ok, 2 at least one item failed, 130 cancelled (wins), 1 usage error
* `--format json|jsonl|csv` work for directories and lists too (one row per item)
* `--jobs N` / `-j N` scans files in parallel (default: number of hardware threads; `0` = auto; never more than the file count or 256; a non-numeric or overflowing value is a usage error, exit 1). Each file is scanned by one worker; rows are always printed in input order, so output is byte-identical for any `--jobs`. A stdin item (`-`) is scanned first on the main thread. Ctrl-C stops all workers and prints the completed prefix (exit 130). If threads cannot be created, fewer workers are used

## Standard input (`-`)

```
cat dump | entropy_calculator -
head -c 1048576 /dev/urandom | entropy_calculator - --format json     # verdict "encrypted"
tar c dir | entropy_calculator - --blocks 64k --format jsonl
```

* `-` (an argument, not an option) reads standard input in binary mode (`O_BINARY` on Windows) and streams it through the same single pass as a file (statistics, magic of the first 64 bytes, classifier) without a temporary file and without buffering the input: memory is one 1 MiB chunk (json/jsonl `--blocks` additionally hold one block). The row path is `-`; a file really named `-` is written `./-`
* Mutually exclusive with `-f`, `-r`, `-R`, `--include`, `--exclude`, `--follow-symlinks`, `--files-from -` and a second `-` (exit 1, the message names both stdin consumers). `- --files-from list.txt` is allowed: the stdin row comes first, then the listed files
* `--blocks` works on stdin (same regions as the same bytes read as a file); with json/jsonl the stride must equal the block size because regions are classified in the one pass. `--max-size N` stops after N+1 bytes and gives a `skipped` row (`exceeds-max-size`). Empty input is an ordinary empty-stream result (exit 0); a read error is an `error` row (exit 2, no verdict from partial data); Ctrl+C exits 130
* Progress shows bytes processed (`Progress: 1,048,576 bytes`, total unknown, never a percentage) on stderr, hidden by `-q` or when stderr is not a terminal
* There is no terminal special case: with stdin attached to a terminal the tool waits for input until Ctrl+D (Ctrl+Z, Enter on Windows) or Ctrl+C. `-f /dev/stdin` and FIFOs given as files are skipped (`not-regular-file`, never opened); use `-` for pipes

## Block entropy (`--blocks`)

* `entropy_calculator -f file --blocks 4096` prints a table of regions (adjacent blocks whose entropy differs by less than the tolerance are merged); `--blocks 4096 --raw` prints every block
* `--blocks <size>`: block size in bytes; a `k`/`m` suffix (either case, powers of 1024) is accepted, e.g. `64k`. Decimals, hex, signs, zero, other suffixes (`g`, ...), trailing text and values overflowing 64 bits are rejected (exit 1)
* `--stride <size>`: distance between block starts (default: the block size; smaller than the block size gives overlapping windows)
* `--raw`: one row per block; `--tolerance <bits>`: region merge tolerance, finite and >= 0 (default 0.25); `--raw` and `--tolerance` cannot be combined
* `--blocks` requires `-f`/`--files-from` and cannot be combined with `-r` (directories and lists scan each file; `--format csv` is rejected); `--stride`, `--raw` and `--tolerance` require `--blocks`
* Output columns: offset (hex), offset (decimal), length, entropy (bits/byte; region mean), a 20-column bar (linear over 0-8 bits, `U+2588` plus eighth blocks, always UTF-8) and a `partial` marker on the truncated tail
* The table is the only thing on stdout; the banner and progress go to stderr (`-q` suppresses both); Ctrl+C exits 130 with `cancelled` and no table; unreadable files exit 1

```
Offset(hex)  Offset(dec)     Length  Entropy  Bar(0-8 bits)         Note
        0x0            0      65536   0.0000
    0x10000        65536      65536   7.9533  ███████████████████▉
    0x20000       131072      65536   4.5200  ███████████▎
```

## Explanation

* https://en.wiktionary.org/wiki/Shannon_entropy
* https://en.wikipedia.org/wiki/Normal_distribution
* https://en.wikipedia.org/wiki/Discrete_uniform_distribution
* Entropy value calculated without a leading coefficient, it means it could be a float value in range (0, 8), where 0.0 is an absolute order, 8.0 is an absolute chaos.

## Building and some specific

* Application is CMake-based and could be compiled on any platform that have CMake 3.0+ installed
* Just create build directory in the project catalog `mkdir build`, enter `cd build` it and execute `cmake ..`
* Boost required for compilation, we use console-based progress-bar to make entropy calculation look pretty, Boost Test for unit-testing etc.
* I had to provide `std::codecvt<std::uint8_t>` specialization for binary file streams. MS compiler provide one, but GCC does not (and doesn't have to as it's not a C++ Standard requirement)
* Specific installation does not required, application is portable
* Classification accuracy is measured on a small labelled corpus (`tests/corpus/`, see its `README.md` for how to add a file); `ctest` prints the confusion matrix. Regenerate the corpus with `python3 scripts/make_corpus.py` (needs `gzip`, `xz`, `bzip2`, `zstd`, `openssl`; only maintainers, tests never run it).

## Benchmark (manual, not run in CI)

* The throughput micro-benchmark is behind `ENTROPY_BUILD_BENCH` (default OFF) and links only `entropy`
* Build and run (use Release; run on an otherwise idle machine):
  `cmake -S . -B build/rel -DCMAKE_BUILD_TYPE=Release -DENTROPY_BUILD_BENCH=ON && cmake --build build/rel --target entropy_bench && build/rel/bench/entropy_bench`
* It prints `seed:` (fixed, so the pseudo-random data is repeatable), `data_fingerprint:` and exactly two throughput lines, `byte_histogram_update_MiB_per_s: N` (`ByteHistogram::update` on a 1 GiB in-memory buffer) and `file_scan_MiB_per_s: N` (`entropy::scan_file` on a 1 GiB temporary file in the system temp dir, deleted afterwards)
* Each figure is the best (fastest) of 3 timed runs; the file is written just before scanning, so it is served from the page cache (this measures the scan path, not the disk)
* Optional environment overrides: `ENTROPY_BENCH_MIB` (size, default 1024), `ENTROPY_BENCH_REPEATS` (default 3), `ENTROPY_BENCH_DATA=constant` (all bytes equal: worst case for `update`), `ENTROPY_BENCH_TMPDIR`
* Reference numbers (one machine; GCC Release, Linux, 8 threads available, single-threaded bench):
  * CPU: AMD EPYC 7402P 24-Core Processor
  * random data: `byte_histogram_update_MiB_per_s: 2055.6`, `file_scan_MiB_per_s: 1605.0` (1 GiB scan = about 0.64 s)
  * constant data (worst case): `byte_histogram_update_MiB_per_s: 1334.3`, `file_scan_MiB_per_s: 1127.6`
* Numbers vary with CPU, compiler and page-cache state; compare only runs on the same machine


## Applications

* Could be used to detect whether file was encrypted or archived (the value should be close to 8.0)
* `entropy/magic.h` (header-only) names known containers from the first 64 bytes: `entropy::detect(head, n)` returns `Magic{name, FormatCategory}` (Compressed, Executable, Image, Document, Database, Archive, EncryptedContainer) or nothing; the table is `entropy::kMagicTable`, one line per format, no `libmagic`. Signatures at offsets beyond 64 (e.g. tar `ustar` at 257) are not recognised.
* `entropy/statistics.h` (header-only) offers an `ent`-style battery in one pass: entropy, chi-square with p-value, arithmetic mean, serial correlation, optional Monte Carlo π and the printable-byte fraction (`entropy::StatisticsAccumulator`). Note: serial correlation of natural text varies widely (about −0.2 to 0.3), so it is not a text signature on its own
* `entropy/classifier.h` (header-only) turns `Statistics` plus an optional `Magic` into one `Verdict` (`DataClass` Empty/Text/Structured/Compressed/Encrypted/Random/Unknown, confidence 0..1, evidence strings): `entropy::classify(stats, magic, {SourceHint::File|Generator})`. A magic match wins over statistics; `Random` is only returned when the caller says the source is a generator. Honest limit: compressed data without a recognisable header is statistically indistinguishable from random, especially below ~4 KiB (1 KiB gzip windows are mostly reported `Encrypted`, with low confidence). `Region::data_class` is filled by `classify_regions` (regions >= 4 KiB). `to_legacy_estimation(Verdict)` maps back to the old three-way enum and is deprecated (removed one release after 04.4).
* The `Encrypted` verdict uses a sample-size-dependent threshold derived from the Miller–Madow bias of the entropy estimator (`safety_factor · 255 / (2·N·ln 2)` bits, factor 4); the old hand-tuned table is available for one release as the deprecated `ThresholdPolicy::LegacyThreshold`. Compressed data (e.g. gzip at 1 KiB) can still look random by entropy alone; see `docs/dev/threshold_manual_runs.md`
* Could be used for building correlation between data format and its entropy (dataset should be big enough)
* Could be used for estimation between distribution properties and entropy
* Application is intentionaly as simple as possible
