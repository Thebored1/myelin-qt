// Behavioral check of the exported reader's real text: the painted prose must
// also exist as DOM text with the same lines, in reading order, reachable by
// find in page and keyboard, and stage previews must paint their own canvas.
const fs = require('fs');
const vm = require('vm');
const [scriptPath, htmlPath] = process.argv.slice(2);

const failures = [];
const check = (ok, what) => { if (!ok) failures.push(what); };

const work = {
  title: 'Text layer',
  objects: [
    // Paint order deliberately differs from reading order.
    { id: 'second', kind: 'text', x: 600, y: 300, w: 200, h: 80, font_size: 16, text: 'second view prose' },
    { id: 'outside', kind: 'label', x: 40, y: 2000, w: 300, h: 30, font_size: 16, text: 'after the route' },
    { id: 'first', kind: 'text', x: 40, y: 300, w: 120, h: 200, font_size: 16, callout: 2,
      text: 'wrapped prose keeps  its words\ntyped break\n\nlast' },
    { id: 'heading', kind: 'text', x: 40, y: 20, w: 900, h: 40, font_size: 30, text: 'Heading' },
    { id: 'long', kind: 'text', x: 40, y: 2100, w: 60, h: 60, font_size: 16, align: 1,
      text: 'a unbreakablyverylongword b' },
    { id: 'gone', kind: 'text', x: 40, y: 2300, w: 200, h: 40, opacity: 0, text: 'invisible' },
    { id: 'chart', kind: 'visual', visual_kind: 'timeline', x: 40, y: 2400, w: 400, h: 200,
      visual_display: { items: [
        { type: 'label', x: 50, y: 2410, w: 100, h: 20, size: 10, text: 'chart label' }] } },
    { id: 'src', kind: 'source', source_path: 'sources/a.pdf', page: 2, x: 600, y: 420, w: 200, h: 100 },
  ],
  links: [], groups: [{ id: 'g', name: 'g', objects: ['first'], links: [] }],
  views: [
    { id: 'v1', name: 'One', fit: 'frame', frame: [0, 200, 500, 400], targets: ['first'] },
    { id: 'v2', name: 'Two', fit: 'frame', frame: [500, 200, 500, 400], targets: ['second', 'src'] },
  ],
};
const data = {
  work, stages: [],
  alternatives: [{ id: 'alt', name: 'Alt', group_id: 'g', frame: [0, 0, 300, 200], payload: {
    objects: [{ id: 'r', kind: 'text', x: 0, y: 0, w: 280, h: 40, font_size: 16, text: 'rejected words' }] } }],
  sources: { 'sources/a.pdf': { kind: 'pdf', name: 'a.pdf',
                                pages: { 2: { asset: 'p3.png', width: 100, height: 100 } } } },
};

function makeContext() {
  const painted = [];
  const state = {};
  const ctx = new Proxy(state, {
    get(t, p) {
      if (p === 'painted') return painted;
      if (p === 'measureText') return s => ({ width: String(s).length * 8 });
      if (p === 'fillText') return s => { painted.push(String(s)); };
      return p in t ? t[p] : () => {};
    },
    set(t, p, v) { t[p] = v; return true; },
  });
  return ctx;
}
class Node_ {
  constructor(tag) {
    Object.assign(this, { tag, children: [], listeners: {}, attrs: {}, style: {}, own: '',
                          clientWidth: 1080, clientHeight: 720, scrollLeft: 0, scrollTop: 0 });
    const classes = new Set();
    this.classList = { add: c => classes.add(c), remove: c => classes.delete(c),
                       contains: c => classes.has(c) };
  }
  get textContent() { return this.own + this.children.map(c => c.textContent).join(''); }
  set textContent(v) { this.children = []; this.own = String(v); }
  set innerHTML(v) { this.children = []; this.own = String(v); }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  appendChild(c) { this.children.push(c); return c; }
  addEventListener(t, fn) { (this.listeners[t] ||= []).push(fn); }
  emit(t, e = {}) { for (const fn of this.listeners[t] || []) fn({ preventDefault() {}, ...e }); }
  getContext() { return (this.context ||= makeContext()); }
  setPointerCapture() {}
  releasePointerCapture() {}
  all(test, out = []) {
    for (const c of this.children) { if (test(c)) out.push(c); c.all(test, out); }
    return out;
  }
}
const elements = {};
const byId = id => (elements[id] ||= new Node_(id));
byId('work-data').textContent = JSON.stringify(data);
const sandbox = {
  console, setTimeout, clearTimeout, performance,
  requestAnimationFrame: cb => setTimeout(cb, 0),
  Image: class {},
  document: { getElementById: byId, createElement: tag => new Node_(tag),
              createTextNode: text => { const n = new Node_('#text'); n.own = text; return n; } },
  window: { devicePixelRatio: 1, addEventListener() {}, getSelection: () => null },
};
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(scriptPath, 'utf8'), sandbox, { filename: 'canvas_reader.js' });

const settle = () => new Promise(resolve => setTimeout(resolve, 20));
// What copying the element yields: typed breaks as newlines, wrapping as spaces.
const copied = p => p.children.map(c => (c.tag === 'br' ? '\n' : c.textContent)).join('');

(async () => {
  await settle();
  const world = byId('textWorld');
  const prose = world.all(n => n.tag === 'p');
  const find = text => prose.find(p => copied(p).startsWith(text));

  const order = world.children.map(section => [section.attrs['aria-label'] || '',
    section.all(n => n.tag === 'p' || n.tag === 'button')
      .map(n => n.attrs['aria-label'] || copied(n).slice(0, 12))]);
  check(JSON.stringify(order) === JSON.stringify([
    ['', ['Heading']],
    ['One', ['2. ' + work.objects[2].text]],
    ['Two', ['second view ', 'Open source: a.pdf, page 3']],
    ['', ['after the ro', 'a\nunbreakabl', 'chart label']],
  ]), 'sections follow the authored route, not paint order: ' + JSON.stringify(order));

  const wrapped = find('wrapped');
  check(copied(wrapped) === 'wrapped prose keeps its words\ntyped break\n\nlast',
        'wrapping copies as spaces and only typed breaks as newlines: ' + JSON.stringify(copied(wrapped)));
  check(wrapped.children.filter(c => c.tag === 'span').length > 4, 'narrow prose really wraps');
  check(!prose.some(p => copied(p).includes('invisible')), 'fully transparent text is not exposed');

  const painted = byId('stage').getContext().painted;
  for (const p of prose) {
    for (const span of p.children.filter(c => c.tag === 'span' && c.textContent)) {
      check(painted.includes(span.textContent), `painted and real lines agree: “${span.textContent}”`);
    }
  }

  // Find in page and focus scroll the layer; the camera has to follow.
  const layer = byId('textLayer');
  const top = layer.scrollTop;
  layer.emit('scroll');
  await settle();
  check(!byId('routeLabel').textContent.startsWith('Exploring'), 'its own scrolling is not exploration');
  layer.scrollTop = top + 300;
  layer.emit('scroll');
  await settle();
  check(Math.abs(layer.scrollTop - (top + 300)) < 1.5, 'the camera follows a scrolled-to match');
  check(byId('routeLabel').textContent.startsWith('Exploring'), 'a followed match leaves the route');
  byId('freeBtn').emit('click');
  await settle();
  check(Math.abs(layer.scrollTop - top) < 1.5, 'Return to route restores the place');

  // The keyboard way into a source; prose behind it must not stay reachable.
  world.all(n => n.tag === 'button')[0].emit('click');
  check(!byId('sourceExcursion').classList.contains('hidden') && layer.inert === true,
        'a source opens from the text layer');
  byId('sourceBack').emit('click');
  check(layer.inert === false, 'closing the source restores the text layer');

  byId('processBtn').emit('click');
  await settle();
  byId('panelBody').all(n => n.tag === 'button')[0].emit('click');
  painted.length = 0;
  await settle();
  const previews = byId('panelBody').all(n => n.tag === 'canvas');
  check(previews.length === 2 && previews[1].getContext().painted.includes('rejected words'),
        'a retained alternative paints its own preview');
  check(!painted.includes('rejected words'), 'previews never paint onto the main stage');

  const html = fs.readFileSync(htmlPath, 'utf8');
  const layerRule = /#textLayer \{([^}]*)\}/.exec(html);
  check(layerRule && /overflow:scroll/.test(layerRule[1]),
        'the text layer is a scrollable area, or find in page cannot reveal matches');

  if (failures.length) { console.error(failures.join('\n')); process.exit(2); }
  console.log('reader real text ok');
})();
