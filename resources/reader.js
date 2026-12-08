// Reader-side verification: the published page carries the Anchor objects,
// not rendered quotes. Each claim is checked against the bundled source bytes.
(async () => {
  const anchors = JSON.parse(document.getElementById('anchors').textContent);
  const hex = (buf) => [...new Uint8Array(buf)].map(b => b.toString(16).padStart(2, '0')).join('');
  const cache = {};
  const texts = {};
  // Same ladder as the desktop resolver, for sources whose text is the bytes.
  function ladder(a, text) {
    const page = text; // .txt/.md sources are a single page
    if (page.slice(a.start, a.end) === a.text) return 'relocated-in-place';
    const hits = [];
    for (let at = page.indexOf(a.text); at >= 0 && a.text; at = page.indexOf(a.text, at + 1)) hits.push(at);
    if (!hits.length) return 'broken';
    if (hits.length === 1) return 'relocated';
    const ctx = hits.filter(at => page.slice(0, at).endsWith(a.prefix) &&
                                  page.slice(at + a.text.length).startsWith(a.suffix));
    return ctx.length === 1 ? 'relocated' : 'ambiguous';
  }
  async function hashOf(uri) {
    if (!(uri in cache)) {
      cache[uri] = fetch(uri).then(r => r.ok ? r.arrayBuffer() : Promise.reject(r.status))
        .then(b => { texts[uri] = new TextDecoder().decode(b); return crypto.subtle.digest('SHA-256', b); })
        .then(hex).catch(() => null);
    }
    return cache[uri];
  }
  for (const el of document.querySelectorAll('.anchor')) {
    const a = anchors[Number(el.dataset.index)];
    if (!a) { el.dataset.status = 'broken'; continue; }
    el.title = `${a.source_uri} p.${a.page + 1} [${a.start}–${a.end}] v${a.source_version}\n` +
               `sha256 ${a.source_sha256}`;
    const sha = await hashOf(a.source_uri);
    if (sha === null) {
      el.dataset.status = 'unchecked';
      el.title += '\nCould not read the source here (open via a web server, or run verify.py).';
    } else if (sha === a.source_sha256) {
      el.dataset.status = 'verified';
    } else if (/\.(txt|md)$/i.test(a.source_uri)) {
      const r = ladder(a, texts[a.source_uri]);
      el.dataset.status = r === 'relocated-in-place' ? 'relocated' : r;
      el.title += '\nSource bytes changed since this claim was made.';
    } else {
      el.dataset.status = 'changed';
      el.title += '\nSource bytes differ from the ones this claim was made against. ' +
                  'Run verify.py to locate the text.';
    }
    el.addEventListener('click', () => window.open(`${a.source_uri}#page=${a.page + 1}`, '_blank'));
  }
})();
