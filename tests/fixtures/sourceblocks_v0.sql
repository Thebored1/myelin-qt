-- Golden sourceblocks.sqlite at schema 0 (no PRAGMA user_version, no
-- `live` column): the active set was every row whose recipe version matched
-- the document's. Row 03 is a ghost of that rule: the whole-page scan crop
-- stored before OCR existed, still "active" beside the OCR text of its page.
CREATE TABLE documents(
    doc_sha TEXT PRIMARY KEY,
    page_count INTEGER NOT NULL,
    text_recipe_version INTEGER NOT NULL DEFAULT 1,
    visual_recipe_version INTEGER NOT NULL DEFAULT 1,
    ocr_recipe_version INTEGER NOT NULL DEFAULT 0,
    ocr_pending INTEGER NOT NULL DEFAULT 0);
CREATE TABLE blocks(
    block_id BLOB PRIMARY KEY,
    doc_sha TEXT NOT NULL,
    recipe TEXT NOT NULL,
    recipe_version INTEGER NOT NULL,
    page INTEGER NOT NULL,
    x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL,
    text_start INTEGER NOT NULL, text_end INTEGER NOT NULL,
    text TEXT NOT NULL,
    order_index INTEGER NOT NULL,
    kind TEXT NOT NULL,
    visual_fingerprint BLOB,
    display_spaces BLOB);
CREATE INDEX blocks_doc_page ON blocks(doc_sha, recipe, recipe_version, page);
INSERT INTO documents VALUES (X'5858585858585858585858585858585858585858585858585858585858585858', 0, 12, 7, 1, 0);
INSERT INTO blocks VALUES (X'0101010101010101010101010101010101010101010101010101010101010101',
    X'5858585858585858585858585858585858585858585858585858585858585858', 'text', 12, 0,
    10, 10, 200, 20, 0, 9, 'live text', 1, 'paragraph', NULL, NULL);
INSERT INTO blocks VALUES (X'0202020202020202020202020202020202020202020202020202020202020202',
    X'5858585858585858585858585858585858585858585858585858585858585858', 'text', 11, 0,
    10, 10, 200, 20, 0, 8, 'old text', 1, 'paragraph', NULL, NULL);
INSERT INTO blocks VALUES (X'0303030303030303030303030303030303030303030303030303030303030303',
    X'5858585858585858585858585858585858585858585858585858585858585858', 'visual', 7, 1,
    0, 0, 612, 792, -1, -1, '', 0, 'figure', NULL, NULL);
INSERT INTO blocks VALUES (X'0404040404040404040404040404040404040404040404040404040404040404',
    X'5858585858585858585858585858585858585858585858585858585858585858', 'ocr', 1, 1,
    20, 200, 250, 60, 0, 8, 'ocr para', 0, 'paragraph', NULL, NULL);
