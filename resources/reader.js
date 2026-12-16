// Reader-side verification. The page carries the same Anchor objects the
// author's app resolved; this script checks them against files the reader can
// actually obtain, and labels each result for exactly what it proves:
//
//   matches-author     bundled copy fetched from this site matches the hash
//   matches-yours      a file the reader dropped is byte-identical to it
//   matches-published  the file fetched from arXiv itself matches it
//   differs            the published file differs from the author's copy
//   unverified         no file available here; the hash is only a claim
(() => {
  const anchors = JSON.parse(document.getElementById('anchors').textContent);
  const sources = JSON.parse(document.getElementById('sources').textContent);
  const $ = (id) => document.getElementById(id);
  const viewer = $('viewer');
  const isPhone = () => window.matchMedia('(max-width: 900px)').matches;
  let savedScroll = 0;
  const openSourceScreen = () => {
    if (!isPhone()) return;
    if (!viewer.classList.contains('open')) savedScroll = window.scrollY;
    viewer.classList.add('open');
    document.body.classList.add('source-open');
  };
  const closeSourceScreen = () => {
    if (!viewer.classList.contains('open')) return;
    viewer.classList.remove('open');
    document.body.classList.remove('source-open');
    window.scrollTo(0, savedScroll);
  };
  $('v-back').addEventListener('click', closeSourceScreen);
  window.addEventListener('keydown', e => { if (e.key === 'Escape') closeSourceScreen(); });
  window.addEventListener('resize', () => { if (!isPhone()) closeSourceScreen(); });
  const hex = (buf) => [...new Uint8Array(buf)].map(b => b.toString(16).padStart(2, '0')).join('');
  const sha256 = async (buf) => hex(await crypto.subtle.digest('SHA-256', buf));
  const online = location.protocol === 'https:' || location.protocol === 'http:';

  // Per author-hash state: { state, text, viewUrl }
  const byHash = new Map();
  const sourceOf = (a) => sources.find(s => (a.source_uri && s.bundled === a.source_uri) ||
                                            (a.source_id && s.id === a.source_id && s.kind === a.source_kind));
  const pdfUrl = (s) => s && s.kind === 'arxiv' && s.id ? `https://arxiv.org/pdf/${s.id}` : null;

  const LABEL = {
    'matches-author':    ['ok',   "Matches the author's copy (bundled with this page)."],
    'matches-yours':     ['ok',   "Your file is byte-identical to the author's copy."],
    'matches-published': ['ok',   'Matches the published paper (fetched from arXiv just now).'],
    'differs':           ['warn', "The published file differs from the author's copy. The quote may still be in it, but this page can't prove that."],
    'unverified':        ['',     "Not verified here. The hash is of the author's local copy; follow the link to read the paper."],
  };

  function setState(hash, state, viewUrl) {
    const prev = byHash.get(hash);
    // Never downgrade a proven state to a weaker one.
    if (prev && prev.state.startsWith('matches') && !state.startsWith('matches')) return;
    byHash.set(hash, { state, viewUrl: viewUrl || (prev && prev.viewUrl) });
    document.querySelectorAll('.anchor').forEach(el => {
      const a = anchors[Number(el.dataset.index)];
      if (a && a.source_sha256 === hash) el.dataset.state = state;
    });
    if (current && current.source_sha256 === hash) show(current);
  }

  // Online path: zero-click verification is only real on an http(s) page,
  // where fetch() of co-hosted (and CORS-open) sources works.
  async function verifyOnline() {
    for (const a of anchors) {
      if (!a) continue;
      if (!byHash.has(a.source_sha256)) byHash.set(a.source_sha256, { state: 'unverified' });
    }
    document.querySelectorAll('.anchor').forEach(el => {
      const a = anchors[Number(el.dataset.index)];
      el.dataset.state = a ? 'unverified' : 'unverified';
    });
    if (!online) return; // file:// pages can't fetch; the drop zone covers it
    const seen = new Set();
    for (const a of anchors) {
      if (!a || seen.has(a.source_sha256)) continue;
      seen.add(a.source_sha256);
      const s = sourceOf(a);
      try {
        if (a.source_uri) {
          const buf = await (await fetch(a.source_uri)).arrayBuffer();
          const ok = (await sha256(buf)) === a.source_sha256;
          setState(a.source_sha256, ok ? 'matches-author' : 'differs', a.source_uri);
        } else if (pdfUrl(s)) {
          const res = await fetch(pdfUrl(s));
          if (!res.ok) continue;
          const ok = (await sha256(await res.arrayBuffer())) === a.source_sha256;
          setState(a.source_sha256, ok ? 'matches-published' : 'differs', pdfUrl(s));
        }
      } catch (_) { /* CORS or network: stays unverified, honestly labelled */ }
    }
  }

  // Offline path: the reader drops their own copy; it is hashed locally.
  const drop = $('drop');
  drop.addEventListener('dragover', e => { e.preventDefault(); drop.classList.add('over'); });
  drop.addEventListener('dragleave', () => drop.classList.remove('over'));
  drop.addEventListener('drop', async e => {
    e.preventDefault();
    drop.classList.remove('over');
    for (const file of e.dataTransfer.files) {
      const hash = await sha256(await file.arrayBuffer());
      const used = anchors.filter(a => a && a.source_sha256 === hash).length;
      const li = document.createElement('li');
      li.textContent = used
        ? `${file.name}: byte-identical to the author's copy (${used} quote${used > 1 ? 's' : ''}).`
        : `${file.name}: does not match any source this note quotes (a different file or edition).`;
      $('drop-results').appendChild(li);
      if (used) setState(hash, 'matches-yours', URL.createObjectURL(file));
    }
  });

  // Viewer: embed what may be embedded, link out otherwise.
  let current = null;
  function show(a) {
    current = a;
    openSourceScreen();
    const s = sourceOf(a) || {};
    const entry = byHash.get(a.source_sha256) || { state: 'unverified' };
    const [cls, sentence] = LABEL[entry.state] || LABEL.unverified;
    const ident = s.kind === 'doi' ? `DOI ${s.id}` : s.kind === 'arxiv' ? `arXiv ${s.id}` : (s.name || 'Local file');
    $('v-name').textContent = `${ident} · p. ${a.page + 1}`;
    $('v-status').innerHTML = '';
    const span = document.createElement('span');
    span.className = cls;
    span.textContent = sentence;
    $('v-status').appendChild(span);
    $('v-status').title = `Author's copy sha256 ${a.source_sha256}`;

    const body = $('v-body');
    body.innerHTML = '';
    // The quote on its page, rendered from the bundled author's copy at
    // export, only after its characters were found at their offsets.
    if (a.crop) {
      const fig = document.createElement('figure');
      fig.className = 'crop';
      const img = document.createElement('img');
      img.src = a.crop;
      img.alt = `The quote highlighted on page ${a.page + 1} of the author's copy`;
      const cap = document.createElement('figcaption');
      cap.textContent = `Highlighted on p. ${a.page + 1} of the bundled copy.`;
      fig.append(img, cap);
      body.appendChild(fig);
    }
    const page = `#page=${a.page + 1}`;
    const embed = entry.viewUrl || a.source_uri || pdfUrl(s);
    if (embed) {
      const frame = document.createElement('iframe');
      frame.src = embed + page;
      frame.title = ident;
      body.appendChild(frame);
    } else {
      const p = document.createElement('div');
      p.className = 'placeholder';
      p.innerHTML = 'This paper is not redistributable, so it is not shown here. ' +
                    "The quote's hash is of the author's local copy.<br>";
      if (s.url) {
        const link = document.createElement('a');
        link.className = 'button';
        link.href = s.url;
        link.target = '_blank';
        link.rel = 'noopener';
        link.textContent = `Open ${ident} in a new tab ↗ (leaves this page)`;
        p.appendChild(link);
      }
      body.appendChild(p);
    }
  }

  document.querySelectorAll('.anchor').forEach(el => {
    const a = anchors[Number(el.dataset.index)];
    if (!a) { el.dataset.state = 'unverified'; return; }
    el.title = `p. ${a.page + 1} · click to view the source`;
    const open = () => show(a);
    el.addEventListener('click', open);
    el.addEventListener('keydown', e => { if (e.key === 'Enter') open(); });
  });

  verifyOnline();
})();
