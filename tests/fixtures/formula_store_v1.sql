-- formula.sqlite as schema 1 wrote it (golden fixture for the 1 -> 2 step).
CREATE TABLE pages (doc_sha BLOB NOT NULL, page INTEGER NOT NULL, recipe TEXT NOT NULL, count INTEGER NOT NULL, PRIMARY KEY (doc_sha, page, recipe));
CREATE TABLE formulas (doc_sha BLOB NOT NULL, page INTEGER NOT NULL, recipe TEXT NOT NULL, idx INTEGER NOT NULL, kind TEXT NOT NULL,
    x REAL NOT NULL, y REAL NOT NULL, w REAL NOT NULL, h REAL NOT NULL, latex_a TEXT NOT NULL, latex_b TEXT NOT NULL,
    prob_a REAL NOT NULL, prob_b REAL NOT NULL, min_a REAL NOT NULL, min_b REAL NOT NULL, match_a REAL NOT NULL, match_b REAL NOT NULL,
    PRIMARY KEY (doc_sha, page, recipe, idx));
INSERT INTO pages VALUES (x'6161616161616161616161616161616161616161616161616161616161616161', 4, 'r1', 1);
INSERT INTO formulas VALUES (x'6161616161616161616161616161616161616161616161616161616161616161', 4, 'r1', 0, 'display', 1, 2, 3, 4, 'x = 1', 'x = l', 0.9, 0.8, 0.7, 0.6, 0.5, 0.4);
PRAGMA user_version = 1;
