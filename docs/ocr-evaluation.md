# OCR screenshot retrieval evaluation

This is a check of the native Tesseract OCR/search core against 610 real PNG
screenshots on a development machine (95 MB total: dark and light windows,
terminals, code, web pages and pictures). The screenshots, their names, the
search phrases and the per-query results are private and are not in this
repository; only totals are given here.

## Procedure

- **Harness**: `tools/ocr_eval.cpp`, built with
  `cmake -DMYELIN_BUILD_OCR_EVAL=ON` (option off by default). It uses the same
  `OcrIndex`, `OcrCache`, `SearchIndex`, `ParagraphIndex` and OCR-box paths as
  the app.
- **OCR index**: cold `ocr.sqlite`, one low-priority worker limited to one core
  (`OMP_NUM_THREADS=1`, `OMP_THREAD_LIMIT=1`).
- **FTS index**: `SearchIndex::indexSource` over all 610 screenshots.
- **Semantic index**: `ParagraphIndex` over the same images using local
  Harrier-OSS-v1-0.6B Q4_K_M on the GPU (fresh semantic/sourceblock DBs).
- **Queries**: 40 real searches, 20 exact identifiers/code/error strings and
  20 vague recollection queries, over 87 distinct target screenshots, 75 of
  them dark-mode (`mean luminance < 90/255`). This set is exploratory/regression,
  not a blind holdout: it was designed after inspecting the OCR results.
  Retrieval was not tuned against it; a future holdout query set must be
  frozen before inspecting OCR.
- **Highlight structural validation**: for every returned page/paragraph the
  top-10 OCR results were checked for an exact returned-text slice and
  non-empty OCR word boxes inside the page bounds. This is a structural check;
  it does not verify pixel-perfect box placement against the screenshot.

## Results

### Indexing time

| Stage | Time |
|---|---:|
| OCR, 610 images, cold cache, one core | **128.1 s** (~210 ms/image) |
| FTS5 indexing, 610 images | **0.84 s** |
| Semantic embedding, OCR blocks, GPU | **21.2 s** |
| Cold total | **~150.2 s** |
| Warm OCR-cache total | **~21.5 s** |

535/610 screenshots produced non-empty OCR text. 75 produced no OCR text; their
audit is below.

### Per-surface retrieval (`hit@3`)

These are independent per-surface metrics: **FTS5 hit@3** and **semantic
hit@3**. They are not a merged Home result-list ordering; no merged-order
hit@3 was measured.

| Query set | FTS5 hit@3 | Semantic hit@3 |
|---|---:|---:|
| Exact identifiers/errors (20) | **20/20 (100%)** | 14/20 (70%) |
| Vague memories (20) | 1/20 (5%) | **19/20 (95%)** |
| All 40 | 21/40 | 33/40 |

- Exact identifiers that semantic search missed were still top-3 on FTS.

### Highlight structural validation

- FTS top results: **0/31 structural highlight failures** (all had non-empty
  OCR boxes within page bounds at the matched token/phrase).
- Semantic top results: **0/400 structural highlight failures** (every hit's
  page slice exactly equalled the returned paragraph text and had in-bounds OCR
  boxes).
- `showSearchHit` falls back to the longest query token present on the page when
  FTS split an identifier into several words.
- This does **not** establish pixel-level correctness of the highlight
  rectangles; no fixed sample of rendered highlights was visually inspected.

## Empty-OCR visual audit

The 75 screenshots with no OCR text are **not** implicitly text-free. By eye:

- 17 clearly visible stylized/small text misses;
- 6 UI overlay text misses (volume/clock OSD crops);
- 4 text too small for OCR at native resolution;
- 3 tiny-text/unreadable crops;
- 1 caption in a language whose data is not installed;
- 44 with no visible text (icons, photos, artwork without readable text,
  blank/sliver crops).

Since then, images without OCR text get a second pass for lettering over
pictures (`Ocr::recognizePicture`). On the same 75 screenshots (2026-12-22) it
finds text in 23. The
results above predate it. Future OCR work should address small text and
non-English language packs; no pass claims 100% screenshot text recall.

## What this does not prove

- The harness exercises the same headless OCR/FTS/embedding/box paths as the
  app; it does not simulate 60 GUI clicks, though GUI activation is covered by
  `ocr-test` and `regression-test`. Highlight checks are structural only, not
  visual pixel-fit checks. FTS and semantic scores are reported per surface;
  no merged Home ordering was measured.
- OCR quality on math-heavy scanned books is measured separately by manual/PDF
  checks; this evaluation targets screenshot/media retrieval.
- Ground truth is finite: 40 queries over 610 screenshots is a smoke/benchmark,
  not a comprehensive recall guarantee.
