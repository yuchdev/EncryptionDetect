# Manual runs for batch scanning

## 05.4 stdin throughput (not run in CI)

```
ENTROPY_RUN_LONG=1 ctest --test-dir build/m5 -R manual_stdin_throughput_1gib --output-on-failure
# or by hand:
head -c 1073741824 /dev/urandom | /usr/bin/time -v build/m5/entropy_calculator/entropy_calculator - -q --format json
```

Expected: verdict `encrypted`, size 1073741824, peak RSS far below 100 MiB (the input is never
buffered), throughput comparable to scanning the same bytes as a file. If RSS grows with the input,
check `scan_stdin_row` in `stdin_scan.h` first.

## 05.3 parallel speedup (not run in CI)

```
ENTROPY_RUN_LONG=1 build/m5/tests/entropy_tests --run_test=manual_parallel_speedup_1000_files --log_level=message
# optional: ENTROPY_MANUAL_FILE_KIB=256 (file size, default 256), ENTROPY_MANUAL_FILES (count, default 1000)
```

The test generates 1,000 seeded files (256 KiB each, under the build tree's temp dir, deleted afterwards), warms the page
cache, runs the CLI with `--jobs 1`, `4`, `8` three times each and prints the best time and the ratios. The spec
target is >= 3x at `--jobs 4` on a 4-core machine with a warm cache; it is a manual check, never asserted in CI. By hand:
`for j in 1 4 8; do time build/m5/entropy_calculator/entropy_calculator -f dir -q --format jsonl --jobs $j > /dev/null; done`.

Result (reviewer's re-measurement, 8 cores, warm cache, 1,000 files x 4 MiB):

| `--jobs` | time | speedup |
|----------|------|---------|
| 1 | 5.16 s | 1.00x |
| 2 | 2.53 s | 2.0x |
| 4 | 1.34 s | ~4.0x |
| 8 | 0.67 s | ~7.7x |

Peak RSS 7-14 MB; output byte-identical across `--jobs`. The 3x target is **met** for large files. With 1,000 x 256 KiB
files the run is only ~0.4 s (1.67x at `--jobs 4`, 1.44x at 8): process start, directory walk and ordered output
dominate, so that case is startup-dominated and not a fair test of the target.

## Known limits of batch scanning

* Walk-to-open TOCTOU window: the walk classifies each path (kind, size) before scanning. A file replaced by a FIFO or
  symlink after the walk, or grown after it, is not re-classified; `--max-size` is checked against the walk-time size.
  Open failures become error rows; a swapped-in FIFO can block that worker until it is written or closed.
* `BatchOutcome::rows` retains every row, so memory grows with the file count even though scanning and reordering are
  bounded. Output itself is streamed row by row in `seq` order.

## 05.3 ThreadSanitizer

```
cmake -S . -B build/m5tsan -DENTROPY_SANITIZE=thread -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build/m5tsan
TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1" ctest --test-dir build/m5tsan -L tsan --output-on-failure   # pool/order/cancel tests
TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1" ctest --test-dir build/m5tsan --output-on-failure          # whole suite
ENTROPY_RUN_LONG=1 build/m5tsan/tests/entropy_tests --run_test=manual_tsan_full_batch_run
```

`ENTROPY_SANITIZE` is `thread` or a comma list of `address,undefined` (they cannot be combined). Notes:

* On kernels with high-entropy ASLR (seen on 6.8 with GCC 11's libtsan) TSan aborts with `FATAL: ThreadSanitizer:
  unexpected memory mapping`; run under `setarch x86_64 -R` (e.g. `setarch x86_64 -R ctest ...`).
* GCC 11's TSan does not intercept `pthread_cond_clockwait` (used by `condition_variable::wait_for`) and reports a bogus
  "double lock of a mutex"; the pool and tests therefore use `wait_until` on `system_clock` (`detail::timed_wait`).
* Result of the last run: full suite 609/609 green under TSan (`halt_on_error=1`), `manual_tsan_full_batch_run` clean.
