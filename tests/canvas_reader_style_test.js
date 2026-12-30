// The exported reader: text colour and font, rotation (painted pixels, real
// text and links), poly-lines, and shapes without a stroke.
const fs = require('fs');
const vm = require('vm');
const failures = [];
const check = (ok, what) => { if (!ok) failures.push(what); };

const work = {
  title: 'Style',
  objects: [
    { id: 'words', kind: 'text', x: 100, y: 100, w: 200, h: 40, font_size: 20, text: 'turned',
      rotation: 90, text_color: '#2a26b6', font_family: 'EB "Garamond' },
    { id: 'plain', kind: 'text', x: 100, y: 400, w: 200, h: 40, font_size: 20, text: 'plain', text_color: 'url(x)' },
    { id: 'zigzag', kind: 'shape', shape: 'line', x: 0, y: 600, w: 100, h: 100, stroke: '#ff0000',
      points: [[0, 0], [0.5, 1], [1, 0]] },
    { id: 'letter', kind: 'shape', shape: 'polygon', x: 0, y: 800, w: 100, h: 100, fill: '#111111',
      stroke_width: 0, points: [[0, 0], [1, 0], [1, 1]] },
    { id: 'low', kind: 'shape', shape: 'rect', x: 0, y: 1900, w: 1000, h: 20, fill: '#111111', rotation: 90 },
  ],
  links: [], groups: [], views: [],
};
const calls = [];
function makeContext() {
  const state = {};
  let matrix = [1, 0, 0, 1, 0, 0];
  const stack = [];
  const mul = (a, b) => [a[0] * b[0] + a[2] * b[1], a[1] * b[0] + a[3] * b[1],
    a[0] * b[2] + a[2] * b[3], a[1] * b[2] + a[3] * b[3],
    a[0] * b[4] + a[2] * b[5] + a[4], a[1] * b[4] + a[3] * b[5] + a[5]];
  const at = (x, y) => [matrix[0] * x + matrix[2] * y + matrix[4], matrix[1] * x + matrix[3] * y + matrix[5]];
  const special = {
    save: () => stack.push(matrix), restore: () => { matrix = stack.pop() || matrix; },
    setTransform: (...m) => { matrix = m; },
    translate: (x, y) => { matrix = mul(matrix, [1, 0, 0, 1, x, y]); },
    rotate: a => { matrix = mul(matrix, [Math.cos(a), Math.sin(a), -Math.sin(a), Math.cos(a), 0, 0]); },
    measureText: s => ({ width: String(s).length * 8, fontBoundingBoxAscent: 10, fontBoundingBoxDescent: 4 }),
    fillText: (s, x, y) => calls.push({ op: 'text', s: String(s), at: at(x, y), fill: state.fillStyle, font: state.font }),
    moveTo: (x, y) => calls.push({ op: 'move', at: at(x, y) }),
    lineTo: (x, y) => calls.push({ op: 'line', at: at(x, y) }),
    stroke: () => calls.push({ op: 'stroke', style: state.strokeStyle }),
    fill: () => calls.push({ op: 'fill', style: state.fillStyle }),
  };
  return new Proxy(state, { get: (t, p) => special[p] || (p in t ? t[p] : () => {}),
                            set: (t, p, v) => { t[p] = v; return true; } });
}
class Node_ {
  constructor(tag) {
    Object.assign(this, { tag, children: [], attrs: {}, style: {}, own: '', clientWidth: 1080,
                          clientHeight: 720, scrollLeft: 0, scrollTop: 0,
                          classList: { add() {}, remove() {}, contains: () => false } });
  }
  get textContent() { return this.own + this.children.map(c => c.textContent).join(''); }
  set textContent(v) { this.children = []; this.own = String(v); }
  set innerHTML(v) { this.children = []; }
  setAttribute(k, v) { this.attrs[k] = String(v); }
  appendChild(c) { this.children.push(c); return c; }
  addEventListener() {}
  getContext() { return (this.context ||= makeContext()); }
  all(test, out = []) { for (const c of this.children) { if (test(c)) out.push(c); c.all(test, out); } return out; }
}
const elements = {};
const byId = id => (elements[id] ||= new Node_(id));
byId('work-data').textContent = JSON.stringify({ work, stages: [], alternatives: [], sources: {} });
const sandbox = {
  console, setTimeout, clearTimeout, performance, requestAnimationFrame: cb => setTimeout(cb, 0), Image: class {},
  document: { getElementById: byId, createElement: tag => new Node_(tag),
              createTextNode: text => { const n = new Node_('#text'); n.own = text; return n; } },
  window: { devicePixelRatio: 1, addEventListener() {}, getSelection: () => null },
};
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), sandbox, { filename: 'canvas_reader.js' });

setTimeout(() => {
  const turned = calls.find(c => c.s === 'turned'), plain = calls.find(c => c.s === 'plain');
  check(turned && turned.fill === '#2a26b6', 'text keeps its own colour');
  check(plain && plain.fill === '#e5e5e5', 'a colour that is not #rrggbb is ignored');
  check(turned && turned.font.includes('"EB Garamond", Inter'), 'the chosen font comes first, unquoted safely: ' + (turned || {}).font);
  // Upright, the text starts at its top left (100,100). A quarter turn about
  // (200,120) takes that corner to (220,20); "plain" starts at (100,400).
  check(turned && plain && Math.abs((turned.at[0] - plain.at[0]) - 120) < 0.01
        && Math.abs((turned.at[1] - plain.at[1]) + 380) < 0.01,
        'turned text is painted turned: ' + JSON.stringify([turned, plain].map(c => c && c.at)));
  const el = byId('textWorld').all(n => n.tag === 'p').find(p => p.textContent === 'turned');
  check(el && el.style.transform === 'rotate(90deg)', 'the selectable text turns with it');
  if (el) {
    const [ox, oy] = el.style.transformOrigin.split(' ').map(parseFloat);
    check(Math.abs(parseFloat(el.style.left) + ox - 200) < 0.01 && Math.abs(parseFloat(el.style.top) + oy - 120) < 0.01,
          'about the same centre');
  }
  const red = calls.findIndex(c => c.op === 'stroke' && c.style === '#ff0000');
  check(red > 0 && calls.slice(red - 3, red).map(c => c.op).join() === 'move,line,line',
        'a line keeps all its points');
  const letter = calls.findIndex(c => c.op === 'fill' && c.style === '#111111');
  check(letter > 0 && (calls[letter + 1] || {}).op !== 'stroke', 'a shape without a stroke has no outline');
  check(parseFloat(byId('textSpace').style.height) > 2500, 'the sheet is tall enough for a turned object');
  if (failures.length) { console.error(failures.join('\n')); process.exit(2); }
  console.log('reader style ok');
}, 60);
