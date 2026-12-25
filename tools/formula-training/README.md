# Formula readers: how they are built

The app reads scanned formulas with two small readers (30 M and 29 M weights).
Both start from Pix2Text MFR (MIT) and are trained further on formulas drawn in
the type of mid-century textbooks and worn like a scan, plus agreed or
hand-checked crops of a real book. Everything runs locally.

Working folder: `$FORMULA_LAB` (default `~/formula-lab`). Needs PyTorch with a
GPU (4 GB is enough), transformers, onnx, onnxruntime, Pillow, `pdftoppm`,
fonttools and `tex/tectonic` (the Tectonic TeX engine) in the working folder.

| File | Does |
|---|---|
| `fonts.py` | bold sans fonts for vectors, incl. Futura's straight **j** |
| `gen.py` | formula text aimed at the weak spots of old print, with its label |
| `pub.py` | public formulas (im2latex-100k, CC0) in the same spelling |
| `render.py`, `make.py` | draw them with TeX and wear them like a scan |
| `port.py` | original ONNX weights -> PyTorch, checked to be identical |
| `train.py` | training |
| `export.py`, `half.py` | back into the original ONNX graphs, 16-bit weights, checked |
| `dump.cpp`, `read_crops.py` | the app's own crops of a PDF; read them |
| `views.py`, `policy.py` | altered views; ways of combining both readers |
| `e2e.cpp`, `e2e_score.py` | the app's whole pipeline on chosen scans, scored |
| `canon.py`, `score.py`, `sheet.py` | compare readings, score, sheets for checking by eye |

Keep the scored pages out of training: `split.json` lists them.
