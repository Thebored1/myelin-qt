// Behavioral reader completeness check: a missing bundled Source asset must
// produce an explicit Incomplete publication state, not a silent placeholder.
const fs = require('fs');
const path = require('path');
const vm = require('vm');
const exportDir = process.argv[2];
const scriptPath = process.argv[3];
const data = JSON.parse(fs.readFileSync(path.join(exportDir, 'work.json'), 'utf8'));
const elements = {};
function El(id) {
  this.id = id;
  this.listeners = {};
  this.children = [];
  const self = this;
  this.classList = {
    hidden: true,
    add() { self.classList.hidden = true; },
    remove() { self.classList.hidden = false; },
    contains() { return self.classList.hidden; },
  };
  this.style = {};
  this.clientWidth = 800;
  this.clientHeight = 600;
  this.textContent = '';
  this.innerHTML = '';
  this.disabled = false;
}
El.prototype.addEventListener = function (t, fn) { (this.listeners[t] ||= []).push(fn); };
El.prototype.setPointerCapture = function () {};
El.prototype.releasePointerCapture = function () {};
El.prototype.appendChild = function (c) { this.children.push(c); return c; };
El.prototype.setAttribute = function () {};
El.prototype.getContext = function () { return ctx; };
El.prototype.closest = function () { return null; };
const noop = () => {};
const ctx = new Proxy({}, {
  get(t, p) {
    if (p === 'measureText') return s => ({ width: String(s).length * 6 });
    return typeof p === 'string' ? noop : undefined;
  },
  set() { return true; },
});
const ids = ['stage', 'panel', 'panelTitle', 'panelBody', 'routeLabel', 'freeBtn', 'prevBtn',
  'nextBtn', 'toast', 'readerProblem', 'sourceExcursion', 'sourceCanvas', 'sourceName',
  'sourceOriginal', 'title', 'work-data', 'sourceBack', 'sourceFit', 'sourceActual',
  'sourceZoomOut', 'sourceZoomIn', 'processBtn', 'constructionBtn', 'overviewBtn', 'backBtn'];
for (const id of ids) elements[id] = new El(id);
elements['work-data'].textContent = JSON.stringify(data);
let pending = 0;
const sandbox = {
  console,
  setTimeout,
  clearTimeout,
  performance: { now: () => Date.now() },
  requestAnimationFrame: cb => { ++pending; setTimeout(() => { --pending; cb(Date.now()); }, 0); return 1; },
  Image: class {
    constructor() { this.complete = false; this.naturalWidth = 0; this.naturalHeight = 0; }
    set src(value) {
      this._src = value;
      const abs = path.join(exportDir, value);
      setTimeout(() => {
        if (fs.existsSync(abs)) {
          this.complete = true;
          this.naturalWidth = 100;
          this.naturalHeight = 80;
          if (this.onload) this.onload();
        } else {
          this.complete = false;
          this.failed = true;
          if (this.onerror) this.onerror();
        }
      }, 0);
    }
    get src() { return this._src; }
  },
  document: {
    getElementById: id => elements[id] || (elements[id] = new El(id)),
    createElement: tag => new El(tag),
    createTextNode: text => new El(text),
    querySelectorAll: () => [],
  },
  location: { hash: '' },
  window: { devicePixelRatio: 1, addEventListener: noop, matchMedia: () => ({ matches: false }) },
};
sandbox.window.document = sandbox.document;
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(scriptPath, 'utf8'), sandbox, { filename: 'canvas_reader.js' });
setTimeout(() => {
  const banner = elements.readerProblem;
  const ok = !banner.classList.hidden
    && banner.textContent.includes('Incomplete publication');
  if (!ok) {
    console.error('reader did not surface incomplete publication:', banner.textContent,
                  'hidden=', banner.classList.hidden);
    process.exit(2);
  }
  console.log('reader incomplete publication ok');
}, 180);
