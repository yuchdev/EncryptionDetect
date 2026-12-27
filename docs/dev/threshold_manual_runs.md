# Manual and long threshold runs (story 04.1)

The default ctest run uses seeded `mt19937` buffers (100 trials at 1 KiB and 1 MiB). The runs
below cover the spec's full-size criteria and are not part of the default run.

## 64 MiB random trials (about 10 s for 3 trials; about 10 min for 100)

```
ENTROPY_RUN_LONG=1 ctest --test-dir build -L long --output-on-failure
```

## `manual_random_1gib_100_trials` (about 1–2 h)

Count how many of 100 one-GiB OS-random samples are classified `Encrypted` (criterion: >= 99):

```
for i in $(seq 100); do
  head -c 1G /dev/urandom > sample.bin
  ./build/entropy_calculator/entropy_calculator -f sample.bin
done | grep -c "Encrypted"
```

(Check the verdict line your build prints; the `Information entropy estimation` line contains the class.)

## `manual_gzip_1gib` (>= 10 trials with distinct seeds)

"Gzip of English text of N bytes" means compressed size N, so 1 GiB needs about 3 GiB of text:

```
python3 scripts/make_english_gzip_fixture.py --text-bytes 3221225472 --seed <S> --out gzip1g.gz
./build/entropy_calculator/entropy_calculator -f gzip1g.gz
```

Record the `Encrypted` count (criterion: at most 1 per 100, pro rata). Measured expectation: gzip
text has a gap of about 3e-3 bits from 8.0 at 1 MiB (threshold 7e-4), so it is not `Encrypted`.

## Regenerating the gzip fixture

`python3 scripts/make_english_gzip_fixture.py` rewrites `tests/fixtures/gzip/english.txt.gz`
(`gzip -9 -n`, seed 20261120, about 1.7 MiB). The file is committed; tests never run the script.
