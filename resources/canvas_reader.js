// Reader for a native Canvas Work export. Renders objects from work.json
// (never a flattened whole-work image), follows the authored camera route,
// and exposes only curated stages/alternatives plus native construction.
(() => {
  const data = JSON.parse(document.getElementById('work-data').textContent);
  const work = data.work;
  const sources = data.sources || {};
  const stages = (data.stages || []).filter(s => s.show_in_process !== false);
  const alternatives = (data.alternatives || []).filter(a => a.show_in_process !== false);

  const stageEl = document.getElementById('stage');
  // Context the object painters draw into; drawScene() points it at the canvas
  // being painted, so stage previews never paint onto the main stage.
  let ctx = stageEl.getContext('2d');
  const stageCtx = ctx;
  const textLayer = document.getElementById('textLayer');
  const textSpace = document.getElementById('textSpace');
  const textWorld = document.getElementById('textWorld');
  const panel = document.getElementById('panel');
  const panelTitle = document.getElementById('panelTitle');
  const panelBody = document.getElementById('panelBody');
  const routeLabel = document.getElementById('routeLabel');
  const freeBtn = document.getElementById('freeBtn');
  const prevBtn = document.getElementById('prevBtn');
  const nextBtn = document.getElementById('nextBtn');
  const toastEl = document.getElementById('toast');
  const readerProblemEl = document.getElementById('readerProblem');
  const readerProblems = new Set();
  function reportProblem(message) {
    if (!message || readerProblems.has(message)) return;
    readerProblems.add(message);
    readerProblemEl.textContent = '⚠ Incomplete publication — ' + [...readerProblems].join(' · ');
    readerProblemEl.classList.remove('hidden');
  }
  const sourceEl = document.getElementById('sourceExcursion');
  const sourceCanvas = document.getElementById('sourceCanvas');
  const sourceCtx = sourceCanvas.getContext('2d');
  const sourceName = document.getElementById('sourceName');
  const sourceOriginal = document.getElementById('sourceOriginal');
  const titleEl = document.getElementById('title');
  titleEl.textContent = work.title || 'Untitled canvas';

  const images = {};
  function loadImage(url) {
    if (!url || images[url]) return;
    const img = new Image();
    img.onload = () => {
      if (sourceState && sourceState.asset === url &&
          !sourceEl.classList.contains('hidden')) {
        fitSource();
      }
      scheduleDraw();
    };
    img.onerror = () => {
      img.failed = true;
      reportProblem(`asset could not be loaded (${url})`);
      scheduleDraw();
    };
    img.src = url;
    images[url] = img;
  }
  for (const source of Object.values(sources)) {
    if (!source) continue;
    if (source.kind === 'image' && source.asset) loadImage(source.asset);
    if (source.kind === 'pdf' && source.pages) {
      for (const page of Object.values(source.pages)) if (page.asset) loadImage(page.asset);
    }
  }

  const views = work.views || [];
  const cam = { cx: 540, cy: 360, zoom: 1 };
  let routePos = 0;
  let exploring = views.length === 0;
  let panelOpen = false;
  let savedState = null;
  let selectedObjectId = null;
  let highlightedIds = [];
  let focusedLinkId = '';
  let lastTap = { time: 0, id: '', x: 0, y: 0 };
  let toastTimer = null;
  let sourceState = null;
  let sourceReturn = null;

  const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v));
  const lerp = (a, b, t) => a + (b - a) * t;

  function viewportWidth() { return stageEl.clientWidth || 1000; }
  function viewportHeight() { return stageEl.clientHeight || 700; }
  function scale() { return viewportWidth() * cam.zoom / 1080; }
  function worldToScreen(x, y) {
    const s = scale();
    return [ (x - cam.cx) * s + viewportWidth() / 2, (y - cam.cy) * s + viewportHeight() / 2 ];
  }
  function screenToWorld(x, y) {
    const s = scale() || 1;
    return [ (x - viewportWidth() / 2) / s + cam.cx, (y - viewportHeight() / 2) / s + cam.cy ];
  }

  function objectBox(o) {
    return { x: o.x || 0, y: o.y || 0, w: o.w || 0, h: o.h || 0 };
  }
  // Objects are laid out upright in objectBox() and turned clockwise about the
  // box centre, exactly as in the app. worldBox() is what the turned box covers.
  function rotationOf(o) {
    return o.kind === 'connector' || o.canvas_board ? 0 : (Number(o.rotation) || 0);
  }
  function turnPoint(o, x, y, back) {
    const degrees = rotationOf(o);
    if (!degrees) return [x, y];
    const angle = (back ? -degrees : degrees) * Math.PI / 180;
    const c = Math.cos(angle), s = Math.sin(angle);
    const b = objectBox(o), px = b.x + b.w / 2, py = b.y + b.h / 2;
    return [px + (x - px) * c - (y - py) * s, py + (x - px) * s + (y - py) * c];
  }
  function worldBox(o) {
    const b = objectBox(o);
    if (!rotationOf(o)) return b;
    const corners = [[b.x, b.y], [b.x + b.w, b.y], [b.x + b.w, b.y + b.h], [b.x, b.y + b.h]]
      .map(p => turnPoint(o, p[0], p[1]));
    const xs = corners.map(p => p[0]), ys = corners.map(p => p[1]);
    const x = Math.min(...xs), y = Math.min(...ys);
    return { x, y, w: Math.max(...xs) - x, h: Math.max(...ys) - y };
  }
  function turnContext(o) {
    const degrees = rotationOf(o);
    if (!degrees) return;
    const b = objectBox(o), px = b.x + b.w / 2, py = b.y + b.h / 2;
    ctx.translate(px, py);
    ctx.rotate(degrees * Math.PI / 180);
    ctx.translate(-px, -py);
  }
  function workHeight(w) {
    let bottom = 1440;
    for (const o of w.objects || []) {
      const b = worldBox(o);
      bottom = Math.max(bottom, b.y + b.h + 160);
    }
    for (const v of w.views || []) bottom = Math.max(bottom, (v.center_y || 0) + 300);
    return bottom;
  }
  function fitZoomFor(w, rect, canvasW, canvasH) {
    const pad = 28;
    const availW = Math.max(40, canvasW - 2 * pad);
    const availH = Math.max(40, canvasH - 2 * pad);
    const desired = Math.min(availW / Math.max(1, rect.w), availH / Math.max(1, rect.h));
    return clamp(desired * 1080 / Math.max(1, canvasW), 0.25, 6);
  }
  function overview() {
    clearFocus();
    const h = workHeight(work);
    const W = viewportWidth(), H = viewportHeight();
    const desired = Math.min((W - 72) / 1080, (H - 72) / h);
    cam.zoom = clamp(desired * 1080 / W, 0.25, 6);
    cam.cx = 540;
    cam.cy = h / 2;
    if (views.length) exploring = true;
    updateHud();
    scheduleDraw();
  }
  function viewCenterFor(v) {
    if (v.fit === 'frame' && Array.isArray(v.frame) && v.frame[2] > 0 && v.frame[3] > 0) {
      return [v.frame[0] + v.frame[2] / 2, v.frame[1] + v.frame[3] / 2];
    }
    return [v.center_x || 540, v.center_y || 360];
  }
  function viewZoomFor(v) {
    if (v.fit === 'frame' && Array.isArray(v.frame) && v.frame[2] > 0 && v.frame[3] > 0) {
      const W = viewportWidth(), H = viewportHeight();
      const s = Math.min(W / v.frame[2], H / v.frame[3]);
      return clamp(s * 1080 / Math.max(1, W), 0.25, 6);
    }
    return v.zoom || 1;
  }
  function applyRoute() {
    if (!views.length) return;
    const n = views.length;
    const pos = clamp(routePos, 0, n - 1);
    const i = Math.min(Math.floor(pos), n - 1);
    const j = Math.min(i + 1, n - 1);
    const f = pos - i;
    const a = views[i], b = views[j];
    const ca = viewCenterFor(a), cb = viewCenterFor(b);
    cam.cx = lerp(ca[0], cb[0], f);
    cam.cy = lerp(ca[1], cb[1], f);
    cam.zoom = clamp(Math.exp(lerp(Math.log(viewZoomFor(a)), Math.log(viewZoomFor(b)), f)), 0.25, 6);
    updateHud();
    scheduleDraw();
  }
  function resetCamera() {
    if (views.length) {
      routePos = 0;
      exploring = false;
      applyRoute();
    } else {
      cam.zoom = 1;
      cam.cx = 540;
      const h = viewportHeight() / scale();
      cam.cy = h / 2;
      exploring = true;
      updateHud();
      scheduleDraw();
    }
  }
  function resumeRoute() {
    if (!views.length) return;
    exploring = false;
    clearFocus();
    routePos = Math.round(clamp(routePos, 0, views.length - 1));
    applyRoute();
  }
  function goToRouteView(index) {
    if (!views.length) return;
    exploring = false;
    clearFocus();
    routePos = clamp(index, 0, views.length - 1);
    applyRoute();
  }
  function prevRouteView() {
    if (!views.length) return;
    const index = Math.max(0, Math.ceil(routePos) - 1);
    goToRouteView(index);
  }
  function nextRouteView() {
    if (!views.length) return;
    const index = Math.min(views.length - 1, Math.floor(routePos) + 1);
    goToRouteView(index);
  }
  function updateHud() {
    if (views.length) {
      const shown = clamp(Math.round(routePos) + 1, 1, views.length);
      const name = views[shown - 1].name || '';
      const where = name ? `${name} · ${shown} / ${views.length}`
                         : `View ${shown} / ${views.length}`;
      routeLabel.textContent = exploring
        ? `Exploring · ${where}`
        : `${where} · scroll to move · drag to explore`;
    } else {
      routeLabel.textContent = 'Canvas';
    }
    freeBtn.textContent = exploring && views.length ? 'Return to route' : 'Free inspect';
    freeBtn.disabled = views.length === 0;
    prevBtn.disabled = views.length < 2 || (Math.ceil(routePos) - 1) < 0;
    nextBtn.disabled = views.length < 2 || (Math.floor(routePos) + 1) > views.length - 1;
    prevBtn.style.visibility = views.length ? '' : 'hidden';
    nextBtn.style.visibility = views.length ? '' : 'hidden';
  }
  function toast(message) {
    if (!message) return;
    toastEl.textContent = message;
    toastEl.classList.remove('hidden');
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => toastEl.classList.add('hidden'), 2600);
  }
  function clearFocus() {
    highlightedIds = [];
    focusedLinkId = '';
    selectedObjectId = null;
  }
  function drawingAtWorld(o, wx, wy) {
    const b = objectBox(o);
    [wx, wy] = turnPoint(o, wx, wy, true);
    const strokes = Array.isArray(o.strokes) ? o.strokes : [];
    const tolerance = 8 / Math.max(0.01, scale());
    for (const stroke of strokes) {
      const pts = Array.isArray(stroke.points) ? stroke.points : [];
      if (!pts.length) continue;
      const limit = tolerance + Math.max(0.5, stroke.width || 4) * 0.75;
      const limit2 = limit * limit;
      const world = p => [b.x + (p[0] || 0) * b.w, b.y + (p[1] || 0) * b.h];
      if (pts.length === 1) {
        const q = world(pts[0]);
        const dx = wx - q[0], dy = wy - q[1];
        if (dx * dx + dy * dy <= limit2) return true;
      } else {
        for (let i = 1; i < pts.length; i++) {
          const a = world(pts[i - 1]), c = world(pts[i]);
          const abx = c[0] - a[0], aby = c[1] - a[1];
          const len2 = abx * abx + aby * aby;
          let t = len2 > 1e-9 ? ((wx - a[0]) * abx + (wy - a[1]) * aby) / len2 : 0;
          t = Math.max(0, Math.min(1, t));
          const dx = wx - (a[0] + abx * t), dy = wy - (a[1] + aby * t);
          if (dx * dx + dy * dy <= limit2) return true;
        }
      }
    }
    return false;
  }
  function objectAtWorld(wx, wy) {
    const objects = work.objects || [];
    for (let i = objects.length - 1; i >= 0; i--) {
      const o = objects[i];
      if (o.kind === 'connector') continue;
      if (o.kind === 'drawing') { if (drawingAtWorld(o, wx, wy)) return o; continue; }
      const b = objectBox(o);
      const [lx, ly] = turnPoint(o, wx, wy, true);
      if (lx >= b.x && lx <= b.x + b.w && ly >= b.y && ly <= b.y + b.h) return o;
    }
    return null;
  }
  function linksForObject(id) {
    return (work.links || []).filter(l => l.from === id || l.to === id);
  }
  function linkAtWorld(wx, wy) {
    const objects = work.objects || [];
    const byId = new Map(objects.map(o => [o.id, worldBox(o)]));
    for (const link of work.links || []) {
      const a = byId.get(link.from), b = byId.get(link.to);
      if (!a || !b) continue;
      const start = [a.x + a.w / 2, a.y + a.h / 2];
      const finish = [b.x + b.w / 2, b.y + b.h / 2];
      const dx = finish[0] - start[0], dy = finish[1] - start[1];
      const len = Math.hypot(dx, dy);
      if (len < 0.01) continue;
      const nx = dy / len, ny = -dx / len;
      const control = [(start[0] + finish[0]) / 2 + nx * 34,
                       (start[1] + finish[1]) / 2 + ny * 34];
      const mid = [(start[0] + 2 * control[0] + finish[0]) / 4,
                   (start[1] + 2 * control[1] + finish[1]) / 4];
      const label = link.label || 'supports';
      const half = Math.max(24, label.length * 6 + 12);
      if (Math.abs(wx - mid[0]) <= half && Math.abs(wy - mid[1]) <= 16) return link;
    }
    return null;
  }

  function parseColor(value, fallback) {
    if (!value) return fallback || null;
    return value;
  }
  // One line layout per text object or chart label, used by both the painted
  // pixels and the real text over them, so the two cannot wrap differently.
  // `hard` marks a break the author typed; every other break is only wrapping.
  function wrapLines(text, maxWidth) {
    const lines = [];
    const paragraphs = String(text || '').split('\n');
    paragraphs.forEach((raw, index) => {
      const words = raw.split(/\s+/).filter(Boolean);
      let line = words[0] || '';
      for (let i = 1; i < words.length; ++i) {
        const test = line + ' ' + words[i];
        if (ctx.measureText(test).width <= maxWidth) line = test;
        else { lines.push({ text: line, hard: false }); line = words[i]; }
      }
      lines.push({ text: line, hard: index < paragraphs.length - 1 });
    });
    return lines;
  }
  const layouts = new WeakMap();
  function textLayout(o) {
    let layout = layouts.get(o);
    if (layout) return layout;
    const size = Math.max(8, o.font_size || 28);
    const offset = (o.callout || 0) > 0 ? 30 : 0;
    const width = Math.max(20, (o.w || 0) - offset);
    // The author's font is named, not embedded: a reader without it sees Inter
    // or their own sans. Quotes and slashes never reach the CSS string.
    const chosen = String(o.font_family || '').replace(/["\\;]/g, '').trim();
    const family = `${chosen ? `"${chosen}", ` : ''}Inter, system-ui, sans-serif`;
    const font = `${o.italic ? 'italic ' : ''}${o.bold ? 'bold ' : ''}${size}px ${family}`;
    ctx.font = font;
    layout = { font, size, offset, width, lineH: size * 1.35,
               align: o.align === 1 ? 'center' : o.align === 2 ? 'right' : 'left',
               lines: wrapLines(o.text, width) };
    layouts.set(o, layout);
    return layout;
  }
  function labelLayout(item) {
    let layout = layouts.get(item);
    if (layout) return layout;
    const size = item.size || 10;
    const font = `${item.bold ? 'bold ' : ''}${size}px Inter, system-ui, sans-serif`;
    ctx.font = font;
    const text = String(item.text || '');
    const lines = item.wrap === false ? [{ text, hard: false }] : wrapLines(text, item.w);
    const lineH = size * 1.25;
    const valign = item.valign === 0 ? 0 : item.valign === 2 ? 1 : 0.5;
    layout = { font, size, width: item.w, lineH, lines,
               align: item.align === 0 ? 'left' : item.align === 2 ? 'right' : 'center',
               top: item.y + valign * Math.max(0, item.h - lines.length * lineH) };
    layouts.set(item, layout);
    return layout;
  }
  function maskPath(o, b) {
    const kind = o.mask || 'none';
    if (kind === 'none') return null;
    const r = o.mask_rect || [0, 0, 1, 1];
    if (kind === 'rect') {
      return [b.x + r[0] * b.w, b.y + r[1] * b.h, r[2] * b.w, r[3] * b.h];
    }
    return { kind, rect: r, polygon: o.mask_polygon || [], box: b };
  }
  function applyMask(o, b) {
    const m = maskPath(o, b);
    if (!m) return;
    ctx.beginPath();
    if (m instanceof Array) {
      ctx.rect(m[0], m[1], m[2], m[3]);
    } else if (m.kind === 'ellipse') {
      const cx = b.x + (m.rect[0] + m.rect[2] / 2) * b.w;
      const cy = b.y + (m.rect[1] + m.rect[3] / 2) * b.h;
      ctx.ellipse(cx, cy, Math.max(1, m.rect[2] * b.w / 2), Math.max(1, m.rect[3] * b.h / 2), 0, 0, Math.PI * 2);
    } else if (m.kind === 'polygon' && m.polygon.length >= 3) {
      m.polygon.forEach((p, i) => {
        const x = b.x + p[0] * b.w, y = b.y + p[1] * b.h;
        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
      });
      ctx.closePath();
    } else {
      ctx.rect(b.x, b.y, b.w, b.h);
    }
    ctx.clip();
  }
  function drawArrowHead(ctx, from, to, size) {
    const dx = to[0] - from[0], dy = to[1] - from[1];
    const len = Math.hypot(dx, dy);
    if (len < 0.01) return;
    const ux = dx / len, uy = dy / len;
    const bx = to[0] - ux * size, by = to[1] - uy * size;
    const nx = -uy * size * 0.45, ny = ux * size * 0.45;
    ctx.beginPath();
    ctx.moveTo(to[0], to[1]);
    ctx.lineTo(bx + nx, by + ny);
    ctx.lineTo(bx - nx, by - ny);
    ctx.closePath();
    ctx.fill();
  }
  function drawTextObject(o) {
    const b = objectBox(o);
    const callout = (o.callout || 0) > 0;
    const layout = textLayout(o);
    ctx.font = layout.font;
    ctx.fillStyle = /^#[0-9a-f]{6}$/i.test(o.text_color || '') ? o.text_color : '#e5e5e5';
    ctx.textBaseline = 'top';
    ctx.textAlign = layout.align;
    const x = b.x + layout.offset + (layout.align === 'center' ? layout.width / 2
      : layout.align === 'right' ? layout.width : 0);
    layout.lines.forEach((line, i) => ctx.fillText(line.text, x, b.y + i * layout.lineH));
    if (callout) {
      const radius = Math.min(13, b.h / 2);
      const cx = b.x + radius, cy = b.y + radius;
      ctx.beginPath();
      ctx.arc(cx, cy, radius, 0, Math.PI * 2);
      ctx.fillStyle = '#93a9d2';
      ctx.fill();
      ctx.strokeStyle = '#1e1e1e';
      ctx.lineWidth = 1.2;
      ctx.stroke();
      ctx.fillStyle = '#1e1e1e';
      ctx.textAlign = 'center';
      ctx.font = `bold ${Math.max(8, radius * 1.15)}px Inter, system-ui, sans-serif`;
      ctx.fillText(String(o.callout), cx, cy - radius * 0.6);
    }
  }
  function drawShapeObject(o) {
    const b = objectBox(o);
    const fill = parseColor(o.fill, 'transparent');
    // As in the app: no stored stroke means none, and a width of 0 is a hairline.
    const stroke = parseColor(o.stroke, null);
    ctx.lineWidth = Math.max(0.5, o.stroke_width === undefined ? 2 : o.stroke_width);
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    ctx.fillStyle = fill || 'transparent';
    ctx.strokeStyle = stroke || 'transparent';
    const shape = o.shape || 'rect';
    if (shape === 'line' || shape === 'arrow') {
      if (!stroke) return;
      const pts = (o.points && o.points.length >= 2 ? o.points : [[0, 0.5], [1, 0.5]])
        .map(p => [b.x + p[0] * b.w, b.y + p[1] * b.h]);
      ctx.beginPath();
      pts.forEach((p, i) => { if (i === 0) ctx.moveTo(p[0], p[1]); else ctx.lineTo(p[0], p[1]); });
      ctx.stroke();
      if (shape === 'arrow') { ctx.fillStyle = stroke; drawArrowHead(ctx, pts[pts.length - 2], pts[pts.length - 1], 10); }
      return;
    }
    ctx.beginPath();
    if (shape === 'ellipse') ctx.ellipse(b.x + b.w / 2, b.y + b.h / 2, b.w / 2, b.h / 2, 0, 0, Math.PI * 2);
    else if (shape === 'polygon' && o.points && o.points.length >= 3) {
      o.points.forEach((p, i) => {
        const x = b.x + p[0] * b.w, y = b.y + p[1] * b.h;
        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
      });
      ctx.closePath();
    } else ctx.rect(b.x, b.y, b.w, b.h);
    if (fill && fill !== 'transparent') ctx.fill();
    if (stroke) ctx.stroke();
  }
  function cssColor(value) {
    if (!Array.isArray(value) || value.length !== 4) return null;
    return `rgba(${value[0]},${value[1]},${value[2]},${value[3] / 255})`;
  }
  function drawVisualLabel(item) {
    if (!item.text) return;
    const layout = labelLayout(item);
    ctx.font = layout.font;
    ctx.fillStyle = cssColor(item.color) || '#e5e5e5';
    ctx.textBaseline = 'middle';
    ctx.textAlign = layout.align;
    const x = item.x + (layout.align === 'left' ? 0 : layout.align === 'right' ? item.w : item.w / 2);
    layout.lines.forEach((line, i) =>
      ctx.fillText(line.text, x, layout.top + (i + 0.5) * layout.lineH));
  }
  function drawVisualObject(o) {
    const display = o.visual_display;
    ctx.save();
    if (!display || !Array.isArray(display.items)) {
      const b = objectBox(o);
      reportProblem(`visual display missing for ${o.id || o.visual_kind || 'visual'}`);
      ctx.fillStyle = '#4a1d20';
      ctx.fillRect(b.x, b.y, b.w, b.h);
      ctx.strokeStyle = '#e5b53e';
      ctx.lineWidth = 1;
      ctx.strokeRect(b.x, b.y, b.w, b.h);
      ctx.fillStyle = '#ffe2e2';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      ctx.font = '12px Inter, system-ui, sans-serif';
      ctx.fillText('Incomplete publication — visual display missing', b.x + b.w / 2, b.y + b.h / 2);
      ctx.restore();
      return;
    }
    for (const item of display.items) {
      if (!item) continue;
      if (item.type === 'rect') {
        const x = item.x, y = item.y, w = item.w, h = item.h;
        const fill = cssColor(item.fill), stroke = cssColor(item.stroke);
        const r = Math.min(item.radius || 0, w / 2, h / 2);
        ctx.beginPath();
        if (r > 0) {
          ctx.moveTo(x + r, y);
          ctx.lineTo(x + w - r, y); ctx.quadraticCurveTo(x + w, y, x + w, y + r);
          ctx.lineTo(x + w, y + h - r); ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h);
          ctx.lineTo(x + r, y + h); ctx.quadraticCurveTo(x, y + h, x, y + h - r);
          ctx.lineTo(x, y + r); ctx.quadraticCurveTo(x, y, x + r, y);
          ctx.closePath();
        } else {
          ctx.rect(x, y, w, h);
        }
        if (fill) { ctx.fillStyle = fill; ctx.fill(); }
        if (stroke && item.stroke_width > 0) {
          ctx.strokeStyle = stroke; ctx.lineWidth = item.stroke_width; ctx.stroke();
        }
      } else if (item.type === 'ellipse') {
        const fill = cssColor(item.fill), stroke = cssColor(item.stroke);
        ctx.beginPath(); ctx.ellipse(item.cx, item.cy, item.rx, item.ry, 0, 0, Math.PI * 2);
        if (fill) { ctx.fillStyle = fill; ctx.fill(); }
        if (stroke && item.stroke_width > 0) {
          ctx.strokeStyle = stroke; ctx.lineWidth = item.stroke_width; ctx.stroke();
        }
      } else if (item.type === 'polygon') {
        const pts = item.points || [];
        if (pts.length < 2) continue;
        const fill = cssColor(item.fill), stroke = cssColor(item.stroke);
        ctx.beginPath();
        pts.forEach((p, i) => { if (i === 0) ctx.moveTo(p[0], p[1]); else ctx.lineTo(p[0], p[1]); });
        ctx.closePath();
        if (fill) { ctx.fillStyle = fill; ctx.fill(); }
        if (stroke && item.stroke_width > 0) {
          ctx.strokeStyle = stroke; ctx.lineWidth = item.stroke_width; ctx.stroke();
        }
      } else if (item.type === 'line') {
        const stroke = cssColor(item.stroke);
        if (!stroke) continue;
        ctx.strokeStyle = stroke; ctx.lineWidth = item.stroke_width || 1;
        ctx.beginPath(); ctx.moveTo(item.x1, item.y1); ctx.lineTo(item.x2, item.y2); ctx.stroke();
      } else if (item.type === 'arrow') {
        const color = cssColor(item.color) || '#93a9d2';
        ctx.strokeStyle = color; ctx.lineWidth = 1.5;
        ctx.beginPath(); ctx.moveTo(item.x1, item.y1); ctx.lineTo(item.x2, item.y2); ctx.stroke();
        ctx.fillStyle = color;
        drawArrowHead(ctx, [item.x1, item.y1], [item.x2, item.y2],
                      Math.min(10, Math.hypot(item.x2 - item.x1, item.y2 - item.y1) * 0.35));
      } else if (item.type === 'label') {
        drawVisualLabel(item);
      }
    }
    ctx.restore();
  }
  function drawDrawingObject(o) {
    const b = objectBox(o);
    const display = o.drawing_display;
    if (!display || !Array.isArray(display.strokes)) {
      reportProblem(`drawing display missing for ${o.id || 'drawing'}`);
      ctx.save();
      ctx.fillStyle = '#4a1d20';
      ctx.fillRect(b.x, b.y, b.w, b.h);
      ctx.strokeStyle = '#e5b53e';
      ctx.lineWidth = 1;
      ctx.strokeRect(b.x, b.y, b.w, b.h);
      ctx.fillStyle = '#ffe2e2';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      ctx.font = '12px Inter, system-ui, sans-serif';
      ctx.fillText('Incomplete publication — drawing display missing',
                   b.x + b.w / 2, b.y + b.h / 2);
      ctx.restore();
      return;
    }
    if (!display.strokes.length || b.w <= 0 || b.h <= 0) return;
    ctx.save();
    ctx.translate(b.x, b.y);
    for (const stroke of display.strokes) {
      if (!stroke) continue;
      const c = Array.isArray(stroke.color) ? stroke.color : [];
      if (c.length !== 4) continue;
      const color = `rgba(${c[0]},${c[1]},${c[2]},${c[3] / 255})`;
      const opacity = stroke.opacity === undefined ? 1
        : Math.max(0, Math.min(1, stroke.opacity));
      if (opacity <= 0) continue;
      ctx.save();
      ctx.globalAlpha *= opacity;
      ctx.strokeStyle = color;
      ctx.fillStyle = color;
      ctx.lineCap = 'round';
      ctx.lineJoin = 'round';
      if (stroke.kind === 'dot') {
        ctx.beginPath();
        ctx.arc(stroke.x, stroke.y, Math.max(0.1, stroke.radius), 0, Math.PI * 2);
        ctx.fill();
      } else if (stroke.kind === 'path') {
        const pts = Array.isArray(stroke.points) ? stroke.points : [];
        if (pts.length) {
          ctx.lineWidth = Math.max(0.5, stroke.width || 0.5);
          ctx.beginPath();
          ctx.moveTo(pts[0][0], pts[0][1]);
          for (let i = 1; i < pts.length; ++i) {
            if (i + 1 < pts.length) {
              const nx = pts[i + 1][0], ny = pts[i + 1][1];
              ctx.quadraticCurveTo(pts[i][0], pts[i][1],
                                   (pts[i][0] + nx) / 2, (pts[i][1] + ny) / 2);
            } else {
              ctx.lineTo(pts[i][0], pts[i][1]);
            }
          }
          ctx.stroke();
        }
      } else if (stroke.kind === 'segments') {
        for (const bucket of (stroke.buckets || [])) {
          const segs = Array.isArray(bucket.segments) ? bucket.segments : [];
          if (!segs.length) continue;
          ctx.lineWidth = Math.max(0.5, bucket.width || 0.5);
          ctx.beginPath();
          for (const seg of segs) {
            if (!Array.isArray(seg) || seg.length !== 4) continue;
            ctx.moveTo(seg[0], seg[1]);
            ctx.lineTo(seg[2], seg[3]);
          }
          ctx.stroke();
        }
      }
      ctx.restore();
    }
    ctx.restore();
  }
  function drawSourceObject(o) {
    const b = objectBox(o);
    const source = sources[o.source_path];
    if (source && source.kind === 'file') {
      // Bundled non-renderable source (for example a plain-text script or
      // measurement): same live external-source card as the desktop canvas,
      // not an incomplete-publication error.
      ctx.save();
      ctx.fillStyle = '#262626';
      ctx.fillRect(b.x, b.y, b.w, b.h);
      ctx.strokeStyle = '#303030';
      ctx.lineWidth = 1;
      ctx.strokeRect(b.x, b.y, b.w, b.h);
      const inner = { x: b.x + 12, y: b.y + 10, w: Math.max(10, b.w - 24), h: Math.max(10, b.h - 20) };
      ctx.fillStyle = '#e5e5e5';
      ctx.textAlign = 'left';
      ctx.textBaseline = 'top';
      ctx.font = 'bold 14px Inter, system-ui, sans-serif';
      const name = String(source.name || o.source_path || 'source');
      const clipped = name.length > Math.max(8, Math.floor(inner.w / 7))
        ? name.slice(0, Math.max(8, Math.floor(inner.w / 7) - 1)) + '…' : name;
      ctx.fillText(clipped, inner.x, inner.y);
      ctx.font = '11px Inter, system-ui, sans-serif';
      ctx.fillStyle = '#a3a3a3';
      ctx.fillText('External source · bundled file', inner.x, inner.y + 24);
      if (inner.h > 70) {
        ctx.font = '11px Inter, system-ui, sans-serif';
        ctx.fillText('Double-click to inspect the source window.', inner.x, inner.y + 46);
      }
      ctx.restore();
      return;
    }
    let url = null, nativeW = 0, nativeH = 0, missing = null;
    if (!source) {
      missing = `missing source metadata (${o.source_path || o.id || 'source'})`;
    } else if (source.kind === 'pdf') {
      const pageInfo = source.pages && source.pages[String(o.page || 0)];
      if (pageInfo) { url = pageInfo.asset; nativeW = pageInfo.width; nativeH = pageInfo.height; }
      else missing = `missing rendered page ${(o.page || 0) + 1} for ${source.name || o.source_path}`;
    } else if (source.kind === 'image') {
      url = source.asset; nativeW = source.width; nativeH = source.height;
      if (!url) missing = `missing image asset for ${source.name || o.source_path}`;
    } else {
      missing = `external source has no renderable asset (${source.name || o.source_path})`;
    }
    if (missing) reportProblem(missing);
    const img = url ? images[url] : null;
    if (!missing && img && img.failed) {
      reportProblem(`source asset could not be loaded (${source.name || url})`);
      missing = `source asset failed to load: ${source.name || url}`;
    }
    if (!missing && img && img.complete && img.naturalWidth > 0) {
      if (!nativeW || !nativeH) { nativeW = img.naturalWidth; nativeH = img.naturalHeight; }
      const r = o.source_rect && o.source_rect[2] > 0 && o.source_rect[3] > 0
        ? o.source_rect : [0, 0, nativeW, nativeH];
      const sx = r[0] * img.naturalWidth / nativeW;
      const sy = r[1] * img.naturalHeight / nativeH;
      const sw = r[2] * img.naturalWidth / nativeW;
      const sh = r[3] * img.naturalHeight / nativeH;
      ctx.save();
      if (o.grayscale) ctx.filter = 'grayscale(1)';
      ctx.drawImage(img, sx, sy, sw, sh, b.x, b.y, b.w, b.h);
      ctx.restore();
    } else if (missing) {
      ctx.fillStyle = '#4a1d20'; ctx.fillRect(b.x, b.y, b.w, b.h);
      ctx.strokeStyle = '#e5b53e'; ctx.lineWidth = 1; ctx.strokeRect(b.x, b.y, b.w, b.h);
      ctx.fillStyle = '#ffe2e2'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.font = `12px Inter, system-ui, sans-serif`;
      ctx.fillText('Incomplete publication — source unavailable', b.x + b.w / 2, b.y + b.h / 2 - 9);
      ctx.font = `11px Inter, system-ui, sans-serif`;
      ctx.fillText(String(missing).slice(0, 56), b.x + b.w / 2, b.y + b.h / 2 + 10);
    } else {
      ctx.fillStyle = '#2c2c2c'; ctx.fillRect(b.x, b.y, b.w, b.h);
      ctx.strokeStyle = '#424242'; ctx.strokeRect(b.x, b.y, b.w, b.h);
      ctx.fillStyle = '#a3a3a3'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.font = `13px Inter, system-ui, sans-serif`;
      ctx.fillText('Loading source…', b.x + b.w / 2, b.y + b.h / 2);
    }
  }
  function drawConnectorObject(o, boxes) {
    const b = objectBox(o);
    let from = null, to = null;
    const fromBox = boxes[o.from_id], toBox = boxes[o.to_id];
    if (fromBox && toBox) {
      const fp = o.from_port || [0.5, 0.5], tp = o.to_port || [0.5, 0.5];
      const port = (object, p) => {
        const box = objectBox(object);
        return turnPoint(object, box.x + p[0] * box.w, box.y + p[1] * box.h);
      };
      from = port(fromBox.object, fp);
      to = port(toBox.object, tp);
    } else if (o.points && o.points.length >= 2) {
      const first = o.points[0], last = o.points[o.points.length - 1];
      from = [o.x + first[0] * o.w, o.y + first[1] * o.h];
      to = [o.x + last[0] * o.w, o.y + last[1] * o.h];
    } else {
      from = [b.x, b.y]; to = [b.x + b.w, b.y + b.h];
    }
    const stroke = parseColor(o.stroke, '#93a9d2');
    ctx.strokeStyle = stroke; ctx.fillStyle = stroke;
    ctx.lineWidth = Math.max(0.5, o.stroke_width || 2);
    ctx.beginPath(); ctx.moveTo(from[0], from[1]); ctx.lineTo(to[0], to[1]); ctx.stroke();
    if (o.shape === 'arrow') drawArrowHead(ctx, from, to, 11);
  }
  function drawScene(canvas, context, scene, camera, opts = {}) {
    ctx = context;
    try { paintScene(canvas, context, scene, camera, opts); }
    finally { ctx = stageCtx; }
  }
  function paintScene(canvas, context, scene, camera, opts) {
    const w = canvas.clientWidth || 600;
    const h = canvas.clientHeight || 400;
    const dpr = window.devicePixelRatio || 1;
    if (canvas.width !== Math.round(w * dpr) || canvas.height !== Math.round(h * dpr)) {
      canvas.width = Math.round(w * dpr);
      canvas.height = Math.round(h * dpr);
    }
    context.setTransform(1, 0, 0, 1, 0, 0);
    context.fillStyle = '#1e1e1e';
    context.fillRect(0, 0, canvas.width, canvas.height);
    const s = w * camera.zoom / 1080;
    context.setTransform(s * dpr, 0, 0, s * dpr,
      (w / 2 - camera.cx * s) * dpr, (h / 2 - camera.cy * s) * dpr);
    const sheetH = workHeight(scene);
    context.fillStyle = '#262626';
    context.fillRect(0, 0, 1080, sheetH);
    context.strokeStyle = '#303030';
    context.lineWidth = 1 / Math.max(0.01, s);
    context.strokeRect(0, 0, 1080, sheetH);
    const boxes = {};
    for (const o of scene.objects || []) {
      if (o.kind === 'connector') continue;
      boxes[o.id] = { ...worldBox(o), object: o };
    }
    for (const o of scene.objects || []) {
      const b = objectBox(o);
      context.save();
      if ((o.opacity === undefined ? 1 : o.opacity) < 0.999) context.globalAlpha *= Math.max(0, o.opacity);
      turnContext(o);
      applyMask(o, b);
      if (o.kind === 'text' || o.kind === 'label') drawTextObject(o);
      else if (o.kind === 'source') drawSourceObject(o);
      else if (o.kind === 'shape') drawShapeObject(o);
      else if (o.kind === 'connector') drawConnectorObject(o, boxes);
      else if (o.kind === 'visual') drawVisualObject(o);
      else if (o.kind === 'drawing') drawDrawingObject(o);
      context.restore();
    }
    // Shared link curves: only the relation(s) touching the selected or
    // focused object, matching the desktop reader (never all links at once).
    context.save();
    const activeLinkObject = opts.selectedId || opts.focusedLinkId || '';
    for (const link of scene.links || []) {
      if (!activeLinkObject) break;
      if (link.from !== activeLinkObject && link.to !== activeLinkObject) continue;
      const a = boxes[link.from], b = boxes[link.to];
      if (!a || !b) continue;
      const start = [a.x + a.w / 2, a.y + a.h / 2];
      const finish = [b.x + b.w / 2, b.y + b.h / 2];
      const dx = finish[0] - start[0], dy = finish[1] - start[1];
      const len = Math.hypot(dx, dy);
      if (len < 0.01) continue;
      const nx = dy / len, ny = -dx / len;
      const control = [(start[0] + finish[0]) / 2 + nx * 34, (start[1] + finish[1]) / 2 + ny * 34];
      const evidence = link.evidence || 'association';
      context.strokeStyle = '#93a9d2'; context.lineWidth = 1.6;
      context.setLineDash(evidence === 'association' ? [6, 5] : []);
      context.beginPath(); context.moveTo(start[0], start[1]);
      context.quadraticCurveTo(control[0], control[1], finish[0], finish[1]);
      context.stroke(); context.setLineDash([]);
      context.fillStyle = '#93a9d2';
      drawArrowHead(context, control, finish, 10);
      const mid = [(start[0] + 2 * control[0] + finish[0]) / 4, (start[1] + 2 * control[1] + finish[1]) / 4];
      context.font = `11px Inter, system-ui, sans-serif`;
      const suffix = evidence === 'anchor' ? ' · anchor'
        : evidence === 'region' ? ' · region' : ' · association';
      const label = (link.label || 'supports') + suffix;
      const tw = context.measureText(label).width + 14;
      context.fillStyle = 'rgba(20,20,20,0.9)';
      context.fillRect(mid[0] - tw / 2, mid[1] - 10, tw, 20);
      context.fillStyle = '#a3a3a3'; context.textAlign = 'center'; context.textBaseline = 'middle';
      context.fillText(label, mid[0], mid[1]);
    }
    const outlineIds = new Set(opts.highlightedIds || []);
    if (opts.selectedId) outlineIds.add(opts.selectedId);
    for (const id of outlineIds) {
      const b = boxes[id];
      if (!b) continue;
      const outlined = (scene.objects || []).find(o => o.id === id);
      if (outlined && outlined.canvas_board) continue;
      context.strokeStyle = '#93a9d2'; context.lineWidth = 1.5 / Math.max(0.01, s);
      const box = objectBox(b.object);
      context.save();
      turnContext(b.object);
      context.strokeRect(box.x - 2 / s, box.y - 2 / s, box.w + 4 / s, box.h + 4 / s);
      context.restore();
    }
    context.restore();
  }

  // ---- Real text over the painted stage ----
  // The stage paints pixels; this layer holds the same prose as DOM text at the
  // same place, so readers can select, copy, find and hear it. It is invisible
  // (the pixels stay the only appearance) and built once: a frame only moves
  // and scales the layer.
  function addWorldText(parent, layout, x, top) {
    const el = document.createElement('p');
    el.className = 'world-text';
    ctx.font = layout.font;
    const widest = Math.max(...layout.lines.map(line => ctx.measureText(line.text).width));
    // A word wider than its box spills on the painted stage; the box has to
    // grow to match, so its wrapped lines then need explicit breaks.
    const spill = Math.max(0, widest - layout.width);
    layout.lines.forEach((line, i) => {
      const span = document.createElement('span');
      span.textContent = line.text;
      el.appendChild(span);
      if (i + 1 === layout.lines.length) return;
      // Wrapped lines are joined by a space, never a line break, so copied and
      // searched prose reads as the author wrote it.
      el.appendChild(line.hard || spill > 0 ? document.createElement('br')
                                            : document.createTextNode(' '));
    });
    const shift = layout.align === 'center' ? spill / 2 : layout.align === 'right' ? spill : 0;
    el.style.font = layout.font;
    el.style.lineHeight = `${layout.lineH}px`;
    el.style.textAlign = layout.align;
    el.style.left = `${x - shift}px`;
    el.style.top = `${top}px`;
    el.style.width = `${layout.width + spill}px`;
    parent.appendChild(el);
    return el;
  }
  // Distance from a painted line's top to where a DOM line box starts, so both
  // share a baseline.
  function topShift(layout) {
    ctx.font = layout.font;
    ctx.textBaseline = 'alphabetic';
    const plain = ctx.measureText('x');
    ctx.textBaseline = 'top';
    const top = ctx.measureText('x');
    const ascent = plain.fontBoundingBoxAscent, descent = plain.fontBoundingBoxDescent;
    const shift = (layout.lineH - ascent - descent) / 2 + top.fontBoundingBoxAscent;
    return Number.isFinite(shift) ? shift : 0;
  }
  // Turns a DOM element with its object: its transform origin is the object's
  // pivot, given from the element's own top left corner.
  function turnElement(el, o, left, top) {
    const degrees = rotationOf(o);
    if (!degrees) return;
    const b = objectBox(o);
    el.style.transformOrigin = `${b.x + b.w / 2 - left}px ${b.y + b.h / 2 - top}px`;
    el.style.transform = `rotate(${degrees}deg)`;
  }
  function placeBox(el, o) {
    const b = objectBox(o);
    turnElement(el, o, b.x, b.y);
    el.style.left = `${b.x}px`; el.style.top = `${b.y}px`;
    el.style.width = `${b.w}px`; el.style.height = `${b.h}px`;
  }
  function addObjectText(parent, o) {
    if (o.opacity !== undefined && o.opacity <= 0) return;
    if (o.kind === 'text' || o.kind === 'label') {
      if (!String(o.text || '').trim()) return;
      const layout = textLayout(o);
      const el = addWorldText(parent, layout, (o.x || 0) + layout.offset,
                              (o.y || 0) - topShift(layout));
      turnElement(el, o, parseFloat(el.style.left), parseFloat(el.style.top));
      if ((o.callout || 0) > 0) el.setAttribute('aria-label', `${o.callout}. ${o.text}`);
    } else if (o.kind === 'visual') {
      const labels = ((o.visual_display || {}).items || [])
        .filter(item => item && item.type === 'label' && String(item.text || '').trim());
      const figure = document.createElement('div');
      figure.setAttribute('role', 'figure');
      figure.setAttribute('aria-label', `Chart: ${o.visual_kind || 'visual'}`);
      for (const item of labels) {
        const layout = labelLayout(item);
        addWorldText(figure, layout, item.x, layout.top);
      }
      turnElement(figure, o, 0, 0); // its labels are placed from the sheet's corner
      parent.appendChild(figure);
    } else if (o.kind === 'drawing') {
      const image = document.createElement('div');
      image.className = 'world-box';
      image.setAttribute('role', 'img');
      image.setAttribute('aria-label', 'Drawing');
      placeBox(image, o);
      parent.appendChild(image);
    } else if (o.kind === 'source') {
      // Pointer readers use the stage; this is the keyboard and screen-reader
      // way into the same evidence.
      const source = sources[o.source_path] || {};
      const isFile = source.kind === 'file' && !!source.asset;
      const button = document.createElement(isFile ? 'a' : 'button');
      if (isFile) { button.href = source.asset; button.target = '_blank'; button.rel = 'noopener'; }
      else button.type = 'button';
      button.className = 'world-box';
      button.setAttribute('aria-label', `Open source: ${source.name || o.source_path || 'source'}`
        + (source.kind === 'pdf' ? `, page ${(o.page || 0) + 1}` : ''));
      if (!isFile) {
        button.addEventListener('click', () => openSourceExcursion(
          o, (work.links || []).find(l => l.to === o.id && l.evidence_verified)));
      }
      placeBox(button, o);
      parent.appendChild(button);
    }
  }
  function viewRect(v) {
    if (Array.isArray(v.frame) && v.frame[2] > 0 && v.frame[3] > 0) return v.frame;
    const w = 1080 / (v.zoom || 1), h = w / (v.reference_aspect || 1.6);
    return [(v.center_x || 540) - w / 2, (v.center_y || 360) - h / 2, w, h];
  }
  // Object order is paint order, not reading order. Read what stands above the
  // route first, then each view in the authored order (an object belongs to
  // the tightest view showing it), then the rest; top to bottom within each.
  function readingOrder() {
    const before = [], after = [], inView = views.map(() => []);
    const rects = views.map(viewRect);
    for (const o of work.objects || []) {
      const b = worldBox(o), cx = b.x + b.w / 2, cy = b.y + b.h / 2;
      let best = -1;
      rects.forEach((r, i) => {
        const shown = (views[i].targets || []).includes(o.id)
          || (cx >= r[0] && cx <= r[0] + r[2] && cy >= r[1] && cy <= r[1] + r[3]);
        if (shown && (best < 0 || r[2] * r[3] < rects[best][2] * rects[best][3])) best = i;
      });
      if (best >= 0) inView[best].push(o);
      else if (!rects.length || b.y + b.h <= rects[0][1]) before.push(o);
      else after.push(o);
    }
    const byPlace = (a, b) => (a.y || 0) - (b.y || 0) || (a.x || 0) - (b.x || 0);
    return [{ name: '', objects: before.sort(byPlace) },
            ...inView.map((objects, i) => ({ name: views[i].name || `View ${i + 1}`,
                                             objects: objects.sort(byPlace) })),
            { name: '', objects: after.sort(byPlace) }].filter(part => part.objects.length);
  }
  function buildTextLayer() {
    for (const part of readingOrder()) {
      const section = document.createElement('section');
      if (part.name) section.setAttribute('aria-label', part.name);
      for (const o of part.objects) addObjectText(section, o);
      textWorld.appendChild(section);
    }
  }
  // The layer is a scroll area holding the whole sheet with a viewport of
  // margin, scrolled to the camera. Find in page, keyboard focus and
  // drag-selection past an edge scroll it natively; the camera follows.
  const sheetHeight = workHeight(work);
  const layerView = { w: 0, h: 0, s: 0, left: 0, top: 0 };
  function syncTextLayer() {
    const w = viewportWidth(), h = viewportHeight(), s = scale();
    if (w !== layerView.w || h !== layerView.h || s !== layerView.s) {
      layerView.w = w; layerView.h = h; layerView.s = s;
      textSpace.style.width = `${1080 * s + 2 * w}px`;
      textSpace.style.height = `${sheetHeight * s + 2 * h}px`;
      textWorld.style.transform = `translate(${w}px, ${h}px) scale(${s})`;
    }
    layerView.left = clamp(cam.cx * s + w / 2, 0, 1080 * s + w);
    layerView.top = clamp(cam.cy * s + h / 2, 0, sheetHeight * s + h);
    textLayer.scrollLeft = layerView.left;
    textLayer.scrollTop = layerView.top;
  }
  textLayer.addEventListener('scroll', () => {
    const dx = textLayer.scrollLeft - layerView.left;
    const dy = textLayer.scrollTop - layerView.top;
    if (Math.abs(dx) < 1.5 && Math.abs(dy) < 1.5) return;
    const s = scale() || 1;
    cam.cx += dx / s;
    cam.cy += dy / s;
    if (views.length) exploring = true;
    updateHud();
    scheduleDraw();
  });

  let drawPending = false;
  function scheduleDraw() {
    if (drawPending) return;
    drawPending = true;
    requestAnimationFrame(() => {
      drawPending = false;
      redrawNow();
    });
  }
  function redrawNow() {
    drawScene(stageEl, stageCtx, work, cam, { selectedId: selectedObjectId,
                                              focusedLinkId, highlightedIds });
    syncTextLayer();
  }

  function resize() {
    if (!views.length && exploring && !savedState) {
      // Keep the top of the sheet visible once the first layout is known.
      cam.zoom = 1;
      cam.cx = 540;
      cam.cy = (viewportHeight() / Math.max(0.01, scale())) / 2;
    }
    updateHud();
    scheduleDraw();
  }
  function onWheel(e) {
    e.preventDefault();
    if (e.ctrlKey || e.metaKey) {
      const before = screenToWorld(e.clientX, e.clientY);
      const steps = -e.deltaY / 120;
      cam.zoom = clamp(cam.zoom * Math.pow(1.12, steps), 0.25, 6);
      const after = screenToWorld(e.clientX, e.clientY);
      cam.cx += before[0] - after[0];
      cam.cy += before[1] - after[1];
      if (views.length) exploring = true;
    } else if (views.length && !exploring) {
      const steps = (e.deltaY || e.deltaX) / 120;
      routePos = clamp(routePos + steps * 0.35, 0, views.length - 1);
      applyRoute();
      return;
    } else {
      const s = scale() || 1;
      cam.cx += (e.deltaX || 0) / s;
      cam.cy += (e.deltaY || 0) / s;
    }
    updateHud();
    scheduleDraw();
  }
  for (const el of [stageEl, textLayer]) el.addEventListener('wheel', onWheel, { passive: false });

  function activateLinkForObject(obj) {
    if (!obj) return false;
    const links = linksForObject(obj.id);
    if (!links.length) return false;
    const ids = new Set([obj.id]);
    for (const link of links) { ids.add(link.from); ids.add(link.to); }
    let reveal = null;
    for (const o of work.objects || []) {
      if (!ids.has(o.id)) continue;
      const b = worldBox(o);
      reveal = reveal ? {
        x: Math.min(reveal.x, b.x), y: Math.min(reveal.y, b.y),
        w: Math.max(reveal.x + reveal.w, b.x + b.w) - Math.min(reveal.x, b.x),
        h: Math.max(reveal.y + reveal.h, b.y + b.h) - Math.min(reveal.y, b.y),
      } : { x: b.x, y: b.y, w: b.w, h: b.h };
    }
    if (!reveal) return false;
    const pad = 72;
    const rect = { x: reveal.x - pad, y: reveal.y - pad,
                   w: reveal.w + 2 * pad, h: reveal.h + 2 * pad };
    cam.cx = rect.x + rect.w / 2;
    cam.cy = rect.y + rect.h / 2;
    cam.zoom = fitZoomFor(work, rect, viewportWidth(), viewportHeight());
    exploring = true;
    highlightedIds = [...ids];
    focusedLinkId = links[0].id;
    selectedObjectId = null;
    updateHud();
    scheduleDraw();
    const kinds = [...new Set(links.map(l => l.evidence_verified
      ? (l.evidence === 'anchor' ? 'verified note anchor'
        : l.evidence === 'region' ? 'verified visual region' : 'evidence')
      : 'loose association (not verified evidence)'))].join(', ');
    const quote = links.map(l => (l.evidence_resolved && l.evidence_resolved.text)
                                 || l.evidence_quote).find(q => q);
    toast(`Evidence pair framed — ${kinds}${quote ? ` · “${String(quote).slice(0, 80)}”` : ''}. `
          + 'Return to route restores your place.');
    const verifiedLink = links.find(l => l.evidence_verified
      && (l.evidence === 'anchor' || l.evidence === 'region'));
    if (verifiedLink) {
      const sourceObj = (work.objects || []).find(o => o.id === verifiedLink.to);
      if (sourceObj) openSourceExcursion(sourceObj, verifiedLink);
    }
    return true;
  }

  function sourceAssetFor(o) {
    const source = sources[o.source_path];
    if (!source) return null;
    let asset = null, nativeW = 0, nativeH = 0;
    if (source.kind === 'pdf') {
      const page = source.pages && source.pages[String(o.page || 0)];
      if (page) { asset = page.asset; nativeW = page.width; nativeH = page.height; }
    } else if (source.kind === 'image') {
      asset = source.asset; nativeW = source.width; nativeH = source.height;
    }
    if (!asset) return null;
    return { source, asset, nativeW: nativeW || 0, nativeH: nativeH || 0 };
  }

  function sourceActualSize() {
    if (!sourceState) return null;
    const img = images[sourceState.asset];
    if (img && img.complete && img.naturalWidth > 0) {
      return { w: img.naturalWidth, h: img.naturalHeight };
    }
    return sourceState.nativeW > 0 && sourceState.nativeH > 0
      ? { w: sourceState.nativeW, h: sourceState.nativeH } : null;
  }

  function drawSource() {
    if (!sourceState) return;
    const w = sourceCanvas.clientWidth || 800;
    const h = sourceCanvas.clientHeight || 600;
    const dpr = window.devicePixelRatio || 1;
    if (sourceCanvas.width !== Math.round(w * dpr) || sourceCanvas.height !== Math.round(h * dpr)) {
      sourceCanvas.width = Math.round(w * dpr);
      sourceCanvas.height = Math.round(h * dpr);
    }
    sourceCtx.setTransform(1, 0, 0, 1, 0, 0);
    sourceCtx.fillStyle = '#1e1e1e';
    sourceCtx.fillRect(0, 0, sourceCanvas.width, sourceCanvas.height);
    const img = images[sourceState.asset];
    if (!img || !img.complete || img.naturalWidth <= 0) {
      sourceCtx.fillStyle = '#a3a3a3';
      sourceCtx.font = '14px Inter, system-ui, sans-serif';
      sourceCtx.textAlign = 'center';
      sourceCtx.textBaseline = 'middle';
      sourceCtx.fillText(img && img.failed ? 'Source asset could not be loaded'
                                           : 'Loading source…', Math.round(w / 2), Math.round(h / 2));
      return;
    }
    const drawW = img.naturalWidth, drawH = img.naturalHeight;
    const s = sourceState.scale;
    sourceCtx.setTransform(s * dpr, 0, 0, s * dpr,
      (w / 2 - sourceState.cx * s) * dpr, (h / 2 - sourceState.cy * s) * dpr);
    sourceCtx.imageSmoothingEnabled = s < 2.5;
    sourceCtx.drawImage(img, 0, 0, drawW, drawH);
    const r = sourceState.crop;
    if (r && r[2] > 0 && r[3] > 0 && sourceState.nativeW > 0 && sourceState.nativeH > 0) {
      const rx = r[0] * drawW / sourceState.nativeW;
      const ry = r[1] * drawH / sourceState.nativeH;
      const rw = r[2] * drawW / sourceState.nativeW;
      const rh = r[3] * drawH / sourceState.nativeH;
      sourceCtx.fillStyle = 'rgba(255,214,64,0.16)';
      sourceCtx.fillRect(rx, ry, rw, rh);
      sourceCtx.strokeStyle = '#ffd640';
      sourceCtx.lineWidth = 2 / Math.max(0.01, s);
      sourceCtx.strokeRect(rx, ry, rw, rh);
    }
  }

  function fitSource() {
    if (!sourceState) return;
    const w = sourceCanvas.clientWidth || 800, h = sourceCanvas.clientHeight || 600;
    const size = sourceActualSize();
    if (size) {
      const s = Math.min((w - 36) / size.w, (h - 36) / size.h);
      sourceState.scale = clamp(s, 0.02, 12);
      sourceState.cx = size.w / 2;
      sourceState.cy = size.h / 2;
    }
    drawSource();
  }

  function actualSource() {
    if (!sourceState) return;
    const size = sourceActualSize();
    sourceState.scale = 1;
    if (size) { sourceState.cx = size.w / 2; sourceState.cy = size.h / 2; }
    drawSource();
  }

  function zoomSource(factor, clientX, clientY) {
    if (!sourceState || !factor || factor <= 0) return;
    const w = sourceCanvas.clientWidth || 800;
    const h = sourceCanvas.clientHeight || 600;
    const sx = clientX === undefined ? w / 2 : clientX;
    const sy = clientY === undefined ? h / 2 : clientY;
    const beforeX = (sx - w / 2) / sourceState.scale + sourceState.cx;
    const beforeY = (sy - h / 2) / sourceState.scale + sourceState.cy;
    sourceState.scale = clamp(sourceState.scale * factor, 0.02, 16);
    sourceState.cx = beforeX - (sx - w / 2) / sourceState.scale;
    sourceState.cy = beforeY - (sy - h / 2) / sourceState.scale;
    drawSource();
  }

  function openSourceExcursion(o, evidenceLink) {
    let effective = o;
    let anchorQuote = null;
    if (evidenceLink) {
      const resolved = evidenceLink.evidence_resolved || {};
      const evidencePage = Number.isInteger(resolved.page) ? resolved.page
        : (Number.isInteger(evidenceLink.evidence_page) ? evidenceLink.evidence_page : (o.page || 0));
      const resolvedRect = Array.isArray(resolved.rect) && resolved.rect[2] > 0 ? resolved.rect
        : (Array.isArray(resolved.region) && resolved.region[2] > 0 ? resolved.region
          : (Array.isArray(evidenceLink.evidence_region) && evidenceLink.evidence_region[2] > 0
            ? evidenceLink.evidence_region : null));
      if (evidenceLink.evidence === 'region' && resolvedRect) {
        effective = { ...o, page: evidencePage, source_rect: resolvedRect };
      } else if (evidenceLink.evidence === 'anchor') {
        anchorQuote = resolved.text || evidenceLink.evidence_quote || null;
        effective = { ...o, page: evidencePage, source_rect: resolvedRect };
      } else {
        effective = { ...o, page: evidencePage };
      }
    }
    const asset = sourceAssetFor(effective);
    const bundled = sources[o.source_path];
    if (!asset && bundled && bundled.kind === 'file' && bundled.asset) {
      // Complete, just not a page image: never an incomplete publication.
      toast(`${bundled.name || 'This source'} is bundled as a file`
            + (anchorQuote ? ` · “${String(anchorQuote).slice(0, 80)}”` : '.'));
      return false;
    }
    if (!asset) {
      reportProblem(`no inspectable page asset for source (${o.source_path || o.id})`);
      toast('This source has no inspectable page asset in the export.');
      return false;
    }
    sourceReturn = {
      cx: cam.cx, cy: cam.cy, zoom: cam.zoom, routePos, exploring,
      highlightedIds: [...highlightedIds], selectedObjectId, focusedLinkId,
    };
    sourceState = {
      o: effective, source: asset.source, asset: asset.asset,
      nativeW: asset.nativeW, nativeH: asset.nativeH,
      crop: effective.source_rect && effective.source_rect[2] > 0 ? effective.source_rect : null,
      quote: anchorQuote,
      scale: 1, cx: 1, cy: 1,
    };
    sourceName.textContent = (asset.source.name || effective.source_path)
      + (asset.source.kind === 'pdf' ? ` · page ${(effective.page || 0) + 1}` : '')
      + (anchorQuote ? ` · anchor “${String(anchorQuote).slice(0, 48)}”` : '');
    sourceOriginal.href = asset.asset;
    sourceEl.classList.remove('hidden');
    textLayer.inert = true;
    loadImage(asset.asset);
    requestAnimationFrame(() => { if (sourceState) fitSource(); });
    return true;
  }

  function closeSourceExcursion() {
    if (!sourceState) return;
    sourceEl.classList.add('hidden');
    textLayer.inert = false;
    sourceState = null;
    if (sourceReturn) {
      cam.cx = sourceReturn.cx; cam.cy = sourceReturn.cy; cam.zoom = sourceReturn.zoom;
      routePos = sourceReturn.routePos; exploring = sourceReturn.exploring;
      highlightedIds = sourceReturn.highlightedIds;
      selectedObjectId = sourceReturn.selectedObjectId;
      focusedLinkId = sourceReturn.focusedLinkId;
      sourceReturn = null;
    }
    updateHud();
    scheduleDraw();
  }

  document.getElementById('sourceBack').addEventListener('click', closeSourceExcursion);
  document.getElementById('sourceFit').addEventListener('click', fitSource);
  document.getElementById('sourceActual').addEventListener('click', actualSource);
  document.getElementById('sourceZoomOut').addEventListener('click', () => zoomSource(1 / 1.25));
  document.getElementById('sourceZoomIn').addEventListener('click', () => zoomSource(1.25));
  const srcPointers = new Map();
  let srcGesture = null;
  sourceCanvas.addEventListener('wheel', e => {
    e.preventDefault();
    if (e.ctrlKey || e.metaKey) {
      zoomSource(Math.exp(-e.deltaY * 0.002), e.clientX, e.clientY);
    } else {
      if (!sourceState) return;
      sourceState.cx += e.deltaX / sourceState.scale;
      sourceState.cy += e.deltaY / sourceState.scale;
      drawSource();
    }
  }, { passive: false });
  sourceCanvas.addEventListener('pointerdown', e => {
    if (!sourceState) return;
    sourceCanvas.setPointerCapture(e.pointerId);
    srcPointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
    if (srcPointers.size === 2) {
      const pts = [...srcPointers.values()];
      srcGesture = {
        dist: Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y) || 1,
        mx: (pts[0].x + pts[1].x) / 2, my: (pts[0].y + pts[1].y) / 2,
      };
    }
  });
  sourceCanvas.addEventListener('pointermove', e => {
    if (!sourceState || !srcPointers.has(e.pointerId)) return;
    const prev = srcPointers.get(e.pointerId);
    srcPointers.set(e.pointerId, { x: e.clientX, y: e.clientY });
    if (srcPointers.size === 2 && srcGesture) {
      const pts = [...srcPointers.values()];
      const dist = Math.hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y) || 1;
      const mx = (pts[0].x + pts[1].x) / 2, my = (pts[0].y + pts[1].y) / 2;
      zoomSource(dist / srcGesture.dist, mx, my);
      sourceState.cx -= (mx - srcGesture.mx) / sourceState.scale;
      sourceState.cy -= (my - srcGesture.my) / sourceState.scale;
      srcGesture = { dist, mx, my };
      drawSource();
    } else if (srcPointers.size === 1) {
      sourceState.cx -= (e.clientX - prev.x) / sourceState.scale;
      sourceState.cy -= (e.clientY - prev.y) / sourceState.scale;
      drawSource();
    }
  });
  const endSourcePointer = e => {
    srcPointers.delete(e.pointerId);
    if (srcPointers.size < 2) srcGesture = null;
    try { sourceCanvas.releasePointerCapture(e.pointerId); } catch (_) {}
  };
  sourceCanvas.addEventListener('pointerup', endSourcePointer);
  sourceCanvas.addEventListener('pointercancel', endSourcePointer);
  window.addEventListener('resize', () => {
    if (sourceState) { fitSource(); return; }
    resize();
  });

  let drag = null;
  function beginDrag(e) {
    if (panelOpen || sourceState) return;
    if (e.button !== undefined && e.button !== 0) return;
    e.currentTarget.setPointerCapture(e.pointerId);
    drag = { pointerId: e.pointerId, x: e.clientX, y: e.clientY,
             startX: e.clientX, startY: e.clientY, moved: false,
             pointerType: e.pointerType || 'mouse' };
  }
  function moveDrag(e) {
    if (!drag || drag.pointerId !== e.pointerId) return;
    if (!drag.moved
        && Math.hypot(e.clientX - drag.startX, e.clientY - drag.startY) > 6) {
      drag.moved = true;
      if (views.length) exploring = true;
      clearFocus();
      updateHud();
    }
    if (!drag.moved) return;
    const s = scale() || 1;
    cam.cx -= (e.clientX - drag.x) / s;
    cam.cy -= (e.clientY - drag.y) / s;
    drag.x = e.clientX; drag.y = e.clientY;
    scheduleDraw();
  }
  function endDrag(e) {
    if (!drag || drag.pointerId !== e.pointerId) return;
    const wasTap = !drag.moved;
    drag = null;
    try { e.currentTarget.releasePointerCapture(e.pointerId); } catch (_) {}
    if (wasTap) handleCanvasTap(e);
  }
  function cancelDrag(e) {
    if (drag && drag.pointerId === e.pointerId) drag = null;
  }
  stageEl.addEventListener('pointerdown', beginDrag);
  stageEl.addEventListener('pointermove', moveDrag);
  stageEl.addEventListener('pointerup', endDrag);
  stageEl.addEventListener('pointercancel', cancelDrag);

  // Over prose a finger still pans (a long press selects), while a mouse drag
  // selects text. A plain click that neither made nor cleared a selection acts
  // on the object underneath, as it does on the stage.
  const hasSelection = () => {
    const selection = window.getSelection();
    return !!selection && !selection.isCollapsed;
  };
  let textPress = null;
  textLayer.addEventListener('pointerdown', e => {
    if (e.pointerType === 'touch') { beginDrag(e); return; }
    if (e.button === 0) {
      textPress = { x: e.clientX, y: e.clientY, selected: hasSelection() };
    }
  });
  textLayer.addEventListener('pointermove', moveDrag);
  textLayer.addEventListener('pointercancel', e => { textPress = null; cancelDrag(e); });
  textLayer.addEventListener('pointerup', e => {
    if (e.pointerType === 'touch') { endDrag(e); return; }
    const press = textPress;
    textPress = null;
    if (!press || press.selected || hasSelection()
        || Math.hypot(e.clientX - press.x, e.clientY - press.y) > 6) return;
    handleCanvasTap(e);
  });

  function handleCanvasTap(e) {
    if (panelOpen || sourceState) return;
    const now = performance.now();
    // Double-click/tap is detected against the first tap's screen point, even
    // if that first tap revealed a support link and framed the pair (moving
    // the camera beneath the pointer before the second tap).
    if (lastTap.id && (now - lastTap.time) < 360
        && Math.hypot(e.clientX - lastTap.x, e.clientY - lastTap.y) < 8) {
      const previous = (work.objects || []).find(o => o.id === lastTap.id);
      if (previous && previous.kind === 'source') {
        lastTap = { time: 0, id: '', x: 0, y: 0 };
        const linked = (work.links || []).find(l => l.to === previous.id && l.evidence_verified);
        if (openSourceExcursion(previous, linked)) return;
      }
    }
    const [wx, wy] = screenToWorld(e.clientX, e.clientY);
    const hitLink = linkAtWorld(wx, wy);
    if (hitLink) {
      const obj = (work.objects || []).find(o => o.id === hitLink.from);
      if (obj) activateLinkForObject(obj);
      return;
    }
    const obj = objectAtWorld(wx, wy);
    if (!obj) {
      clearFocus();
      scheduleDraw();
      return;
    }
    const doubleTap = lastTap.id === obj.id && (now - lastTap.time) < 360;
    lastTap = { time: now, id: obj.id, x: e.clientX, y: e.clientY };
    if (obj.kind === 'source' && doubleTap) {
      if (openSourceExcursion(obj)) return;
    }
    const links = linksForObject(obj.id);
    if (links.length && activateLinkForObject(obj)) return;
    if (obj.kind === 'source') {
      openSourceExcursion(obj);
      return;
    }
    selectedObjectId = obj.id;
    highlightedIds = [obj.id];
    scheduleDraw();
    const what = (obj.kind === 'text' || obj.kind === 'label') ? 'Text'
      : obj.kind === 'visual' ? 'Structured visual' : 'Object';
    toast(`${what} — inspect its native construction from Construction.`);
  }

  document.getElementById('prevBtn').addEventListener('click', prevRouteView);
  document.getElementById('nextBtn').addEventListener('click', nextRouteView);
  document.getElementById('overviewBtn').addEventListener('click', overview);
  freeBtn.addEventListener('click', () => {
    if (!views.length) return;
    if (exploring) resumeRoute();
    else {
      exploring = true;
      highlightFocusClear();
      updateHud();
      scheduleDraw();
    }
  });
  function highlightFocusClear() {
    highlightedIds = [];
    focusedLinkId = '';
  }

  // ---- Reader process / construction excursion ----
  function saveCamera() {
    if (panelOpen) return;
    savedState = { cx: cam.cx, cy: cam.cy, zoom: cam.zoom, routePos, exploring };
  }
  function restoreCamera() {
    if (!savedState) return;
    cam.cx = savedState.cx; cam.cy = savedState.cy; cam.zoom = savedState.zoom;
    routePos = savedState.routePos; exploring = savedState.exploring;
    savedState = null;
    updateHud(); scheduleDraw();
  }
  function openPanel(title) {
    saveCamera();
    panelOpen = true;
    selectedObjectId = null;
    panel.classList.remove('hidden');
    panelTitle.textContent = title;
    panelBody.innerHTML = '';
  }
  function closePanel() {
    panel.classList.add('hidden');
    panelOpen = false;
    panelBody.innerHTML = '';
    restoreCamera();
  }
  document.getElementById('backBtn').addEventListener('click', closePanel);
  window.addEventListener('keydown', e => {
    if (e.key === 'Escape') {
      if (sourceState) { closeSourceExcursion(); e.preventDefault(); return; }
      if (panelOpen) { closePanel(); e.preventDefault(); return; }
      if (exploring && views.length) { resumeRoute(); e.preventDefault(); }
      return;
    }
    if (sourceState || panelOpen) return;
    if (e.key === 'PageDown' || (e.key === ' ' && !e.target.closest('button, a, input'))) {
      nextRouteView(); e.preventDefault();
    } else if (e.key === 'PageUp') {
      prevRouteView(); e.preventDefault();
    } else if (e.key === 'Home' && views.length) {
      goToRouteView(0); e.preventDefault();
    } else if (e.key === 'End' && views.length) {
      goToRouteView(views.length - 1); e.preventDefault();
    }
  });

  function addPreview(parent, scene, fitRect, opts = {}) {
    const canvas = document.createElement('canvas');
    canvas.className = 'preview';
    parent.appendChild(canvas);
    const context = canvas.getContext('2d');
    const fit = () => {
      const w = canvas.clientWidth || 500, h = canvas.clientHeight || 280;
      const camera = { cx: fitRect.x + fitRect.w / 2, cy: fitRect.y + fitRect.h / 2,
                       zoom: fitZoomFor(scene, fitRect, w, h) };
      drawScene(canvas, context, scene, camera, opts);
    };
    requestAnimationFrame(fit);
    return canvas;
  }
  function fitRectOfWork(scene) {
    let minX = 0, minY = 0, maxX = 1080, maxY = workHeight(scene);
    return { x: 0, y: 0, w: 1080, h: maxY };
  }
  function groupPreview(live, alt, selected) {
    const payload = alt.payload || {};
    const frameArr = alt.frame || [0, 0, 320, 220];
    const frame = { x: frameArr[0], y: frameArr[1], w: frameArr[2], h: frameArr[3] };
    let objects = [], links = [], origin = [0, 0];
    if (selected) {
      const group = (live.groups || []).find(g => g.id === alt.group_id);
      if (!group) return null;
      const ids = new Set(group.objects || []);
      objects = (live.objects || []).filter(o => ids.has(o.id)).map(o => ({ ...o }));
      if (!objects.length) return null;
      let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
      for (const o of objects) {
        const b = worldBox(o);
        minX = Math.min(minX, b.x); minY = Math.min(minY, b.y);
        maxX = Math.max(maxX, b.x + b.w); maxY = Math.max(maxY, b.y + b.h);
      }
      if (Number.isFinite(minX)) origin = [minX, minY];
      const linkIds = new Set(group.links || []);
      links = (live.links || []).filter(l => linkIds.has(l.id) || (ids.has(l.from) && ids.has(l.to))).map(l => ({ ...l }));
    } else {
      objects = (payload.objects || []).map(o => ({ ...o }));
      links = (payload.links || []).map(l => ({ ...l }));
      if (!objects.length) return null;
    }
    const offsetX = 540 - (frame.x + frame.w / 2);
    const offsetY = 320 - (frame.y + frame.h / 2);
    const scene = { objects: objects.map(o => ({
      ...o,
      x: (o.x || 0) - origin[0] + offsetX,
      y: (o.y || 0) - origin[1] + offsetY,
    })), links, views: [], groups: [] };
    return { scene, fitRect: { x: frame.x + offsetX, y: frame.y + offsetY, w: frame.w, h: frame.h } };
  }

  function showProcessList() {
    panelTitle.textContent = 'Process';
    panelBody.innerHTML = '';
    const hStages = document.createElement('h3');
    hStages.textContent = 'Stages';
    panelBody.appendChild(hStages);
    if (!stages.length) {
      const p = document.createElement('p'); p.className = 'muted';
      p.textContent = 'No stages were selected for presentation.';
      panelBody.appendChild(p);
    }
    for (const stage of stages) {
      const button = document.createElement('button');
      button.className = 'item';
      button.type = 'button';
      button.textContent = stage.name || 'Stage';
      const small = document.createElement('small');
      small.textContent = (stage.role || 'process') + (stage.decision ? ' — ' + stage.decision : '');
      button.appendChild(small);
      button.addEventListener('click', () => showStage(stage));
      panelBody.appendChild(button);
    }
    const hAlts = document.createElement('h3');
    hAlts.textContent = 'Alternatives';
    panelBody.appendChild(hAlts);
    if (!alternatives.length) {
      const p = document.createElement('p'); p.className = 'muted';
      p.textContent = 'No rejected or exploratory alternatives were selected for presentation.';
      panelBody.appendChild(p);
    }
    for (const alt of alternatives) {
      const button = document.createElement('button');
      button.className = 'item';
      button.type = 'button';
      button.textContent = alt.name || 'Alternative';
      const small = document.createElement('small');
      small.textContent = (alt.status || 'rejected') + (alt.decision ? ' — ' + alt.decision : '');
      button.appendChild(small);
      button.addEventListener('click', () => showAlternative(alt));
      panelBody.appendChild(button);
    }
  }
  function showStage(stage) {
    panelTitle.textContent = 'Stage · ' + (stage.name || 'Stage');
    panelBody.innerHTML = '';
    const back = document.createElement('button');
    back.type = 'button'; back.className = 'back-link'; back.textContent = '← All process items';
    back.addEventListener('click', showProcessList);
    panelBody.appendChild(back);
    if (stage.decision) {
      const d = document.createElement('div'); d.className = 'decision'; d.textContent = stage.decision;
      panelBody.appendChild(d);
    }
    const meta = document.createElement('p'); meta.className = 'muted';
    meta.textContent = `${stage.role || 'process'} · retained ${stage.created || ''}`;
    panelBody.appendChild(meta);
    if (!stage.work) {
      const p = document.createElement('p'); p.className = 'muted';
      p.textContent = 'This stage snapshot is unavailable.';
      panelBody.appendChild(p);
      return;
    }
    addPreview(panelBody, stage.work, fitRectOfWork(stage.work));
  }
  function showAlternative(alt) {
    panelTitle.textContent = 'Alternative · ' + (alt.name || 'Alternative');
    panelBody.innerHTML = '';
    const back = document.createElement('button');
    back.type = 'button'; back.className = 'back-link'; back.textContent = '← All process items';
    back.addEventListener('click', showProcessList);
    panelBody.appendChild(back);
    const decision = document.createElement('div'); decision.className = 'decision';
    decision.textContent = alt.decision || 'No author explanation was recorded for this alternative.';
    panelBody.appendChild(decision);
    const selected = groupPreview(work, alt, true);
    const retained = groupPreview(work, alt, false);
    if (!retained) {
      const p = document.createElement('p'); p.className = 'muted';
      p.textContent = 'The retained alternative snapshot is unavailable in this export.';
      panelBody.appendChild(p);
      return;
    }
    const wrap = document.createElement('div'); wrap.className = 'compare';
    const addPane = (title, preview, missingText) => {
      const figure = document.createElement('figure');
      const caption = document.createElement('figcaption');
      caption.textContent = title;
      figure.appendChild(caption);
      if (!preview) {
        const p = document.createElement('p'); p.className = 'muted';
        p.textContent = missingText;
        figure.appendChild(p);
      } else {
        const canvas = document.createElement('canvas');
        canvas.className = 'preview';
        figure.appendChild(canvas);
        const context = canvas.getContext('2d');
        requestAnimationFrame(() => {
          const w = canvas.clientWidth || 500, h = canvas.clientHeight || 280;
          const camera = { cx: preview.fitRect.x + preview.fitRect.w / 2,
                           cy: preview.fitRect.y + preview.fitRect.h / 2,
                           zoom: fitZoomFor(preview.scene, preview.fitRect, w, h) };
          drawScene(canvas, context, preview.scene, camera);
        });
      }
      wrap.appendChild(figure);
    };
    addPane('Selected (live group)', selected,
            'The live selected group was deleted from the Work. The retained alternative below remains inspectable.');
    addPane((alt.status || 'rejected') + ' · ' + (alt.name || 'alternative'), retained, '');
    panelBody.appendChild(wrap);
  }
  function constructionList() {
    openPanel('Construction');
    panelBody.innerHTML = '';
    const hint = document.createElement('p'); hint.className = 'muted';
    hint.textContent = 'Native construction of the current Work. Click an object to inspect it.';
    panelBody.appendChild(hint);
    for (const o of work.objects || []) {
      const button = document.createElement('button');
      button.type = 'button'; button.className = 'item';
      const pack = { ...o };
      const b = worldBox(o);
      const group = (work.groups || []).find(g => (g.objects || []).includes(o.id));
      const links = (work.links || []).filter(l => l.from === o.id || l.to === o.id);
      let title = o.kind;
      let detail = `${Math.round(b.w)}×${Math.round(b.h)} at (${Math.round(b.x)}, ${Math.round(b.y)})`;
      if (o.kind === 'text' || o.kind === 'label') { title = `“${(o.text || '').slice(0, 60)}”`; detail = `${o.kind} · ${detail}`; }
      else if (o.kind === 'source') { title = `Live source · ${(sources[o.source_path] || {}).name || o.source_path}`; detail = `page ${(o.page || 0) + 1}` + (o.source_rect ? ` · region ${o.source_rect.join(', ')}` : ' · whole source') + (o.mask && o.mask !== 'none' ? ' · mask ' + o.mask : '') + (o.grayscale ? ' · grayscale' : ''); }
      else if (o.kind === 'visual') { title = `Structured visual · ${o.visual_kind}`; detail = `data: ${Object.keys(o.data || {}).join(', ')} · recipe: ${Object.keys(o.recipe || {}).join(', ')}`; }
      else if (o.kind === 'shape') { title = `Vector shape · ${o.shape}`; detail += o.stroke_width ? ` · stroke ${o.stroke_width}` : ''; }
      else if (o.kind === 'drawing') { title = (o.canvas_board ? 'Canvas ink board · ' : 'Native drawing · ') + `${(o.strokes || []).length} strokes`; }
      else if (o.kind === 'connector') { title = 'Connector'; detail = o.from_id ? `${o.from_id} → ${o.to_id}` : 'free points'; }
      if (rotationOf(o)) detail += ` · turned ${rotationOf(o)}°`;
      button.textContent = title;
      const small = document.createElement('small');
      small.textContent = detail + (group ? ' · group ' + (group.name || group.id) : '') + (links.length ? ' · ' + links.map(l => l.label || 'supports').join(', ') : '');
      button.appendChild(small);
      button.addEventListener('click', () => {
        selectedObjectId = o.id;
        const rect = { x: b.x - 40, y: b.y - 40, w: b.w + 80, h: b.h + 80 };
        const W = viewportWidth(), H = viewportHeight();
        cam.cx = rect.x + rect.w / 2; cam.cy = rect.y + rect.h / 2;
        cam.zoom = fitZoomFor(work, rect, W, H);
        exploring = true;
        updateHud(); scheduleDraw();
      });
      panelBody.appendChild(button);
    }
  }
  document.getElementById('processBtn').addEventListener('click', () => {
    openPanel('Process');
    showProcessList();
  });
  document.getElementById('constructionBtn').addEventListener('click', constructionList);

  buildTextLayer();

  // Initial layout / camera.
  requestAnimationFrame(() => {
    resize();
    resetCamera();
    console.log('myelin canvas reader ready:', {
      objects: (work.objects || []).length,
      stages: stages.length,
      alternatives: alternatives.length,
    });
  });
})();
