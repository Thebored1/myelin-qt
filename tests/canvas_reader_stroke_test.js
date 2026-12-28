// Verify the exported web reader paints the canonical drawing_display list
// (pressure buckets, smooth path and single-point dot) with Canvas 2D, not a
// second independent pressure algorithm.
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const exportDir = process.argv[2];
const scriptPath = process.argv[3];
const data = JSON.parse(fs.readFileSync(path.join(exportDir, 'work.json'), 'utf8'));
const drawing = (data.work.objects || []).find(o => o.kind === 'drawing' && o.drawing_display);
if (!drawing) {
  console.error('missing drawing_display in exported work');
  process.exit(2);
}
const display = drawing.drawing_display;
const dot = (display.strokes || []).find(s => s.kind === 'dot');
const buckets = [];
for (const s of display.strokes || []) {
  if (s.kind === 'segments') for (const b of s.buckets || []) buckets.push(b.width);
}
if (!dot || !buckets.length) {
  console.error('golden display lacks dot/segments');
  process.exit(2);
}
const arcs = [];
const lineWidths = [];
const styles = [];
let strokeCalls = 0;
const ctx = new Proxy({}, {
  get(t, p) {
    if (p === 'measureText') return s => ({ width: String(s).length * 6 });
    return (...args) => {
      if (p === 'arc') arcs.push(args.slice());
      if (p === 'stroke') ++strokeCalls;
    };
  },
  set(t, p, v) {
    if (p === 'lineWidth') lineWidths.push(v);
    if (p === 'strokeStyle' || p === 'fillStyle') styles.push(v);
    return true;
  },
});
const elements = {};
function El(id) {
  this.id = id; this.listeners = {}; this.children = []
  const self = this;
  this.classList = { hidden: true, add() { self.classList.hidden = true; }, remove() { self.classList.hidden = false; }, contains() { return self.classList.hidden; } };
  this.style = {}; this.clientWidth = 800; this.clientHeight = 600;
  this.textContent = ''; this.innerHTML = ''; this.disabled = false;
}
El.prototype.addEventListener = function (t, fn) { (this.listeners[t] ||= []).push(fn); };
El.prototype.setPointerCapture = function () {};
El.prototype.releasePointerCapture = function () {};
El.prototype.appendChild = function (c) { this.children.push(c); return c; };
El.prototype.setAttribute = function () {};
El.prototype.getContext = function () { return ctx; };
El.prototype.closest = function () { return null; };
const ids = ['stage', 'panel', 'panelTitle', 'panelBody', 'routeLabel', 'freeBtn', 'prevBtn',
  'nextBtn', 'toast', 'readerProblem', 'sourceExcursion', 'sourceCanvas', 'sourceName',
  'sourceOriginal', 'title', 'work-data', 'sourceBack', 'sourceFit', 'sourceActual',
  'sourceZoomOut', 'sourceZoomIn', 'processBtn', 'constructionBtn', 'overviewBtn', 'backBtn'];
for (const id of ids) elements[id] = new El(id);
elements['work-data'].textContent = JSON.stringify(data);
const sandbox = {
  console, setTimeout, clearTimeout,
  performance: { now: () => Date.now() },
  requestAnimationFrame: cb => { setTimeout(() => cb(Date.now()), 0); return 1; },
  Image: class { set src(v) { this._src = v; } get src() { return this._src; } },
  document: {
    getElementById: id => elements[id] || (elements[id] = new El(id)),
    createElement: tag => new El(tag),
    createTextNode: text => new El(text),
    querySelectorAll: () => [],
  },
  location: { hash: '' },
  window: { devicePixelRatio: 1, addEventListener: () => {}, matchMedia: () => ({ matches: false }) },
};
sandbox.window.document = sandbox.document;
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(scriptPath, 'utf8'), sandbox, { filename: 'canvas_reader.js' });
setTimeout(() => {
  const banner = elements.readerProblem;
  const dotDrawn = arcs.some(a => Math.abs(a[2] - dot.radius) < 0.01);
  const bucketDrawn = buckets.every(w => lineWidths.some(v => Math.abs(v - w) < 0.001));
  const colorDrawn = styles.includes('rgba(255,136,0,1)');
  const ok = banner.classList.hidden && dotDrawn && bucketDrawn && colorDrawn && strokeCalls > 0;
  if (!ok) {
    console.error('reader did not paint canonical drawing display', {
      banner: banner.textContent, hidden: banner.classList.hidden, dotDrawn,
      bucketDrawn, colorDrawn, strokeCalls, arcs: arcs.length, lineWidths,
    });
    process.exit(2);
  }
  console.log('reader drawing display ok');
}, 260);
