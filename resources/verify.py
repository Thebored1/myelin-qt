#!/usr/bin/env python3
"""Run the Myelin anchor resolution ladder against the bundled sources.

Same struct, same ladder as the desktop app:
  1. hash matches and the characters at the offsets match -> verified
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
    with open(path, 'rb') as f:
        return hashlib.sha256(f.read()).hexdigest()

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

def resolve(a, pages, current_sha):
    text, page = a['text'], a['page']
    if not text:
        return 'broken', a
    hash_ok = current_sha == a['source_sha256']
    if pages is None:
        return ('verified' if hash_ok else 'unchecked'), a
    if hash_ok and page < len(pages) and pages[page][a['start']:a['end']] == text:
        return 'verified', a
    def find(p):
        t, at, out = pages[p], t_find(pages[p], text, 0), []
        while at >= 0:
            out.append((p, at)); at = t_find(t, text, at + 1)
        return out
    cands = find(page) if page < len(pages) else []
    if not cands:
        for p in range(len(pages)):
            if p != page:
                cands += find(p)
    if not cands:
        return 'broken', a
    if len(cands) > 1:
        ctx = [(p, at) for p, at in cands
               if pages[p][:at].endswith(a['prefix'])
               and pages[p][at + len(text):].startswith(a['suffix'])]
        if len(ctx) != 1:
            return 'ambiguous', a
        cands = ctx
    p, at = cands[0]
    moved = dict(a, page=p, start=at, end=at + len(text))
    if hash_ok and p == page and at == a['start']:
        return 'verified', moved
    return 'relocated', moved

def t_find(t, s, start):
    return t.find(s, start)

def main():
    anchors = json.load(open(os.path.join(HERE, 'anchors.json'), encoding='utf-8'))
    # Reader-supplied files, matched to anchors by hash.
    supplied = {}
    for arg in sys.argv[1:]:
        if os.path.isfile(arg):
            supplied[sha256(arg)] = arg
    worst = 0
    rank = {'verified': 0, 'relocated': 1, 'unchecked': 1, 'unverified': 1,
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
            status, a = resolve(a, pages_of(path), sha256(path))
            note = origin
        worst = max(worst, rank[status])
        print(f"{i:3}: {status.upper():10} p.{a['page'] + 1} [{a['start']}-{a['end']}] "
              f"{where}  {a['text'][:50]!r}\n       {note}")
    sys.exit(worst if worst >= 2 else 0)

if __name__ == '__main__':
    main()
