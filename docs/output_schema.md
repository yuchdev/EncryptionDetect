# Output schema (version 1)

`entropy_calculator --format json|jsonl|csv` prints one **row** per input item (a file found by a directory
walk, a line of `--files-from`, the file given to `-f`, or the `-r` generator). Rows are in `seq` order: sorted
relative-path order for directory walks, input order for `--files-from`. The same fields appear in all three
formats. Only data goes to stdout; the banner, progress, warnings and cancel notice go to stderr.

| Format | Shape |
|--------|-------|
| `json` | **always** one array, even for a single file (`[]` for no input); one row object per line inside it; still closed (`]`) when the run is cancelled |
| `jsonl` | one row object per line, `\n` terminated, flushed per row (a crash leaves complete lines) |
| `csv` | RFC 4180: a header record, then one record per row; records end in CRLF |
| `text` | the human report per file (see the README); not covered by this schema |

Exit codes are the same for every format: 0 all rows ok or skipped, 2 at least one `error` row, 130 cancelled
(wins over 2), 1 usage error (nothing is printed to stdout).

## Fields

JSON keys and CSV columns have the same names and order. In JSON, "always" fields are present in every
object (`null` when there is no value); the two optional keys are absent unless stated. In CSV every column is
always present and `null` is an empty cell.

<!-- field-table:begin -->
| Field | Type | Presence | Meaning |
|-------|------|----------|---------|
| `schema` | integer | always | Schema version, currently `1`. |
| `seq` | integer | always | Zero-based index of the row in output order. |
| `path` | string | always | Path as given, or `<root>/<relative path>` for a walk; `-` for standard input (a file literally named `-` shows as `./-`). Bytes that are not valid UTF-8 are replaced by U+FFFD. |
| `path_b64` | string | optional | JSON: present only when `path` needed a replacement. CSV: column, empty otherwise. Standard base64 (RFC 4648, padded) of the original path bytes. |
| `status` | string | always | `ok`, `error` or `skipped`. |
| `error` | string or null | always | Message of an `error` row (path and OS message, never file content); `null` otherwise. |
| `reason` | string or null | always | Stable code of an `error` or `skipped` row (`not-found`, `unreadable`, `is-a-directory`, `dangling-symlink`, `exceeds-max-size`, `not-regular-file`, `symlink-not-followed`, `symlink-loop`, `already-visited`); `null` for `ok`. |
| `size` | integer or null | always | File size in bytes; `null` unless `status` is `ok`. |
| `entropy` | number or null | always | Shannon entropy in bits per byte (0 to 8). |
| `chi_square` | number or null | always | Chi-square statistic against the uniform byte distribution. |
| `p_value` | number or null | always | p-value of the chi-square test. |
| `mean` | number or null | always | Arithmetic mean of the byte values. |
| `serial_correlation` | number or null | always | Serial correlation coefficient. |
| `verdict` | string or null | always | `empty`, `text`, `structured`, `compressed`, `encrypted`, `random` or `unknown`. |
| `confidence` | number or null | always | Confidence of the verdict, 0 to 1. |
| `magic` | string or null | always | Name of the container format recognised from the first bytes (for example `gzip`), or `null`. |
| `min_compressed_size` | integer or null | always | Theoretical minimum compressed size in bytes. |
| `evidence` | array of strings or null | always | Reasons behind the verdict; `[]` when there are none; `null` unless `status` is `ok`. CSV: the items joined with `; ` in one quoted cell. |
| `regions` | array of objects | optional | Only with `--blocks` (json and jsonl; csv is a usage error): see below. Present for every `ok` row, empty for an empty file. |
<!-- field-table:end -->

Rules:

- Numbers use the shortest text that parses back to the identical double. `.` is always the decimal point,
  there is no thousands separator, `-0` is never written, and NaN or infinity become `null` (empty in CSV).
  Large or tiny magnitudes may use exponent form (`1e-07`).
- On `error` and `skipped` rows every numeric field, `verdict`, `magic` and `evidence` are `null` (empty in
  CSV) - never `0`. The size of a skipped file is not reported; the `reason` explains the skip.
- Rows contain metadata only; file content never appears in any field.

### `regions` (only with `--blocks`)

<!-- region-table:begin -->
| Field | Type | Meaning |
|-------|------|---------|
| `offset` | integer | Byte offset of the first block of the region. |
| `length` | integer | Bytes covered by the region. |
| `min` | number | Lowest block entropy in the region (bits per byte). |
| `mean` | number | Length-weighted mean entropy of the region. |
| `max` | number | Highest block entropy in the region. |
| `partial` | boolean | The region contains the truncated tail block. |
| `class` | string | Verdict of the region's bytes (same values as `verdict`; `unknown` below 4 KiB). |
<!-- region-table:end -->

With `--raw` every block is its own region (`min` = `mean` = `max`). `regions` is nested in its file's object,
never at the top level, and a multi-region file stays on one `jsonl` line. Without `--blocks` the key is
absent. With `--format text` the 0003 table is printed per file.

## CSV details

- Columns: `schema,seq,path,path_b64,status,error,reason,size,entropy,chi_square,p_value,mean,serial_correlation,verdict,confidence,magic,min_compressed_size,evidence`.
- A cell is quoted when it contains a comma, a double quote, CR or LF, or starts or ends with a space; a
  quote inside a quoted cell is doubled. The `evidence` cell is always quoted when it is not empty.
- Evidence items are joined with `; `; an item that itself contains `; ` cannot be told apart from two items.
  Use JSON when the list must be lossless.
- **Formula injection:** cells are written exactly as they are. A path or message that starts with `=`, `+`,
  `-` or `@` is not altered and may be executed as a formula when the file is opened in a spreadsheet.
  Import the file as text (or the column as a text column), or prefix such cells yourself.

## Examples

An `ok` row (compact, one line):

```json
{"schema":1,"seq":0,"path":"corpus/a.gz","status":"ok","error":null,"reason":null,"size":99872,"entropy":7.998,"chi_square":251.5,"p_value":0.52,"mean":127.4,"serial_correlation":0.0004,"verdict":"compressed","confidence":0.97,"magic":"gzip","min_compressed_size":99800,"evidence":["magic: gzip container","entropy 7.998 bits/byte"]}
```

An `error` row:

```json
{"schema":1,"seq":1,"path":"corpus/gone.bin","status":"error","error":"cannot read file: corpus/gone.bin (No such file or directory)","reason":"not-found","size":null,"entropy":null,"chi_square":null,"p_value":null,"mean":null,"serial_correlation":null,"verdict":null,"confidence":null,"magic":null,"min_compressed_size":null,"evidence":null}
```

A `skipped` row (`--max-size`):

```json
{"schema":1,"seq":2,"path":"corpus/huge.bin","status":"skipped","error":null,"reason":"exceeds-max-size","size":null,"entropy":null,"chi_square":null,"p_value":null,"mean":null,"serial_correlation":null,"verdict":null,"confidence":null,"magic":null,"min_compressed_size":null,"evidence":null}
```

The same `ok` row in CSV:

```csv
schema,seq,path,path_b64,status,error,reason,size,entropy,chi_square,p_value,mean,serial_correlation,verdict,confidence,magic,min_compressed_size,evidence
1,0,corpus/a.gz,,ok,,,99872,7.998,251.5,0.52,127.4,0.0004,compressed,0.97,gzip,99800,"magic: gzip container; entropy 7.998 bits/byte"
```

## Version rule

- **Additive** changes keep `"schema": 1`: a new optional field, a new `reason` code, a new `verdict` value
  documented here. Consumers must ignore unknown keys.
- A **rename**, **removal**, change of type or meaning of a field, a reordered CSV column, or a different
  array/CSV shape **bumps** the `schema` number, and the change is listed in `CHANGELOG.md`.

## History

- `--format json` before 05.2 (04.6) printed one object with `schema_version`, `source`, `size_bytes`, ...
  for a single file. It is superseded: `json` is an array of the rows above, `schema_version` became `schema`.
