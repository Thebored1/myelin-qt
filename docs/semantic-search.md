# Find the paragraph you vaguely remember

Myelin can search its PDF sources by meaning instead of exact words. **Ctrl+K
in the note pane** seeds the query from the sentence at the cursor and returns
up to **ten real paragraphs** from that note's sources, each with a two-line
preview and its page. The panel opens over the note pane. Nothing is
preselected: Up/Down (or a click) chooses a result while the PDF pane scrolls
to and spotlights the span live, and the editor caret stays where it was.
**Enter** writes an Anchor for that exact span and inserts its Markdown link
at the caret (`[“quote…”](anchor:ID)`); Enter with no result chosen does
nothing. **Escape** cancels the picker and clears the preview. The note pane
has a 480 px minimum width so the picker always fits inside it.

There is no cloud call, no chatbot, no generated summary and no reranker in
the loop: query in, up to ten source paragraphs out.

## OCR and global Home search

Scanned PDF pages and standalone images are OCR'd natively with Tesseract
(direct C++ link, no Python) by the low-priority `OcrIndex` worker; results are
cached in `ocr.sqlite` keyed by source SHA-256 + page + OCR recipe (engine
version, language-data hash, language, DPI, preprocessing/orientation).
Standalone images are always eligible (no dark/light appearance gate); dark
screenshots are auto-inverted for recognition. When an image yields no text,
`Ocr::recognizePicture` looks again for lettering laid over the picture: the
near-white and near-black pixels are cut out at three thresholds each and read
separately, and the best reading is kept only where another threshold agrees
or the score is high (`src/ocroverlay.cpp`). Mixed native/scanned PDF pages
are classified with image-coverage + native-text checks, not a 24-character
header threshold. A mixed page keeps its exact native text blocks (search,
Liquid and verified anchors resolve against native text) and adds OCR blocks
only for the raster body; duplicate OCR regions over native text are dropped.
Diagrams/tables/equations remain visual crops. OCR blocks use their own
content-addressed recipe and feed Liquid, FTS and paragraph embeddings, but
they are derived text: ordinary anchors and verified evidence always resolve
against native page text, never OCR text. See `docs/ocr-evaluation.md` for
real screenshot retrieval/indexing measurements.

The Home search field searches all imported/created media (notes, canvases,
standalone documents, attached sources, scanned PDF pages and images). FTS5
hits appear immediately; the local paragraph model adds fuzzy meaning matches
across the whole library. Activating a page hit opens the source and marks
the matching term (OCR word boxes on scanned pages/images, QtPdf selection on
native pages). OCR indexing is progressive: pages are inserted into FTS as
they finish.

## What runs

One local model, served by `llama-server` on `127.0.0.1`:

- Harrier-OSS-v1-0.6B, Q4_K_M GGUF — 396,705,600 bytes (378.33 MiB),
  embedding dimension 1024, last-token pooling, L2-normalised.
- SHA-256:
  `90d684bf550ca2c50de9191f6d18c5d8b20d89dba78257478eb746e88c66ecb3`
- Pinned in `resources/harrier-model.json`. Myelin verifies the byte size and
  the SHA-256 (cached by size + mtime, like source hashes) before starting the
  server. A mismatched file is refused, not "fixed" by editing the hash.
- The query prefix is part of the manifest and is always applied:
  `Instruct: Given a web search query, retrieve relevant passages that answer the query\nQuery: `
  Documents get no prefix (the model card warns recall drops without this).

## Where the files go

The app looks, in order, at:

1. `MYELIN_HARRIER_MODEL` (GGUF) and `MYELIN_LLAMA_SERVER` (executable)
2. `<AppDataLocation>/models/harrier-oss-v1-0.6B-Q4_K_M.gguf`
   and `<AppDataLocation>/bin/llama-server`
   (on Linux: `~/.local/share/Myelin/Myelin Notes/`)
3. `llama-server` on `PATH`
4. development fallbacks, only when `MYELIN_DEV_PATHS=1`:
   `~/work/scifact-bench/quants/...` (model), `~/work/llama.cpp/build/bin/...`
   and LM Studio backend builds under `~/.lmstudio/extensions/backends/`

A symlink is fine. On the development machine the installed symlinks point at
the benchmark copy of the model and the CUDA llama.cpp backend:

```sh
mkdir -p ~/.local/share/Myelin/"Myelin Notes"/{models,bin}
ln -s ~/work/scifact-bench/quants/harrier-oss-v1-0.6B-Q4_K_M.gguf \
      ~/.local/share/Myelin/"Myelin Notes"/models/
ln -s ~/.lmstudio/extensions/backends/llama.cpp-linux-x86_64-nvidia-cuda12-avx2-2.86.1/llama-server \
      ~/.local/share/Myelin/"Myelin Notes"/bin/
```

LM Studio's CUDA backend needs its sibling libraries and CUDA vendor folder on
`LD_LIBRARY_PATH`. Myelin adds them automatically when the resolved server
path is under `.lmstudio/extensions/backends/`. A stock system llama.cpp with
CUDA or Vulkan needs no extra setup (the CPU path also works, just slower:
about 0.7 s per paragraph instead of about 0.03 s).

The server starts with the manifest's flags:

```
--embedding --pooling last --embd-normalize 2 --ctx-size 8192
--batch-size 512 --ubatch-size 256 --n-gpu-layers 99
--threads 4 --parallel 4 --no-webui --host 127.0.0.1 --port <free port>
```

## Indexing

- PDFs are read with QtPdf. Page text is split into paragraphs at blank lines
  and sentence boundaries; each paragraph keeps page-local start/end offsets,
  the same coordinate system as anchors, so a hit can be highlighted exactly
  and pinned without a text search.
- Paragraphs are embedded in batches of 16 on a worker thread and stored in
  `semantic.sqlite` next to `search.sqlite`. Vectors are L2-normalised float32.
- The index is skipped when a source's size, mtime and the model hash are
  unchanged. Partial work is not marked complete; a crash re-indexes that file.
- A note's sources are indexed on startup, when attached, and removed with the
  source/note. The GUI never reads a PDF or runs a query embedding itself.

Ranking is a dot product over normalised vectors. For a 5,000-paragraph
library at 1024 dimensions this takes about 11 ms (debug build), covered by a
budget in `perf-bench`. Query embedding is local inference; typing is
debounced by 180 ms and a newer query supersedes an older one.

## GPU or CPU

**Settings → Paragraph model device** selects the device for the local model.
It is stored in `QSettings` (`model/device`), applies immediately, and a
running server is stopped and restarted with `--n-gpu-layers 0` (CPU) or `99`
(GPU) on the next index/search. CPU still needs the same GGUF and llama.cpp;
no CUDA is required.

Measured on this machine (RTX 2050 4 GB, LM Studio llama.cpp 2.86.1 AVX2
backend, 17-page SciFact PDF, 198 paragraphs):

| | GPU | CPU |
|---|---:|---:|
| model start + first batch | ~1.7 s | ~3.1 s |
| full paragraph index | **4.8 s** | **25.1 s** |
| one search request (query embedding + rank) | **10–12 ms** | **121–145 ms** |
| palette end to end (incl. 180 ms debounce) | ~0.2 s | ~0.3–0.35 s |

Larger libraries scale with paragraph count on both devices; ranking is the
same ~11 ms per 5,000 paragraphs, so the device difference is embedding time,
not vector search.

## Fallback and failure

If the model/runtime is missing or the hash does not match, Ctrl+K says so and
falls back to the existing FTS text search (notes and pages). Nothing crashes
and no network request leaves the machine.

## Licence

Weights and tokenizer: MIT, Copyright (c) Microsoft Corporation,
https://huggingface.co/microsoft/harrier-oss-v1-0.6b.

GGUF conversion: MIT, Copyright (c) 2025 SuperPauly,
https://huggingface.co/SuperPauly/harrier-oss-v1-0.6b-gguf.

Runtime: llama.cpp, MIT, Copyright (c) 2023-2026 The ggml authors,
https://github.com/ggml-org/llama.cpp.

Ship `LICENSE-THIRD-PARTY` with any package that includes the model or the
runtime. If you bundle LM Studio's CUDA vendor libraries, include NVIDIA's
CUDA redistributable notices too.