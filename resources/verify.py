#!/usr/bin/env python3
"""Run the Myelin anchor resolution ladder against the bundled sources.

Same struct, same ladder as the desktop app. A position is never trusted
on its own: every rung checks the quote's characters.
  0. hash matches and the block span (block row + intra-block offsets)
     holds the quote -> verified
  1. hash matches and the characters at the page offsets match -> verified
  2. hash differs, exact text found once (or once in context) -> relocated
  3. several matches, no disambiguating context -> ambiguous
  4. text absent -> broken
Never fuzzy. PDF text uses pdfium (pip install pypdfium2), the engine the
desktop app uses, so page-local offsets line up.

Papers that may not be redistributed are linked (DOI / arXiv), not bundled.
For those, pass your own copy:   python3 verify.py paper.pdf other.pdf
A match proves your file is byte-identical to the copy the author used.
Without a file, the most this can say is what the author published.
"""
import hashlib, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))

def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b''):
            h.update(chunk)
    return h.hexdigest()

def pages_of(path):
    if path.lower().endswith('.pdf'):
        try:
            import pypdfium2 as pdfium
        except ImportError:
            return None
        doc = pdfium.PdfDocument(path)
        out = []
        for i in range(len(doc)):
            tp = doc[i].get_textpage()
            out.append(tp.get_text_range())
        return out
    if path.lower().endswith(('.txt', '.md')):
        with open(path, encoding='utf-8', errors='replace') as f:
            return [f.read()]
    return None  # HTML/EPUB text depends on the desktop renderer

# Characters PDF text engines disagree on (pdfium builds differ: QtPdf's
# own, pypdfium2's): soft-hyphen markers and control codes. Dropped only for
# the tolerant search, never for the exact rungs.
_NOISE = {'\ufffe', '\x01', '\x02', '\x03'}

def _norm(t):
    keep = [i for i, ch in enumerate(t) if ch not in _NOISE]
    return ''.join(t[i] for i in keep), keep

def resolve(a, pages, current_sha):
    """Returns (status, anchor, how). Every rung checks the quote itself."""
    text, page = a['text'], a['page']
    if not text:
        return 'broken', a, 'empty quote'
    hash_ok = current_sha == a['source_sha256']
    if pages is None:
        # No text engine: an identical file is not a checked quote.
        return ('identical' if hash_ok else 'unchecked'), a, 'quote not checked'
    block = a.get('block')
    if hash_ok and block and block['page'] < len(pages):
        at = block['text_start'] + a['block_start']
        if pages[block['page']][at:block['text_start'] + a['block_end']] == text:
            return 'verified', dict(a, page=block['page'], start=at, end=at + len(text)), 'block'
    if hash_ok and page < len(pages) and pages[page][a['start']:a['end']] == text:
        return 'verified', a, 'offsets'

    def find(t, s):
        out, at = [], t.find(s)
        while at >= 0:
            out.append(at); at = t.find(s, at + 1)
        return out

    def locate(normalized):
        """Candidates as (page, start, end) in raw page coordinates."""
        q = _norm(text)[0] if normalized else text
        if not q:
            return []
        order = ([page] if page < len(pages) else []) + [p for p in range(len(pages)) if p != page]
        for p in order:  # the anchor's own page first
            t, keep = _norm(pages[p]) if normalized else (pages[p], None)
            hits = []
            for at in find(t, q):
                if keep is None:
                    hits.append((p, at, at + len(q)))
                else:
                    hits.append((p, keep[at], keep[at + len(q) - 1] + 1))
            if hits:
                return hits
        return []

    for normalized in (False, True):
        cands = locate(normalized)
        if not cands:
            continue
        if len(cands) > 1:
            ctx = [c for c in cands
                   if pages[c[0]][:c[1]].endswith(a['prefix'])
                   and pages[c[0]][c[2]:].startswith(a['suffix'])]
            if len(ctx) != 1:
                return 'ambiguous', a, f'{len(cands)} matches'
            cands = ctx
        p, s0, e0 = cands[0]
        moved = dict(a, page=p, start=s0, end=e0)
        how = 'text engine differs' if normalized else (
            'offsets shifted by the text engine' if (p == page and s0 != a['start']) else 'search')
        if hash_ok and p == page:
            # Identical file and the quote is on its page: the offset
            # difference is the text engine's, not the document's.
            return 'verified', moved, how
        return 'relocated', moved, how
    return 'broken', a, 'quote not found'

def main():
    anchors = json.load(open(os.path.join(HERE, 'anchors.json'), encoding='utf-8'))
    # Reader-supplied files, matched to anchors by hash.
    supplied = {}
    for arg in sys.argv[1:]:
        if os.path.isfile(arg):
            supplied[sha256(arg)] = arg
    worst = 0
    rank = {'verified': 0, 'relocated': 1, 'identical': 1, 'unchecked': 1, 'unverified': 1,
            'ambiguous': 2, 'broken': 3}
    for i, a in enumerate(anchors, 1):
        if a is None:
            continue  # removed from the note
        where = {'doi': f"DOI {a.get('source_id')}", 'arxiv': f"arXiv {a.get('source_id')}"}.get(
            a.get('source_kind'), 'local file')
        path = None
        if a.get('source_uri') and os.path.isfile(os.path.join(HERE, a['source_uri'])):
            path, origin = os.path.join(HERE, a['source_uri']), "bundled author's copy"
        elif a['source_sha256'] in supplied:
            path, origin = supplied[a['source_sha256']], "your file, identical to the author's copy"
        if path is None:
            status, note = 'unverified', (f"no file here; hash is of the author's copy. "
                                          f"Get {where} and pass it as an argument")
        else:
            status, a, how = resolve(a, pages_of(path), sha256(path))
            note = f"{origin}; {how}"
            if status == 'identical':
                note += " (pip install pypdfium2)"
        worst = max(worst, rank[status])
        print(f"{a.get('id', i):>6}: {status.upper():10} p.{a['page'] + 1} [{a['start']}-{a['end']}] "
              f"{where}  {a['text'][:50]!r}\n       {note}")
    sys.exit(worst if worst >= 2 else 0)

if __name__ == '__main__':
    main()
