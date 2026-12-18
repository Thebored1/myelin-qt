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
  const ctx = stageEl.getContext('2d');
  const panel = document.getElementById('panel');
  const panelTitle = document.getElementById('panelTitle');
  const panelBody = document.getElementById('panelBody');
  const routeLabel = document.getElementById('routeLabel');
  const freeBtn = document.getElementById('freeBtn');
  const titleEl = document.getElementById('title');
  titleEl.textContent = work.title || 'Untitled canvas';

  const images = {};
  function loadImage(url) {
    if (!url || images[url]) return;
    const img = new Image();
    img.onload = () => scheduleDraw();
    img.onerror = () => { img.failed = true; scheduleDraw(); };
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
  function workHeight(w) {
    let bottom = 1440;
    for (const o of w.objects || []) bottom = Math.max(bottom, (o.y || 0) + (o.h || 0) + 160);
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
  function applyRoute() {
    if (!views.length) return;
    const n = views.length;
    const pos = clamp(routePos, 0, n - 1);
    const i = Math.min(Math.floor(pos), n - 1);
    const j = Math.min(i + 1, n - 1);
    const f = pos - i;
    const a = views[i], b = views[j];
    cam.cx = lerp(a.center_x, b.center_x, f);
    cam.cy = lerp(a.center_y, b.center_y, f);
    cam.zoom = clamp(Math.exp(lerp(Math.log(a.zoom || 1), Math.log(b.zoom || 1), f)), 0.25, 6);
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
    routePos = Math.round(clamp(routePos, 0, views.length - 1));
    applyRoute();
  }
  function updateHud() {
    if (views.length) {
      const shown = clamp(Math.round(routePos) + 1, 1, views.length);
      routeLabel.textContent = exploring
        ? `Exploring · view ${shown} / ${views.length}`
        : `View ${shown} / ${views.length} · scroll to move · drag to explore`;
    } else {
      routeLabel.textContent = 'Canvas';
    }
    freeBtn.textContent = exploring && views.length ? 'Return to route' : 'Free inspect';
    freeBtn.disabled = views.length === 0;
  }

  function parseColor(value, fallback) {
    if (!value) return fallback || null;
    return value;
  }
  function wrapLines(text, maxWidth) {
    const lines = [];
    for (const raw of String(text || '').split('\n')) {
      const words = raw.split(/\s+/).filter(Boolean);
      if (!words.length) { lines.push(''); continue; }
      let line = words[0];
      for (let i = 1; i < words.length; ++i) {
        const test = line + ' ' + words[i];
        if (ctx.measureText(test).width <= maxWidth) line = test;
        else { lines.push(line); line = words[i]; }
      }
      lines.push(line);
    }
    return lines;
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
    const offset = callout ? 30 : 0;
    const size = Math.max(8, o.font_size || 28);
    ctx.font = `${o.italic ? 'italic ' : ''}${o.bold ? 'bold ' : ''}${size}px Inter, system-ui, sans-serif`;
    ctx.fillStyle = '#e5e5e5';
    ctx.textBaseline = 'top';
    ctx.textAlign = o.align === 1 ? 'center' : o.align === 2 ? 'right' : 'left';
    const maxW = Math.max(20, b.w - offset);
    const lines = wrapLines(o.text || '', maxW);
    const lineH = size * 1.35;
    const x = b.x + offset + (o.align === 1 ? maxW / 2 : o.align === 2 ? maxW : 0);
    lines.forEach((line, i) => ctx.fillText(line, x, b.y + i * lineH));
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
      ctx.font = `bold ${Math.max(8, radius * 1.15)}px ui-monospace, monospace`;
      ctx.fillText(String(o.callout), cx, cy - radius * 0.6);
    }
  }
  function drawShapeObject(o) {
    const b = objectBox(o);
    const fill = parseColor(o.fill, 'transparent');
    const stroke = parseColor(o.stroke, '#93a9d2');
    ctx.lineWidth = Math.max(0.5, o.stroke_width || 2);
    ctx.lineCap = 'round';
    ctx.lineJoin = 'round';
    ctx.fillStyle = fill || 'transparent';
    ctx.strokeStyle = stroke || '#93a9d2';
    const shape = o.shape || 'rect';
    if (shape === 'line' || shape === 'arrow') {
      const pts = o.points && o.points.length >= 2 ? o.points : [{}, {}];
      const first = pts[0], last = pts[pts.length - 1];
      const from = { x: o.x + (first.x || 0) * o.w, y: o.y + (first.y === undefined ? 0.5 : first.y) * o.h };
      const to = { x: o.x + (last.x === undefined ? 1 : last.x) * o.w, y: o.y + (last.y === undefined ? 0.5 : last.y) * o.h };
      ctx.beginPath(); ctx.moveTo(from.x, from.y); ctx.lineTo(to.x, to.y); ctx.stroke();
      if (shape === 'arrow') { ctx.fillStyle = stroke; drawArrowHead(ctx, [from.x, from.y], [to.x, to.y], 10); }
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
    if (stroke && shape !== 'frame') ctx.stroke();
    else if (stroke) ctx.stroke();
  }
  function drawVisualObject(o) {
    const b = objectBox(o);
    const d = o.data || {};
    const accent = '#93a9d2';
    ctx.save();
    ctx.strokeStyle = '#4a4a4a';
    ctx.lineWidth = 1;
    ctx.strokeRect(b.x, b.y, b.w, b.h);
    ctx.font = `${Math.max(9, Math.min(14, b.h * 0.07))}px Inter, system-ui, sans-serif`;
    ctx.fillStyle = '#a3a3a3';
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    const kind = o.visual_kind || '';
    if (kind === 'timeline') {
      const events = d.events || [];
      const y = b.y + b.h * 0.55;
      ctx.beginPath(); ctx.moveTo(b.x + 18, y); ctx.lineTo(b.x + b.w - 18, y); ctx.strokeStyle = '#4a4a4a'; ctx.stroke();
      events.forEach((e, i) => {
        const x = events.length > 1 ? b.x + 24 + i * (b.w - 48) / (events.length - 1) : b.x + b.w / 2;
        ctx.beginPath(); ctx.arc(x, y, 5, 0, Math.PI * 2); ctx.fillStyle = accent; ctx.fill();
        ctx.fillStyle = '#a3a3a3';
        ctx.textAlign = 'center';
        ctx.fillText(String(e.at || ''), x, y - 16);
        ctx.fillText(String(e.label || '').slice(0, 18), x, y + 18);
      });
    } else if (kind === 'matrix') {
      const rows = d.rows || [], cols = d.columns || [], vals = d.values || [];
      if (rows.length && cols.length) {
        const x0 = b.x + 54, y0 = b.y + 28, cw = (b.w - 68) / cols.length, ch = (b.h - 44) / rows.length;
        rows.forEach((r, ri) => {
          ctx.fillStyle = '#a3a3a3'; ctx.textAlign = 'right'; ctx.fillText(String(r), x0 - 6, y0 + (ri + 0.5) * ch);
          cols.forEach((c, ci) => {
            const v = Math.max(0, Math.min(1, Number((vals[ri] || [])[ci] || 0)));
            ctx.fillStyle = `rgba(147,169,210,${0.15 + 0.75 * v})`;
            ctx.fillRect(x0 + ci * cw + 2, y0 + ri * ch + 2, cw - 4, ch - 4);
          });
        });
        cols.forEach((c, ci) => { ctx.fillStyle = '#a3a3a3'; ctx.textAlign = 'center'; ctx.fillText(String(c), x0 + (ci + 0.5) * cw, y0 - 10); });
      }
    } else if (kind === 'radar') {
      const axes = d.axes || [], series = d.series || [];
      const cx = b.x + b.w / 2, cy = b.y + b.h / 2, r = Math.min(b.w, b.h) * 0.34;
      for (let ring = 1; ring <= 3; ++ring) {
        ctx.beginPath();
        axes.forEach((_, i) => {
          const a = -Math.PI / 2 + 2 * Math.PI * i / Math.max(1, axes.length);
          const x = cx + Math.cos(a) * r * ring / 3, y = cy + Math.sin(a) * r * ring / 3;
          if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
        });
        ctx.closePath(); ctx.strokeStyle = '#3c3c3c'; ctx.stroke();
      }
      axes.forEach((label, i) => {
        const a = -Math.PI / 2 + 2 * Math.PI * i / Math.max(1, axes.length);
        ctx.fillStyle = '#a3a3a3'; ctx.textAlign = 'center';
        ctx.fillText(String(label), cx + Math.cos(a) * r * 1.25, cy + Math.sin(a) * r * 1.25);
      });
      series.forEach((s, si) => {
        const values = s.values || [];
        ctx.beginPath();
        values.forEach((v, i) => {
          const a = -Math.PI / 2 + 2 * Math.PI * i / Math.max(1, axes.length);
          const rr = r * Math.max(0, Math.min(1, Number(v) / 5));
          const x = cx + Math.cos(a) * rr, y = cy + Math.sin(a) * rr;
          if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
        });
        ctx.closePath();
        ctx.strokeStyle = si === 0 ? accent : '#c792ea'; ctx.lineWidth = 1.5; ctx.stroke();
      });
    } else if (kind === 'map') {
      const bounds = d.bounds || [0, 0, 10, 10];
      const features = d.features || [];
      const sx = b.w / Math.max(0.01, bounds[2]), sy = b.h / Math.max(0.01, bounds[3]);
      features.forEach((f, fi) => {
        const polys = f.polygons || [];
        const v = Math.max(0, Math.min(1, Number(f.value) || 0));
        polys.forEach(poly => {
          ctx.beginPath();
          poly.forEach((p, i) => {
            const x = b.x + (p[0] - bounds[0]) * sx, y = b.y + (p[1] - bounds[1]) * sy;
            if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
          });
          ctx.closePath();
          ctx.fillStyle = `rgba(147,169,210,${0.15 + 0.55 * v})`; ctx.fill();
          ctx.strokeStyle = fi % 2 ? '#c792ea' : accent; ctx.lineWidth = 1; ctx.stroke();
        });
      });
    } else if (kind === 'relations') {
      const nodes = d.nodes || [], edges = d.edges || [];
      const pos = {};
      nodes.forEach(n => { pos[n.id] = [b.x + (n.x || 0.5) * b.w, b.y + (n.y || 0.5) * b.h]; });
      edges.forEach(e => {
        const a = pos[e.from], c = pos[e.to]; if (!a || !c) return;
        ctx.beginPath(); ctx.moveTo(a[0], a[1]); ctx.lineTo(c[0], c[1]);
        ctx.strokeStyle = '#4a4a4a'; ctx.setLineDash([4, 3]); ctx.stroke(); ctx.setLineDash([]);
        if (e.label) { ctx.fillStyle = '#737373'; ctx.textAlign = 'center'; ctx.fillText(String(e.label), (a[0] + c[0]) / 2, (a[1] + c[1]) / 2 - 5); }
      });
      nodes.forEach(n => {
        const p = pos[n.id];
        ctx.beginPath(); ctx.arc(p[0], p[1], 16, 0, Math.PI * 2);
        ctx.fillStyle = '#262626'; ctx.fill(); ctx.strokeStyle = accent; ctx.stroke();
        ctx.fillStyle = '#e5e5e5'; ctx.textAlign = 'center';
        ctx.fillText(String(n.label || n.id || '').slice(0, 12), p[0], p[1]);
      });
    } else {
      ctx.fillStyle = '#a3a3a3'; ctx.textAlign = 'center';
      ctx.fillText(kind || 'visual', b.x + b.w / 2, b.y + b.h / 2);
    }
    ctx.restore();
  }
  function drawSourceObject(o) {
    const b = objectBox(o);
    const source = sources[o.source_path];
    let url = null, nativeW = 0, nativeH = 0;
    if (source) {
      if (source.kind === 'pdf') {
        const pageInfo = source.pages && source.pages[String(o.page || 0)];
        if (pageInfo) { url = pageInfo.asset; nativeW = pageInfo.width; nativeH = pageInfo.height; }
      } else if (source.kind === 'image') {
        url = source.asset; nativeW = source.width; nativeH = source.height;
      }
    }
    const img = url ? images[url] : null;
    if (img && img.complete && img.naturalWidth > 0) {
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
    } else {
      ctx.fillStyle = '#2c2c2c'; ctx.fillRect(b.x, b.y, b.w, b.h);
      ctx.strokeStyle = '#424242'; ctx.strokeRect(b.x, b.y, b.w, b.h);
      ctx.fillStyle = '#a3a3a3'; ctx.textAlign = 'center'; ctx.textBaseline = 'middle';
      ctx.font = `13px Inter, system-ui, sans-serif`;
      const name = source && source.name ? source.name : (o.source_path || 'source');
      ctx.fillText(name + (source && source.kind === 'pdf' ? ' · p.' + ((o.page || 0) + 1) : ''), b.x + b.w / 2, b.y + b.h / 2);
    }
  }
  function drawConnectorObject(o, boxes) {
    const b = objectBox(o);
    let from = null, to = null;
    const fromBox = boxes[o.from_id], toBox = boxes[o.to_id];
    if (fromBox && toBox) {
      const fp = o.from_port || [0.5, 0.5], tp = o.to_port || [0.5, 0.5];
      from = [fromBox.x + fp[0] * fromBox.w, fromBox.y + fp[1] * fromBox.h];
      to = [toBox.x + tp[0] * toBox.w, toBox.y + tp[1] * toBox.h];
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
      boxes[o.id] = objectBox(o);
    }
    for (const o of scene.objects || []) {
      const b = objectBox(o);
      context.save();
      if ((o.opacity === undefined ? 1 : o.opacity) < 0.999) context.globalAlpha *= Math.max(0, o.opacity);
      applyMask(o, b);
      if (o.kind === 'text' || o.kind === 'label') drawTextObject(o);
      else if (o.kind === 'source') drawSourceObject(o);
      else if (o.kind === 'shape') drawShapeObject(o);
      else if (o.kind === 'connector') drawConnectorObject(o, boxes);
      else if (o.kind === 'visual') drawVisualObject(o);
      context.restore();
    }
    // Shared link curves.
    context.save();
    for (const link of scene.links || []) {
      const a = boxes[link.from], b = boxes[link.to];
      if (!a || !b) continue;
      const start = [a.x + a.w / 2, a.y + a.h / 2];
      const finish = [b.x + b.w / 2, b.y + b.h / 2];
      const dx = finish[0] - start[0], dy = finish[1] - start[1];
      const len = Math.hypot(dx, dy);
      if (len < 0.01) continue;
      const nx = dy / len, ny = -dx / len;
      const control = [(start[0] + finish[0]) / 2 + nx * 34, (start[1] + finish[1]) / 2 + ny * 34];
      context.strokeStyle = '#93a9d2'; context.lineWidth = 1.6; context.setLineDash([6, 5]);
      context.beginPath(); context.moveTo(start[0], start[1]);
      context.quadraticCurveTo(control[0], control[1], finish[0], finish[1]);
      context.stroke(); context.setLineDash([]);
      context.fillStyle = '#93a9d2';
      drawArrowHead(context, control, finish, 10);
      const mid = [(start[0] + 2 * control[0] + finish[0]) / 4, (start[1] + 2 * control[1] + finish[1]) / 4];
      context.font = `11px Inter, system-ui, sans-serif`;
      const label = link.label || 'supports';
      const tw = context.measureText(label).width + 14;
      context.fillStyle = 'rgba(20,20,20,0.9)';
      context.fillRect(mid[0] - tw / 2, mid[1] - 10, tw, 20);
      context.fillStyle = '#a3a3a3'; context.textAlign = 'center'; context.textBaseline = 'middle';
      context.fillText(label, mid[0], mid[1]);
    }
    if (opts.selectedId && boxes[opts.selectedId]) {
      const b = boxes[opts.selectedId];
      context.strokeStyle = '#93a9d2'; context.lineWidth = 1.5 / Math.max(0.01, s);
      context.strokeRect(b.x - 2 / s, b.y - 2 / s, b.w + 4 / s, b.h + 4 / s);
    }
    context.restore();
  }

  let drawPending = false;
  function scheduleDraw() {
    if (drawPending) return;
    drawPending = true;
    requestAnimationFrame(() => {
      drawPending = false;
      drawScene(stageEl, ctx, work, cam, { selectedId: selectedObjectId });
    });
  }
  function redrawNow() {
    drawScene(stageEl, ctx, work, cam, { selectedId: selectedObjectId });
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
  window.addEventListener('resize', resize);

  stageEl.addEventListener('wheel', e => {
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
  }, { passive: false });

  let drag = null;
  stageEl.addEventListener('pointerdown', e => {
    if (e.button !== undefined && e.button !== 0) return;
    stageEl.setPointerCapture(e.pointerId);
    drag = { x: e.clientX, y: e.clientY };
    if (views.length) { exploring = true; updateHud(); }
  });
  stageEl.addEventListener('pointermove', e => {
    if (!drag) return;
    const s = scale() || 1;
    cam.cx -= (e.clientX - drag.x) / s;
    cam.cy -= (e.clientY - drag.y) / s;
    drag.x = e.clientX; drag.y = e.clientY;
    scheduleDraw();
  });
  const endDrag = e => {
    if (!drag) return;
    drag = null;
    try { stageEl.releasePointerCapture(e.pointerId); } catch (_) {}
  };
  stageEl.addEventListener('pointerup', endDrag);
  stageEl.addEventListener('pointercancel', endDrag);

  document.getElementById('overviewBtn').addEventListener('click', overview);
  freeBtn.addEventListener('click', () => {
    if (!views.length) return;
    if (exploring) resumeRoute(); else { exploring = true; updateHud(); scheduleDraw(); }
  });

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
  window.addEventListener('keydown', e => { if (e.key === 'Escape' && panelOpen) closePanel(); });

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
        minX = Math.min(minX, o.x || 0); minY = Math.min(minY, o.y || 0);
        maxX = Math.max(maxX, (o.x || 0) + (o.w || 0)); maxY = Math.max(maxY, (o.y || 0) + (o.h || 0));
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
    if (!selected || !retained) {
      const p = document.createElement('p'); p.className = 'muted';
      p.textContent = 'The live selected group for this alternative is no longer present.';
      panelBody.appendChild(p);
      return;
    }
    const wrap = document.createElement('div'); wrap.className = 'compare';
    for (const [title, preview] of [
      ['Selected (live group)', selected],
      [(alt.status || 'rejected') + ' · ' + (alt.name || 'alternative'), retained],
    ]) {
      const figure = document.createElement('figure');
      const caption = document.createElement('figcaption');
      caption.textContent = title;
      figure.appendChild(caption);
      const canvas = document.createElement('canvas');
      canvas.className = 'preview';
      figure.appendChild(canvas);
      wrap.appendChild(figure);
      const context = canvas.getContext('2d');
      requestAnimationFrame(() => {
        const w = canvas.clientWidth || 500, h = canvas.clientHeight || 280;
        const camera = { cx: preview.fitRect.x + preview.fitRect.w / 2,
                         cy: preview.fitRect.y + preview.fitRect.h / 2,
                         zoom: fitZoomFor(preview.scene, preview.fitRect, w, h) };
        drawScene(canvas, context, preview.scene, camera);
      });
    }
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
      const b = objectBox(o);
      const group = (work.groups || []).find(g => (g.objects || []).includes(o.id));
      const links = (work.links || []).filter(l => l.from === o.id || l.to === o.id);
      let title = o.kind;
      let detail = `${Math.round(b.w)}×${Math.round(b.h)} at (${Math.round(b.x)}, ${Math.round(b.y)})`;
      if (o.kind === 'text' || o.kind === 'label') { title = `“${(o.text || '').slice(0, 60)}”`; detail = `${o.kind} · ${detail}`; }
      else if (o.kind === 'source') { title = `Live source · ${(sources[o.source_path] || {}).name || o.source_path}`; detail = `page ${(o.page || 0) + 1}` + (o.source_rect ? ` · region ${o.source_rect.join(', ')}` : ' · whole source') + (o.mask && o.mask !== 'none' ? ' · mask ' + o.mask : '') + (o.grayscale ? ' · grayscale' : ''); }
      else if (o.kind === 'visual') { title = `Structured visual · ${o.visual_kind}`; detail = `data: ${Object.keys(o.data || {}).join(', ')} · recipe: ${Object.keys(o.recipe || {}).join(', ')}`; }
      else if (o.kind === 'shape') { title = `Vector shape · ${o.shape}`; detail += o.stroke_width ? ` · stroke ${o.stroke_width}` : ''; }
      else if (o.kind === 'connector') { title = 'Connector'; detail = o.from_id ? `${o.from_id} → ${o.to_id}` : 'free points'; }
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
