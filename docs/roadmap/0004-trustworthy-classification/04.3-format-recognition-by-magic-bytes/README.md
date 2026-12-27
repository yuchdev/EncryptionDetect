# 04.3 — Format recognition by magic bytes

**Milestone:** [/docs/roadmap/0004-trustworthy-classification/plan.md](/docs/roadmap/0004-trustworthy-classification/plan.md)
**Status:** Done (ctest 279/279 incl. 23 new; ASan+UBSan 279/279) — see status.md, section 04.3

As an analyst I want known containers named (gzip, zip, xz, bzip2,
zstd, 7z, PNG, JPEG, PDF, ELF, PE, Mach-O, SQLite, …) so that high entropy
with a recognised compression header is reported as "compressed: gzip" and
not "encrypted".

## Tasks

| # | Task | Spec |
|---|------|------|
| 01 | Format recognition by magic bytes | [`01-format-recognition-by-magic-bytes.md`](/docs/roadmap/0004-trustworthy-classification/04.3-format-recognition-by-magic-bytes/01-format-recognition-by-magic-bytes.md) |
