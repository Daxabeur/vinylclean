"use strict";
// VinylClean Studio — page. The document (what the user decided) lives here; the
// program computes the sound, the drawings and the files. Original work.
const $ = id => document.getElementById(id), KEY = new URLSearchParams(location.search).get("k") || "";
const EL = (tag, props = {}, ...kids) => {
  const e = document.createElement(tag);
  for (const [k, v] of Object.entries(props)) {
    if (v === undefined || v === null) continue;
    if (k === "class") e.className = v; else if (k.startsWith("on")) e.addEventListener(k.slice(2), v);
    else if (k in e && k !== "list" && k !== "style") e[k] = v; else e.setAttribute(k, v);
  }
  for (const c of kids.flat()) if (c !== null && c !== undefined && c !== false) e.append(c);
  return e;
};
const SVG = (d, s = 20) => { const e = document.createElementNS("http://www.w3.org/2000/svg", "svg"); e.setAttribute("viewBox", "0 0 20 20"); e.setAttribute("width", s); e.setAttribute("height", s); e.setAttribute("aria-hidden", "true"); e.innerHTML = `<path d="${d}" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/>`; return e; };
const clamp = (v, a, b) => Math.min(b, Math.max(a, v)), clone = o => JSON.parse(JSON.stringify(o));

// ---------- Language ----------
let lang = "en";
const t = (k, ...a) => { let s = (TEXT[lang] && TEXT[lang][k]) ?? TEXT.en[k] ?? k; a.forEach((v, i) => { s = s.replaceAll("{" + i + "}", v); }); return s; };
const has = k => k in TEXT.en;
const num = (v, d = 1) => { const s = Number(v).toFixed(d); return (lang === "fr" ? s.replace(".", ",") : s).replace("-", "−"); };
const db = (v, d = 1) => (v > 0 ? "+" : "") + num(v, d) + " dB";
const time = (s, d = 1) => { s = Math.max(0, s); const p = 10 ** d, q = Math.floor(s * p + 1e-6) / p, m = Math.floor(q / 60), r = q - 60 * m; return m + ":" + (r < 10 ? "0" : "") + (d ? num(r, d) : String(Math.floor(r))); };
const parseTime = s => { const m = String(s).trim().replace(",", ".").match(/^(?:(\d+):)?(?:(\d+):)?(\d+(?:\.\d+)?)$/); if (!m) return NaN; const v = [m[1], m[2]].filter(x => x !== undefined).map(Number); return v.reduce((a, x) => a * 60 + x, 0) * 60 + Number(m[3]); };
const errText = k => has("e." + k) ? t("e." + k) : t("e.unknown", k);

// ---------- Exchanges with the program ----------
const url = (p, q = {}) => p + "?" + new URLSearchParams({...q, k: KEY});
async function api(p, body, q) {
  let r;
  try { r = await fetch(url("/api/" + p, q), body === undefined ? {} : {method: "POST", body: body instanceof Blob ? body : JSON.stringify(body)}); }
  catch (e) { throw new Error("gone"); }
  const type = r.headers.get("content-type") || "";
  if (type.startsWith("application/json")) { const j = await r.json(); if (j && j.error) throw new Error(j.error); return j; }
  if (!r.ok) throw new Error("internal");
  return r.arrayBuffer();
}
const waiting = new Map(), early = new Map();
let jobNow = 0;
// Long operation: resolves with its result. ctx: what is needed to use it, given back by the
// program if this page is loaded again before the end (see RESUME).
async function job(p, body, label, ctx = {}) { return follow((await api(p, {...body, ctx: {...ctx, label}})).job, label); }
async function follow(id, label) {
  jobNow = id;
  $("jobName").textContent = label; $("jobBar").style.width = "0"; $("jobEta").textContent = ""; $("job").hidden = false;
  try {
    return await new Promise((ok, no) => { const w = {ok, no}; if (early.has(id)) finish(early.get(id), w); else waiting.set(id, w); });
  } finally { early.delete(id); api("claim", {job: id}).catch(() => {}); if (jobNow === id) { $("job").hidden = true; jobNow = 0; } }
}
function finish(m, w) { if (m.error) w.no(new Error(m.error)); else w.ok(m.result); }
let batchSeen = () => {};
function listen() {   // resolves once connected
  const es = new EventSource(url("/api/events")), on = new Promise(r => { es.onopen = r; setTimeout(r, 3000); });
  es.onmessage = e => {
    const m = JSON.parse(e.data);
    if (m.ev === "progress" && m.job === jobNow) { $("jobBar").style.width = 100 * m.p + "%"; $("jobEta").textContent = m.eta > 0 ? t("eta", m.eta > 90 ? Math.round(m.eta / 60) + " min" : Math.ceil(m.eta) + " s") : ""; }
    if (m.ev === "done") { const w = waiting.get(m.job); if (w) { waiting.delete(m.job); finish(m, w); } else early.set(m.job, m); }
    if (m.ev === "peaks" && face && m.face === face.id && mode !== "before") draw.fetchWave();
    if (m.ev === "saved") saved(t("saved")); if (m.ev === "save_failed") { saved(""); toast(t("e.save"), true); }
    if (m.ev === "batch") batchSeen(m);
  };
  es.onerror = () => saved(t("lost"));
  return on;
}
const saved = s => { $("saved").textContent = s; };
function toast(s, bad) { const e = EL("div", {class: bad ? "bad" : ""}, s); $("toasts").append(e); setTimeout(() => e.remove(), bad ? 9000 : 4500); }
const attempt = fn => async (...a) => { try { return await fn(...a); } catch (e) { if (e.message !== "cancelled") { toast(errText(e.message), true); if (!has("e." + e.message)) console.error(e); } } };

// ---------- Document, undo ----------
let doc = null, face = null, hist = [], hi = -1, settings = {}, version = "", dirs = {}, project = "";
const newDoc = () => ({v: 1, name: "", faces: [], album: {artist: "", title: "", year: "", genre: "", label: "", catno: "", ripday: "", processing: "", procAuto: true, notes: "", equip: clone(settings.equip || {turntable: "", phono: "", cartridge: "", interface: ""}), release: null},
  cover: null, out: {fmt: "flac", bits: 0, mode: "faces", level: "norm", target: -18, ceiling: -1, zip: false, dir: "", ...(settings.out || {})}});
const fs = () => face.src.rate, secs = n => n / fs();
let seq = Date.now(), sending = null, again = false, syncTimer = 0, synced = [];
let session = 0, page = 0;     // project and window this document belongs to
let locked = false;            // nothing changes while another project is being opened
// Sends the document; the answer comes once the program uses it.
function sync() {
  if (sending) { again = true; return sending; }
  return sending = (async () => {
    do { again = false; await api("doc", {seq: ++seq, session, page, doc}); } while (again);
  })().catch(e => { if (e.message === "stale") dialog(t("stale"), EL("p", {}, t("staleNote")), [[t("reload"), () => location.reload(), true]]); else toast(errText(e.message), true); }).finally(() => { sending = null; });
}
const snap = () => JSON.stringify({...doc, analysis: undefined});   // (the analysis of the record is not a step)
const fromHist = () => { const a = doc.analysis; doc = JSON.parse(hist[hi].doc); if (a) doc.analysis = a; };
function commit(label, change, o = {}) {
  if (locked) return Promise.resolve();
  change();
  autoText();
  const s = snap(), now = Date.now(), top = hist[hi];
  if (top && s === top.doc) return Promise.resolve();
  if (o.key && top && top.key === o.key && (o.merge || now - top.at < 4000) && hi === hist.length - 1) { top.doc = s; top.at = now; }   // same field being typed
  else { hist.length = hi + 1; hist.push({label, doc: s, key: o.key, at: now}); if (hist.length > 300) hist.shift(); hi = hist.length - 1; }
  saved(t("unsaved"));
  return changed(o);
}
// Typing: sent a moment later. Everything else: at once.
function changed(o = {}) {
  const wait = o.typing ? 250 : 0;
  clearTimeout(syncTimer);
  buildReps();
  if (!o.typing) { ui(); draw.all(); }
  else if (o.light) draw.over();
  return new Promise(r => {
    synced.push(r);
    syncTimer = setTimeout(() => sync().then(() => { if (!o.typing) { draw.fetch(); player.refresh(); } plan(); for (const f of synced.splice(0)) f(); }), wait);
  });
}
function jump(i) {
  if (locked || i < 0 || i >= hist.length || i === hi) return;
  hi = i;
  fromHist();
  const was = face && face.id;
  face = doc.faces.find(f => f.id === was) || doc.faces[0] || null;
  saved(t("unsaved"));
  changed();
  if (face && face.id !== was) showFace(face.id);   // that side is no longer there
}
// Text of the "processing" line of the .cue, unless it was typed.
function autoText() {
  const a = doc.album;
  if (!a.procAuto) return;
  const l = doc.faces.flatMap(f => f.layers || []).filter(x => x.kind === "clean").pop();
  a.processing = "VinylClean Studio " + version + (l ? ` (declick strength ${l.strength}, ${["no", "normal", "maximum"][l.protect]} protection)` : "");
}

// ---------- Repairs ----------
const layerData = new Map();   // id → [start, length, channels, dB, …]
let reps = [], rep = null;     // those of the side shown, in order; the one selected
function buildReps() {
  reps = [];
  if (!face) return;
  for (const l of face.layers || []) {
    const d = layerData.get(l.id);
    if (!d) { loadLayer(l.id); continue; }
    const off = new Set(l.off || []);
    for (let i = 0; i < d.length / 4; ++i) {
      const a = d[4 * i], n = d[4 * i + 1];
      if ((l.cuts || []).some(c => a >= c[0] && a < c[1])) continue;
      reps.push({l: l.id, i, a, n, ch: d[4 * i + 2], db: d[4 * i + 3], kind: l.kind, off: off.has(i), prot: (face.protect || []).some(p => a < p[1] && a + n > p[0])});
    }
  }
  reps.sort((x, y) => x.a - y.a);
  if (rep) rep = reps.find(r => r.l === rep.l && r.i === rep.i) || null;
}
const loading = new Set();
async function loadLayer(id) {
  if (loading.has(id)) return;
  loading.add(id);
  try { layerData.set(id, await api("reps", undefined, {layer: id})); buildReps(); draw.over(); ui(); } catch (e) { /* not there any more */ } finally { loading.delete(id); }
}
const between = (a, b) => reps.filter(r => r.a >= a && r.a < b);
function setOff(list, off, label) {
  return commit(label, () => {
    for (const l of face.layers) {
      const s = new Set(l.off || []);
      for (const r of list) if (r.l === l.id) off ? s.add(r.i) : s.delete(r.i);
      l.off = [...s].sort((a, b) => a - b);
    }
  });
}
const addLayer = (r, extra = {}) => ({id: r.layer, kind: r.kind, off: [], cuts: [], ...extra});

// ---------- View, selection ----------
let view = {a: 0, b: 1, f0: 30, f1: 22000}, sel = null, band = null, head = 0, mode = "after", tool = "clean", drag = "time";
const X0 = 46, X1 = 50;
const draw = {
  W: 0, H: 0, dpr: 1, waveD: null, specD: null, lut: null, wt: 0, st: 0, wn: 0, sn: 0,
  size() {
    const s = $("stage"), r = s.getBoundingClientRect();
    this.dpr = Math.min(2, window.devicePixelRatio || 1);
    this.W = r.width; this.H = r.height;
    const w = Math.max(50, r.width - X0 - X1), top = 20, wh = Math.round(clamp(r.height * 0.24, 70, 170)), lh = 32, rh = 22;
    this.g = {x: X0, w, wave: [top, wh], lane: [top + wh, lh], spec: [top + wh + lh, Math.max(60, r.height - top - wh - lh - rh)], ruler: [r.height - rh, rh]};
    const put = (id, x, y, ww, h) => { const c = $(id); c.style.left = x + "px"; c.style.top = y + "px"; c.style.width = ww + "px"; c.style.height = h + "px"; c.width = Math.round(ww * this.dpr); c.height = Math.round(h * this.dpr); };
    put("wave", X0, top, w, wh); put("lane", X0, top + wh, w, lh); put("spec", X0, top + wh + lh, w, this.g.spec[1]); put("ruler", 0, r.height - rh, r.width, rh);
    const o = $("over"); o.width = Math.round(r.width * this.dpr); o.height = Math.round(r.height * this.dpr);
    const v = $("overview"), q = v.getBoundingClientRect(); v.width = Math.round(q.width * this.dpr); v.height = Math.round(q.height * this.dpr);
    this.colors();
  },
  colors() {
    const st = [[0, 12, 17, 20], [.22, 13, 42, 53], [.45, 20, 96, 102], [.65, 53, 160, 138], [.83, 181, 215, 108], [1, 253, 249, 214]], lum = Number($("lum").value);
    this.lut = new Uint32Array(256);
    for (let i = 0; i < 256; ++i) {
      const v = clamp((i + lum - 60) / 165, 0, 1);
      let k = 1; while (k < st.length - 1 && v > st[k][0]) ++k;
      const a = st[k - 1], b = st[k], u = (v - a[0]) / (b[0] - a[0]);
      this.lut[i] = 0xFF000000 | Math.round(a[3] + u * (b[3] - a[3])) << 16 | Math.round(a[2] + u * (b[2] - a[2])) << 8 | Math.round(a[1] + u * (b[1] - a[1]));
    }
  },
  x(n) { return this.g.x + (n - view.a) / (view.b - view.a) * this.g.w; },
  at(x) { return view.a + (x - this.g.x) / this.g.w * (view.b - view.a); },
  // Frequency ↔ height inside one channel of the spectrogram.
  chans() { return face ? face.src.ch : 2; },
  fy(f, c) { const h = this.g.spec[1] / this.chans(); return this.g.spec[0] + c * h + h * (1 - Math.log(f / view.f0) / Math.log(view.f1 / view.f0)); },
  yf(y) { const h = this.g.spec[1] / this.chans(), r = ((y - this.g.spec[0]) % h + h) % h; return view.f0 * Math.pow(view.f1 / view.f0, 1 - r / h); },
  all() { this.wave(); this.spec(); this.over(); this.ruler(); this.overview(); },
  fetch() { this.fetchWave(); this.fetchSpec(); this.fetchOver(); },
  later() { clearTimeout(this.lt); this.lt = setTimeout(() => { this.fetchWave(); this.fetchSpec(); }, 70); },
  async fetchWave() {
    if (!face || missing.has(face.id)) return;
    const n = ++this.wn, v = {...view}, w = Math.min(4000, $("wave").width), id = face.id;
    try { const d = new Float32Array(await api("wave", undefined, {face: id, view: mode, a: v.a, b: v.b, w})); if (n === this.wn) { this.waveD = {d, w, a: v.a, b: v.b}; this.wave(); } } catch (e) { /* the next one will do */ }
  },
  async fetchSpec() {
    if (!face || missing.has(face.id)) return;
    const n = ++this.sn, v = {...view}, c = $("spec"), C = this.chans(), w = Math.min(2400, Math.round(c.width / Math.max(1, this.dpr / 1.25))), h = Math.round(c.height / C / Math.max(1, this.dpr / 1.25));
    try {
      const d = new Uint8Array(await api("spec", undefined, {face: face.id, view: mode, a: v.a, b: v.b, w, h, f0: v.f0, f1: v.f1}));
      if (n === this.sn) { this.specD = {d, w, h, C, ...v}; this.paint(); this.spec(); }
    } catch (e) { /* the next one will do */ }
  },
  async fetchOver() {
    if (!face || missing.has(face.id)) return;
    const c = $("overview"), id = face.id;
    try { const d = new Float32Array(await api("wave", undefined, {face: id, view: mode === "removed" ? "before" : mode, a: 0, b: face.src.frames, w: c.width})); if (face && face.id === id) { this.overD = {d, w: c.width, id}; this.overview(); } } catch (e) { /* the next one will do */ }
  },
  bars(ctx, d, w, C, x0, sx, h, col, gain) {   // peaks and mean level
    for (let c = 0; c < C; ++c) {
      const mid = h * (c + 0.5) / C, a = h / C / 2 * gain;
      for (const k of [0, 1]) {
        ctx.fillStyle = col[k];
        ctx.beginPath();
        for (let i = 0; i < w; ++i) {
          const p = 3 * (i * C + c), lo = k ? -d[p + 2] : d[p], hi = k ? d[p + 2] : d[p + 1];
          const y0 = mid - clamp(hi * a, -h / C / 2, h / C / 2), y1 = mid - clamp(lo * a, -h / C / 2, h / C / 2);
          ctx.rect(x0 + i * sx, y0 - 0.5, sx + 0.35, Math.max(1, y1 - y0));
        }
        ctx.fill();
      }
    }
  },
  wave() {
    const c = $("wave"), ctx = c.getContext("2d");
    ctx.fillStyle = "#0c1114"; ctx.fillRect(0, 0, c.width, c.height);
    const o = this.waveD;
    if (!o || !face) return;
    const k = c.width / (view.b - view.a);
    this.bars(ctx, o.d, o.w, this.chans(), (o.a - view.a) * k, (o.b - o.a) * k / o.w, c.height, ["#6f8f88", "#c4d9d2"], this.gain());
  },
  gain() { return face ? 0.95 / Math.max(0.05, tops.get(face.id) || 1) : 1; },
  paint() {
    const o = this.specD, im = new ImageData(o.w, o.h * o.C), p = new Uint32Array(im.data.buffer);
    for (let i = 0; i < p.length; ++i) p[i] = this.lut[o.d[i]];
    o.c = o.c || document.createElement("canvas"); o.c.width = o.w; o.c.height = o.h * o.C;
    o.c.getContext("2d").putImageData(im, 0, 0);
  },
  spec() {
    const c = $("spec"), ctx = c.getContext("2d"), o = this.specD;
    ctx.fillStyle = "#0c1114"; ctx.fillRect(0, 0, c.width, c.height);
    if (!o || !o.c || !face) return;
    const k = c.width / (view.b - view.a), H = c.height / o.C, L = Math.log(view.f1 / view.f0);
    const y0 = f => H * (1 - Math.log(f / view.f0) / L);
    for (let q = 0; q < o.C; ++q) {
      ctx.save(); ctx.beginPath(); ctx.rect(0, q * H, c.width, H); ctx.clip();
      ctx.drawImage(o.c, 0, q * o.h, o.w, o.h, (o.a - view.a) * k, q * H + y0(o.f1), (o.b - o.a) * k, y0(o.f0) - y0(o.f1));
      ctx.restore();
      if (q) { ctx.fillStyle = "#12181b"; ctx.fillRect(0, q * H - this.dpr, c.width, 2 * this.dpr); }
    }
  },
  ruler() {
    const c = $("ruler"), ctx = c.getContext("2d"), d = this.dpr;
    ctx.setTransform(d, 0, 0, d, 0, 0); ctx.clearRect(0, 0, this.W, 40);
    if (!face) return;
    const T = secs(view.b - view.a), step = [0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 30, 60, 120, 300].find(s => s / T * this.g.w > 74) || 600, dig = step >= 1 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : step >= 0.001 ? 3 : 4;
    ctx.fillStyle = "#a2b4b1"; ctx.font = "12px Archivo, sans-serif"; ctx.textBaseline = "top"; ctx.textAlign = "center";
    for (let s = Math.ceil(secs(view.a) / step) * step; s <= secs(view.b); s += step) { const x = this.x(s * fs()); if (x > this.g.x + 14 && x < this.g.x + this.g.w - 14) { ctx.fillText(time(s + 1e-7, dig), x, 6); ctx.fillRect(x, 0, 1, 4); } }
    ctx.textAlign = "right"; ctx.fillText("Hz", this.g.x - 9, 6);
  },
  hatch(ctx, x, y, w, h) {
    ctx.save(); ctx.beginPath(); ctx.rect(x, y, w, h); ctx.clip(); ctx.strokeStyle = "rgba(232,240,237,.36)"; ctx.lineWidth = 1.4; ctx.beginPath();
    for (let i = Math.floor((x - h) / 9) * 9; i < x + w; i += 9) { if (i + h < x) continue; ctx.moveTo(i, y + h); ctx.lineTo(i + h, y); }
    ctx.stroke(); ctx.restore();
  },
  // Everything that moves: selection, zones, marks, repairs, playing position.
  over() {
    if (this.raf) return;
    this.raf = requestAnimationFrame(() => { this.raf = 0; this.over2(); });
  },
  over2() {
    const c = $("over"), ctx = c.getContext("2d"), d = this.dpr;
    ctx.setTransform(d, 0, 0, d, 0, 0); ctx.clearRect(0, 0, this.W, this.H);
    if (!face || !this.g) return;
    const g = this.g, top = g.wave[0], bottom = g.spec[0] + g.spec[1], C = this.chans();
    ctx.font = "12px Archivo, sans-serif"; ctx.textBaseline = "middle"; ctx.textAlign = "right"; ctx.fillStyle = "#a2b4b1";
    for (let q = 0; q < C; ++q) {
      const h = g.spec[1] / C;
      ctx.font = "600 12px Archivo, sans-serif";
      if (C === 2) { ctx.fillText(t(q ? "R" : "L"), g.x - 9, top + g.wave[1] * (q + 0.5) / 2); ctx.fillText(t(q ? "R" : "L"), g.x - 9, g.spec[0] + q * h + 9); }
      ctx.font = "12px Archivo, sans-serif";
      let last = g.spec[0] + q * h + 12;
      for (const f of [20000, 10000, 5000, 2000, 1000, 500, 200, 100, 50]) { if (f < view.f0 * 1.05 || f > view.f1) continue; const y = this.fy(f, q); if (y < last + 13 || y > g.spec[0] + (q + 1) * h - 6) continue; ctx.fillText(f >= 1000 ? f / 1000 + " k" : f, g.x - 9, y); last = y; }
    }
    // Scale of the colours.
    const gr = ctx.createLinearGradient(0, g.spec[0], 0, bottom);
    [["#fdf9d6", 0], ["#b5d76c", .17], ["#35a08a", .35], ["#146066", .55], ["#0d2a35", .78], ["#0c1114", 1]].forEach(s => gr.addColorStop(s[1], s[0]));
    ctx.fillStyle = gr; ctx.fillRect(g.x + g.w + 9, g.spec[0], 9, g.spec[1]);
    ctx.fillStyle = "#a2b4b1"; ctx.textAlign = "left"; ctx.fillText(t("loud"), g.x + g.w + 21, g.spec[0] + 7, 27); ctx.fillText(t("soft"), g.x + g.w + 21, bottom - 7, 27);

    ctx.save(); ctx.beginPath(); ctx.rect(g.x, 0, g.w, bottom); ctx.clip();
    const span = (a, b, fn) => { const x0 = Math.max(g.x - 2, this.x(a)), x1 = Math.min(g.x + g.w + 2, this.x(b)); if (x1 > x0) fn(x0, x1); };
    // Cut beginning and end.
    const tr = face.trim;
    for (const [a, b] of [[0, tr.a], [tr.b, face.src.frames]]) span(a, b, (x0, x1) => { for (const [y, h] of [g.wave, g.spec]) { ctx.fillStyle = "rgba(18,24,27,.62)"; ctx.fillRect(x0, y, x1 - x0, h); } });
    for (const v of [tr.a, tr.b]) if (v > 0 && v < face.src.frames) { const x = this.x(v); ctx.fillStyle = "#c6e07e"; ctx.fillRect(x - 1, top, 2, bottom - top); }
    // Protected zones.
    (face.protect || []).forEach(p => span(p[0], p[1], (x0, x1) => {
      for (const [y, h] of [g.wave, g.spec]) this.hatch(ctx, x0, y, x1 - x0, h);
      ctx.fillStyle = "#e8f0ed"; ctx.fillRect(x0, top, 1, bottom - top); ctx.fillRect(x1 - 1, top, 1, bottom - top);
      if (x1 - x0 > 62) { ctx.fillRect((x0 + x1) / 2 - 28, g.spec[0] + 7, 56, 18); ctx.fillStyle = "#12181b"; ctx.textAlign = "center"; ctx.fillText(t("protected"), (x0 + x1) / 2, g.spec[0] + 16.5, 52); }
    }));
    // Selection.
    if (sel) span(sel.a, sel.b, (x0, x1) => {
      ctx.fillStyle = "rgba(232,240,237,.15)"; ctx.fillRect(x0, top, x1 - x0, g.wave[1]);
      if (band) for (let q = 0; q < C; ++q) { const y0 = this.fy(Math.min(band.f1, view.f1), q), y1 = this.fy(Math.max(band.f0, view.f0), q); ctx.fillRect(x0, y0, x1 - x0, y1 - y0); ctx.strokeStyle = "#e8f0ed"; ctx.setLineDash([5, 4]); ctx.strokeRect(x0 + .5, y0 + .5, x1 - x0 - 1, y1 - y0 - 1); ctx.setLineDash([]); }
      else ctx.fillRect(x0, g.spec[0], x1 - x0, g.spec[1]);
      ctx.fillStyle = "#e8f0ed"; ctx.fillRect(x0 - .5, top, 1, bottom - top); ctx.fillRect(x1 - .5, top, 1, bottom - top);
    });
    // Repairs: the tallest of each pixel.
    ctx.fillStyle = "#1a2327"; ctx.fillRect(g.x, g.lane[0], g.w, g.lane[1]);
    const on = new Float32Array(Math.ceil(g.w) + 1), off = new Float32Array(Math.ceil(g.w) + 1);
    let i = this.first(view.a - 48000);
    for (; i < reps.length && reps[i].a < view.b; ++i) { const r = reps[i], x = Math.round(this.x(r.a + r.n / 2) - g.x); if (x < 0 || x > g.w) continue; const h = clamp(4 + (r.db + 62) * .42, 4, g.lane[1] - 6), o = r.off || r.prot ? off : on; o[x] = Math.max(o[x], h); }
    const base = g.lane[0] + g.lane[1] - 3, wide = reps.length && (view.b - view.a) / fs() < 40 ? 3 : 1;
    if (rep && rep.a + rep.n > view.a && rep.a < view.b) { const x = this.x(rep.a + rep.n / 2); ctx.fillStyle = "#4a5c62"; ctx.fillRect(x - 6, g.lane[0], 12, g.lane[1]); ctx.fillStyle = "rgba(255,122,104,.9)"; ctx.fillRect(x - .5, top, 1, g.wave[1]); ctx.fillRect(x - .5, g.spec[0], 1, g.spec[1]); }
    ctx.fillStyle = "#ff7a68"; for (let x = 0; x < on.length; ++x) if (on[x]) ctx.fillRect(g.x + x - wide / 2, base - on[x], wide, on[x]);
    ctx.strokeStyle = "#a2b4b1"; ctx.lineWidth = 1; for (let x = 0; x < off.length; ++x) if (off[x]) ctx.strokeRect(g.x + x - 1.5, base - off[x], 3, off[x]);
    // Tracks.
    this.flags = [];
    const n0 = trackNumber(face);
    [...(face.marks || [])].map((m, k) => ({m, k})).sort((a, b) => a.m.t - b.m.t).forEach(({m, k}, o) => {
      const x = this.x(m.t);
      if (x < g.x - 260 || x > g.x + g.w) return;
      const nxt = (face.marks || []).map(q => q.t).filter(v => v > m.t).sort((a, b) => a - b)[0], room = (nxt ? this.x(nxt) : g.x + g.w) - x - 4;
      ctx.fillStyle = m.doubt ? "#f0c36a" : "#8fc7e8";
      ctx.fillRect(x - .75, 0, 1.5, g.wave[0] + g.wave[1]); ctx.globalAlpha = .55; ctx.fillRect(x - .75, g.spec[0], 1.5, g.spec[1]); ctx.globalAlpha = 1;
      const s = (n0 + o) + (m.doubt ? " ?" : "") + "  " + (m.title || t("untitled")), w = Math.min(ctx.measureText(s).width + 12, Math.max(22, room));
      ctx.fillRect(x, 1, w, 17);
      ctx.save(); ctx.beginPath(); ctx.rect(x, 0, w - 3, 20); ctx.clip(); ctx.fillStyle = "#12181b"; ctx.textAlign = "left"; ctx.fillText(s, x + 6, 10); ctx.restore();
      this.flags.push({x, w, k});
    });
    // Playing position.
    const xh = this.x(head);
    ctx.fillStyle = "#c6e07e"; ctx.fillRect(xh - 1, top, 2, g.wave[1]); ctx.fillRect(xh - 1, g.spec[0], 2, g.spec[1]);
    ctx.restore();
    ctx.strokeStyle = "#35444a"; ctx.lineWidth = 1; ctx.strokeRect(g.x - .5, g.lane[0] - .5, g.w + 1, g.lane[1]);
  },
  first(a) { let lo = 0, hi2 = reps.length; while (lo < hi2) { const m = lo + hi2 >> 1; if (reps[m].a < a) lo = m + 1; else hi2 = m; } return lo; },
  overview() {
    const c = $("overview"), ctx = c.getContext("2d"), W = c.width, H = c.height;
    ctx.fillStyle = "#0c1114"; ctx.fillRect(0, 0, W, H);
    if (!face) return;
    const k = W / face.src.frames, o = this.overD;
    if (o && o.id === face.id) {   // both channels in one line
      const C = this.chans(), d = new Float32Array(o.w * 3);
      for (let i = 0; i < o.w; ++i) for (let q = 0; q < C; ++q) { const p = 3 * (i * C + q); d[3 * i] = Math.min(d[3 * i], o.d[p]); d[3 * i + 1] = Math.max(d[3 * i + 1], o.d[p + 1]); d[3 * i + 2] = Math.max(d[3 * i + 2], o.d[p + 2]); }
      this.bars(ctx, d, o.w, 1, 0, W / o.w, H, ["#5d7771", "#a9bfb8"], this.gain());
    }
    const tr = face.trim;
    ctx.fillStyle = "rgba(18,24,27,.7)"; ctx.fillRect(0, 0, tr.a * k, H); ctx.fillRect(tr.b * k, 0, W, H);
    this.hatch(ctx, 0, 0, tr.a * k, H); this.hatch(ctx, tr.b * k, 0, W - tr.b * k, H);
    ctx.fillStyle = "#c6e07e"; ctx.fillRect(tr.a * k - 1, 0, 2 * this.dpr, H); ctx.fillRect(tr.b * k - 1, 0, 2 * this.dpr, H);
    for (const p of face.protect || []) this.hatch(ctx, p[0] * k, 0, Math.max(2, (p[1] - p[0]) * k), H);
    for (const m of face.marks || []) { ctx.fillStyle = m.doubt ? "#f0c36a" : "#8fc7e8"; ctx.fillRect(m.t * k - 1, 0, 2, H); }
    if (sel) { ctx.fillStyle = "rgba(232,240,237,.25)"; ctx.fillRect(sel.a * k, 0, Math.max(1, (sel.b - sel.a) * k), H); }
    ctx.strokeStyle = "#c6e07e"; ctx.lineWidth = 2; const w = Math.max(6, (view.b - view.a) * k); ctx.fillStyle = "rgba(198,224,126,.14)"; ctx.fillRect(view.a * k, 0, w, H); ctx.strokeRect(view.a * k + 1, 1, w - 2, H - 2);
    ctx.fillStyle = "#e8f0ed"; ctx.fillRect(head * k, 0, 1.5, H);
  }
};
const trackNumber = f => { let n = 1; for (const q of doc.faces) { if (q === f || q.id === f.id) return n; n += Math.max(1, (q.marks || []).filter(m => m.t < q.trim.b).length); } return n; };

const minSpan = 64;
function setView(a, b, o = {}) {
  const N = face.src.frames, w = clamp(b - a, minSpan, N);
  a = clamp(a, 0, N - w);
  view.a = a; view.b = a + w;
  if (!o.slider) $("zt").value = Math.round(1000 * Math.log(N / w) / Math.log(N / minSpan));
  draw.all(); draw.later();
}
const zoom = (f, x = (view.a + view.b) / 2) => { const w = (view.b - view.a) * f; setView(x - (x - view.a) * f, x - (x - view.a) * f + w); };
function setBandView(v) {   // 0: everything … 100: a fifth of the scale
  const top = Math.min(22000, fs() / 2), L = Math.log(top / 30), w = L * (1 - 0.8 * v / 100), mid = clamp(band ? Math.log(Math.sqrt(band.f0 * band.f1) / 30) : Math.log(Math.sqrt(view.f0 * view.f1) / 30), w / 2, L - w / 2);
  view.f0 = 30 * Math.exp(mid - w / 2); view.f1 = 30 * Math.exp(mid + w / 2);
  draw.all(); draw.later();
}
function reveal(a, b = a) { const w = view.b - view.a; if (a < view.a + w * .04 || b > view.b - w * .04) setView((a + b) / 2 - w / 2, (a + b) / 2 + w / 2); }
function select(a, b, f) { const N = face.src.frames; if (a === null || Math.abs(b - a) < 2) { sel = null; band = null; } else { sel = {a: Math.round(clamp(Math.min(a, b), 0, N)), b: Math.round(clamp(Math.max(a, b), 0, N))}; band = f || null; } draw.over(); draw.overview(); info(); }

// ---------- Mouse ----------
function setupMouse() {
  const c = $("over");
  let act = null;
  const pos = e => { const r = c.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; };
  const what = (x, y) => {   // what is under the mouse
    const g = draw.g;
    if (!face || missing.has(face.id) || x < g.x || x > g.x + g.w || y > g.ruler[0]) return null;
    const near = n => Math.abs(draw.x(n) - x) < 6;
    if (y < g.wave[0]) { const f = [...draw.flags].reverse().find(q => x >= q.x - 3 && x <= q.x + q.w); return f ? {k: "mark", i: f.k} : {k: "none"}; }
    if (y >= g.lane[0] && y < g.lane[0] + g.lane[1]) return {k: "lane"};
    if (sel && near(sel.a)) return {k: "sa"}; if (sel && near(sel.b)) return {k: "sb"};
    if (tool === "trim" && near(face.trim.a)) return {k: "ta"}; if (tool === "trim" && near(face.trim.b)) return {k: "tb"};
    if (tool === "tracks") { const i = (face.marks || []).findIndex(m => near(m.t)); if (i >= 0) return {k: "mark", i}; }
    return {k: y >= g.spec[0] ? "spec" : "wave"};
  };
  c.addEventListener("pointerdown", e => {
    c.focus({preventScroll: true}); closeMenus();
    const [x, y] = pos(e), w = what(x, y);
    if (!w || w.k === "none") return;
    c.setPointerCapture(e.pointerId);
    const n = draw.at(x);
    if (e.button === 1 || drag === "pan") { act = {k: "pan", x, a: view.a, b: view.b}; e.preventDefault(); return; }
    if (e.button) return;
    if (w.k === "lane") {
      const near = reps.filter(r => Math.abs(draw.x(r.a + r.n / 2) - x) < 7).sort((p, q) => q.db - p.db)[0];
      if (near) pickRep(near);
      return;
    }
    if (w.k === "mark") { act = {k: "mark", i: w.i, x, from: face.marks[w.i].t, moved: false}; pickTrack(w.i, false); return; }
    if (w.k === "ta" || w.k === "tb") { act = {k: w.k, trim: {...face.trim}}; return; }
    if (w.k === "sa" || w.k === "sb") { act = {k: "sel", o: w.k === "sa" ? sel.b : sel.a, f: band}; return; }
    if (e.shiftKey && sel) { const o = Math.abs(n - sel.a) > Math.abs(n - sel.b) ? sel.a : sel.b; act = {k: "sel", o, f: band}; select(o, n, band); return; }
    act = {k: "sel", o: n, x, y, f: null, freq: drag === "freq" && w.k === "spec" ? draw.yf(y) : 0, fresh: true};
  });
  c.addEventListener("pointermove", e => {
    const [x, y] = pos(e);
    if (!act) { const w = what(x, y); c.style.cursor = !w || w.k === "none" ? "default" : ["sa", "sb", "ta", "tb"].includes(w.k) ? "ew-resize" : w.k === "mark" || w.k === "lane" ? "pointer" : drag === "pan" ? "grab" : drag === "freq" ? "crosshair" : "text"; return; }
    const n = clamp(draw.at(x), 0, face.src.frames);
    if (act.k === "pan") { const d = (x - act.x) / draw.g.w * (act.b - act.a); setView(act.a - d, act.b - d); }
    if (act.k === "sel" && (!act.fresh || Math.abs(x - act.x) > 3 || (act.freq && Math.abs(y - act.y) > 3))) {
      act.fresh = false;
      if (act.freq) { const f = draw.yf(clamp(y, draw.g.spec[0] + 1, draw.g.spec[0] + draw.g.spec[1] - 1)); act.f = {f0: Math.min(act.freq, f), f1: Math.max(act.freq, f)}; }
      select(act.o, n, act.f);
    }
    if (act.k === "mark" && (act.moved || Math.abs(x - act.x) > 3)) { act.moved = true; face.marks[act.i].t = Math.round(n); draw.over(); draw.overview(); }
    if (act.k === "ta") { face.trim.a = Math.round(Math.min(n, face.trim.b - fs())); draw.over(); draw.overview(); }
    if (act.k === "tb") { face.trim.b = Math.round(Math.max(n, face.trim.a + fs())); draw.over(); draw.overview(); }
  });
  const end = e => {
    if (!act) return;
    const a = act; act = null;
    const [x] = pos(e), n = Math.round(clamp(draw.at(x), 0, face.src.frames));
    if (a.k === "sel" && a.fresh) { select(null); player.seek(n); }
    else if (a.k === "sel") { if (player.on && $("loop").classList.contains("on")) player.seek(sel ? sel.a : n); ui(); }
    if (a.k === "mark" && a.moved) { const v = face.marks[a.i].t; face.marks[a.i].t = a.from; moveMark(a.i, v); }
    if (a.k === "ta" || a.k === "tb") { const v = {...face.trim}; face.trim = a.trim; commit(t("h.trim"), () => { face.trim = v; }); }
  };
  c.addEventListener("pointerup", end); c.addEventListener("pointercancel", end);
  c.addEventListener("dblclick", e => { const [x, y] = pos(e), w = what(x, y); if (w && (w.k === "wave" || w.k === "spec") && !sel) select(face.trim.a, face.trim.b); });
  c.addEventListener("wheel", e => {
    if (!face) return;
    e.preventDefault();
    const [x] = pos(e), d = e.deltaY || e.deltaX;
    if (e.shiftKey || Math.abs(e.deltaX) > Math.abs(e.deltaY)) { const w = view.b - view.a, s = Math.sign(e.deltaX || e.deltaY) * w * .12; setView(view.a + s, view.b + s); }
    else if (e.altKey) { $("zf").value = clamp(Number($("zf").value) - Math.sign(d) * 8, 0, 100); setBandView(Number($("zf").value)); }
    else zoom(Math.pow(1.0018, clamp(d, -240, 240)), draw.at(clamp(x, draw.g.x, draw.g.x + draw.g.w)));
  }, {passive: false});
  const o = $("overview");
  const go = e => { const r = o.getBoundingClientRect(), n = (e.clientX - r.left) / r.width * face.src.frames, w = view.b - view.a; setView(n - w / 2, n + w / 2); };
  o.addEventListener("pointerdown", e => { if (!face || missing.has(face.id)) return; o.setPointerCapture(e.pointerId); o.dataset.on = 1; go(e); });
  o.addEventListener("pointermove", e => { if (o.dataset.on) go(e); });
  o.addEventListener("pointerup", () => { delete o.dataset.on; });
}

// ---------- Sound ----------
// Original and cleaned sound are always read together: going from one to the other is immediate.
const player = {
  ctx: null, on: false, segs: [], gen: 0,
  setup() {
    if (this.ctx && this.rate === fs()) return;
    if (this.ctx) this.ctx.close();
    this.rate = fs();
    try { this.ctx = new AudioContext({sampleRate: this.rate, latencyHint: "interactive"}); } catch (e) { this.ctx = new AudioContext(); }
    const c = this.ctx;
    this.out = c.createGain(); this.gB = c.createGain(); this.gA = c.createGain();
    this.gB.connect(this.out); this.gA.connect(this.out); this.out.connect(c.destination);
    const sp = c.createChannelSplitter(2); this.out.connect(sp);
    this.an = [0, 1].map(i => { const a = c.createAnalyser(); a.fftSize = 2048; sp.connect(a, i); return a; });
    this.mix(true); this.volume();
  },
  volume() { if (this.ctx) this.out.gain.value = Math.pow(Number($("vol").value) / 100, 2) * 1.4; },
  mix(now) {   // removed = original − cleaned
    if (!this.ctx) return;
    const v = {before: [1, 0], after: [0, 1], removed: [1, -1]}[mode], at = this.ctx.currentTime;
    [this.gB, this.gA].forEach((g, i) => { if (now) g.gain.value = v[i]; else g.gain.setTargetAtTime(v[i], at, .004); });
  },
  range() { const l = $("loop").classList.contains("on"); return sel ? [sel.a, sel.b, l] : l ? [face.trim.a, face.trim.b, true] : [0, face.src.frames, false]; },
  async start(from) {
    if (!face || missing.has(face.id)) return;
    this.setup();
    await this.ctx.resume();
    const [a, b] = this.range();
    if (from === undefined) from = sel ? sel.a : head >= b - 100 || head < a ? a : head;
    this.halt();
    this.on = true; this.pos = Math.round(from); this.t = this.ctx.currentTime + .06; this.id = face.id;
    ui.play(); this.feed(this.gen); this.tick();
  },
  halt() { ++this.gen; this.on = false; for (const s of this.segs) for (const n of s.nodes) { try { n.stop(); } catch (e) { /* already ended */ } } this.segs = []; },
  stop() { if (this.on) head = this.now(); this.halt(); ui.play(); draw.over(); draw.overview(); this.meter(true); },
  toggle() { this.on ? this.stop() : attempt(() => this.start())(); },
  seek(n) { head = clamp(n, 0, face.src.frames); if (this.on) this.start(head); draw.over(); draw.overview(); clock(); },
  now() {
    const at = this.ctx.currentTime - (this.ctx.outputLatency || this.ctx.baseLatency || 0);
    let p = head;
    for (const s of this.segs) if (s.t <= at) p = s.pos + Math.min(s.n, (at - s.t) * this.rate);
    return p;
  },
  // Always about 1.5 s ready ahead.
  async feed(gen) {
    const N = Math.round(this.rate * .5), sid = "p" + gen;
    while (this.on && gen === this.gen) {
      if (this.t - this.ctx.currentTime > 1.5) { await new Promise(r => setTimeout(r, 120)); continue; }
      const [a, b, loop] = this.range();
      if (this.pos >= b || (loop && this.pos < a)) { if (loop) this.pos = a; else break; }
      const pos = this.pos, n = Math.min(N, b - pos), C = face.src.ch;
      if (n <= 0) break;
      let d;
      try { d = await Promise.all(["before", "after"].map(v => api("pcm", undefined, {face: this.id, view: v, pos, n, s: sid}))); } catch (e) { this.stop(); return; }
      if (gen !== this.gen) return;
      const at = Math.max(this.t, this.ctx.currentTime + .01), nodes = d.map((x, i) => {
        const f = new Float32Array(x), buf = this.ctx.createBuffer(C, n, this.rate);
        for (let c = 0; c < C; ++c) { const o = buf.getChannelData(c); for (let k = 0; k < n; ++k) o[k] = f[k * C + c]; }
        const s = this.ctx.createBufferSource(); s.buffer = buf; s.connect(i ? this.gA : this.gB); s.start(at); return s;
      });
      this.segs.push({t: at, pos, n, nodes});
      while (this.segs.length > 8) this.segs.shift();
      this.t = at + n / this.rate; this.pos = pos + n;
    }
    if (this.on && gen === this.gen) setTimeout(() => { if (gen === this.gen) { this.stop(); head = sel ? sel.a : this.pos; draw.over(); clock(); } }, Math.max(0, (this.t - this.ctx.currentTime) * 1000));
  },
  // The sound has just changed (repair undone…): what is ready is replaced.
  refresh() { if (this.on && face) { if (this.id !== face.id) this.stop(); else this.start(this.now()); } },
  tick() {
    if (!this.on) return;
    head = this.now(); clock(); this.meter();
    if (head > view.b && head < view.b + (view.b - view.a)) setView(view.b, 2 * view.b - view.a); else draw.over();
    if (!(this.n = (this.n + 1 || 0) % 12)) draw.overview();
    requestAnimationFrame(() => this.tick());
  },
  meter(zero) {
    const b = this.buf || (this.buf = new Float32Array(2048));
    ["lvL", "lvR"].forEach((id, i) => { let p = 0; if (!zero) { this.an[face.src.ch === 1 ? 0 : i].getFloatTimeDomainData(b); for (const v of b) p = Math.max(p, Math.abs(v)); } $(id).style.width = clamp((20 * Math.log10(p + 1e-6) + 60) / 60, 0, 1) * 100 + "%"; });
  }
};
const clock = () => { $("clock").textContent = face ? time(secs(head)) : "0:00" + (lang === "fr" ? ",0" : ".0"); };

// ---------- Actions ----------
const ALPHA = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
const openFiles = attempt(async paths => { for (; paths.length; paths = paths.slice(1)) await imported(await job("import", {path: paths[0]}, t("j.import", paths[0].split(/[\\/]/).pop()), {paths})); });
async function imported(r) {
  project = r.project;
  if (!doc.faces.length && !doc.name) {
    doc.name = r.album;
    const m = r.album.split(" - ");
    if (m.length > 1 && !doc.album.artist) { doc.album.artist = m[0].trim(); doc.album.title = m.slice(1).join(" - ").trim(); } else if (!doc.album.title) doc.album.title = r.album;
    if (!doc.album.ripday) doc.album.ripday = r.src.day || "";
  }
  const used = new Set(doc.faces.map(f => f.letter)), end = r.src.name.replace(/\.[^.]+$/, "").match(/(?:^|[ _-])([A-Za-z])$/), want = end && end[1].toUpperCase();
  const letter = want && !used.has(want) ? want : [...ALPHA].find(c => !used.has(c)) || "Z";
  const f = {id: r.id, letter, src: r.src, trim: r.trim, layers: [], protect: [], marks: []};
  if (r.src.damaged) toast(t("damaged", r.src.name), true);
  await commit(t("h.open", letter), () => { doc.faces.push(f); doc.faces.sort((a, b) => a.letter < b.letter ? -1 : 1); });
  if (hist.length > 1 && doc.faces.length === 1) { hist = [hist[hi]]; hi = 0; }   // nothing to undo before the first side
  await showFace(f.id);
}
async function showFace(id) {
  if (player.on) player.stop();
  face = doc.faces.find(f => f.id === id) || null;
  sel = band = rep = null;
  draw.waveD = draw.specD = draw.overD = null;
  if (face && !missing.has(face.id)) {
    if (!tops.has(id)) { const w = new Float32Array(await api("wave", undefined, {face: id, view: "before", a: 0, b: face.src.frames, w: 2000})); let m = 0; for (const v of w) m = Math.max(m, Math.abs(v)); tops.set(id, m); }
    view.f0 = 30; view.f1 = Math.min(22000, fs() / 2); $("zf").value = 0;
    head = face.trim.a;
    buildReps(); ui(); draw.size(); setView(0, face.src.frames); draw.fetch(); clock();
  } else { buildReps(); ui(); draw.size(); draw.all(); }
}
const openProject = attempt(async path => {
  if (player.on) player.stop();
  await flush();
  locked = true;
  let r;
  try { r = await job("open", {path}, t("j.project")); } finally { locked = false; }
  await opened(r);
});
// What was just typed is sent before leaving a project.
async function flush() { clearTimeout(syncTimer); if (hist.length) await sync(); for (const f of synced.splice(0)) f(); }
async function opened(r) {
  layerData.clear(); tops.clear(); measured.clear(); A.reset(); A.scope = "all";
  doc = r.doc; project = r.project; session = r.session; page = r.page;
  const base = newDoc();
  doc.out = {...base.out, ...doc.out}; doc.album = {...base.album, ...doc.album};
  // Sides whose file is not found: kept, waiting for their file.
  missing = new Map(r.missing.map(m => [m.face, m.why]));
  hist = [{label: t("h.project"), doc: snap(), at: 0}]; hi = 0;
  await showFace(doc.faces[0] && doc.faces[0].id);
  saved(t("saved")); plan();
}
let missing = new Map();   // sides whose file is not there: id → reason
const lacking = () => doc.faces.some(f => missing.has(f.id));
const tops = new Map();     // highest peak of each side (scale of the drawing)
const newProject = attempt(async () => { if (player.on) player.stop(); await flush(); ({session, page} = await api("new", {})); layerData.clear(); tops.clear(); measured.clear(); missing.clear(); A.reset(); A.scope = "all"; doc = newDoc(); face = null; hist = []; hi = -1; project = ""; saved(""); ui(); draw.all(); });

const P = {scope: "face", strength: 3, protect: 1, short: false, chans: 3, retouch: 100, ratio: 99.5, humWidth: 1};   // settings of the tools
const clean = attempt(async () => {   // with the settings of this moment, whatever is touched meanwhile
  if (P.scope === "sel" && !sel) throw new Error("no_selection");
  const o = {strength: P.strength, protect: P.protect, short: P.short, part: P.scope === "sel" ? [sel.a, sel.b] : null};
  await cleanSides(P.scope === "all" ? doc.faces.filter(f => !missing.has(f.id)).map(f => f.id) : [face.id], o);
});
async function cleanSides(ids, o) {
  for (; ids.length; ids = ids.slice(1)) {
    const f = sideOf(ids[0]);
    if (!f) continue;
    const body = {face: f.id, strength: o.strength, protect: o.protect, shortOnly: o.short};
    if (o.part) Object.assign(body, {a: o.part[0], b: o.part[1]});
    await sync();
    await cleaned(await job("clean", body, t("j.clean", f.letter), {ids, o}), f.id, o);
  }
  if (mode === "before") setMode("after");
}
async function cleaned(r, id, o) {
  const target = sideOf(id), part = o.part;
  if (!target) return;
  await commit(t("h.clean", o.strength) + (part ? " (" + time(part[0] / target.src.rate, 0) + ")" : doc.faces.length > 1 ? " (" + target.letter + ")" : ""), () => {
    // The repairs made again replace the old ones; those by hand stay.
    if (part) for (const l of target.layers) { if (l.kind === "clean") l.cuts = [...(l.cuts || []), [...part]]; }
    else target.layers = target.layers.filter(l => l.kind !== "clean");
    target.layers.push(addLayer(r, {strength: o.strength, protect: o.protect}));
  });
  toast(t("cleaned", r.count, target.letter));
}
// A result always goes to the side it was asked for, even if another one is shown when it comes.
const sideOf = id => doc.faces.find(f => f.id === id);
const oneShot = attempt(async (path, body, label) => {
  const id = body.face;
  await sync();
  const r = await api(path, body), f = sideOf(id);
  if (!f) return;
  if (!r.count) { toast(t("nothing")); return; }
  await commit(label, () => { sideOf(id).layers.push(addLayer(r)); });
  if (!face || face.id !== id) return;
  if (mode === "before") setMode("after");
  await loadLayer(r.layer); buildReps();
  rep = reps.find(x => x.l === r.layer) || null; ui(); draw.over();
});
const declip = attempt(async () => { const id = face.id; await sync(); await declipped(await job("declip", {face: id, ratio: P.ratio / 100}, t("j.clip"), {face: id}), id); });
async function declipped(r, id) {
  if (!sideOf(id)) return;
  if (!r.count) return toast(t("nothing"));
  await commit(t("h.clip"), () => { const f = sideOf(id); f.layers = f.layers.filter(l => l.kind !== "clip"); f.layers.push(addLayer(r)); });
  toast(t("clipDone", r.count));
}
const measureHum = attempt(async () => { const id = face.id; await humFound(await job("hum", {face: id}, t("j.measure"), {face: id}), id); });
async function humFound(r, id) {
  M(id).hum = r;
  const f = sideOf(id), on = r.h.filter(x => x.over > 10).map(x => +x.f.toFixed(3));
  if (!f) return;
  if (!on.length) toast(t("noHum"));
  else if (!f.hum || !f.hum.freqs.length) await commit(t("h.hum"), () => { const g = sideOf(id); g.hum = {width: 1, ...(g.hum || {}), on: true, freqs: on}; });
  ui();
}
// Measurement: only shown, not part of the document.
const measure = (what, path, body, first) => attempt(async () => { const id = face.id; if (first) await sync(); M(id)[what] = await job(path, body(), t("j.measure"), {face: id, what}); ui(); });
const noted = (r, c) => { M(c.face)[c.what] = r; ui(); };
// Results that come after this page was loaded again.
const RESUME = {
  import: async (r, c) => { if (c.relocate) return relocated(c.relocate, c.path); await imported(r); await openFiles(c.paths.slice(1)); },
  open: r => r.session === session ? 0 : opened(r), export: r => exported(r), batch: r => toast(t("batchDone", r.filter(x => !x.error).length, r.length)),
  clean: async (r, c) => { await cleaned(r, c.ids[0], c.o); await cleanSides(c.ids.slice(1), c.o); },
  analyse: (r, c) => analysed(r, c.scope), excerpt: () => 0, declip: (r, c) => declipped(r, c.face), hum: (r, c) => humFound(r, c.face), clip_info: noted, levels: noted, measure: noted
};
const resume = attempt(async j => {
  if (j.done) early.set(j.id, j);
  if (j.kind === "open") { if (j.done) { api("claim", {job: j.id}).catch(() => {}); return; } locked = true; }   // (done: the page already has the new project)
  let r;
  try { r = await follow(j.id, j.ctx.label || ""); } finally { locked = false; }
  await RESUME[j.kind](r, j.ctx);
});
function pickRep(r, center) { rep = r; if (r && center) reveal(r.a, r.a + r.n); ui(); draw.over(); }
function stepRep(d) { if (!reps.length) return; let i = rep ? reps.indexOf(rep) + d : draw.first(head) - (d < 0 ? 1 : 0); i = (i + reps.length) % reps.length; pickRep(reps[i], true); }
function setMode(m) { mode = m; player.mix(); ui.views(); draw.fetch(); }
const listenRep = () => { const w = fs(), keep = $("loop").classList.contains("on"); if (!keep) $("loop").classList.add("on"); select(rep.a - w * .6, rep.a + rep.n + w * .6); player.start(sel.a); ui(); };
function protect() { if (!sel) return toast(t("e.no_selection"), true); const a = sel.a, b = sel.b; commit(t("h.protect"), () => { const z = [...(face.protect || []), [a, b]].sort((x, y) => x[0] - y[0]), out = []; for (const q of z) { const l = out[out.length - 1]; if (l && q[0] <= l[1]) l[1] = Math.max(l[1], q[1]); else out.push([...q]); } face.protect = out; }); }

// ---------- Tracks ----------
let track = -1, planNow = null;
const marksSorted = f => (f.marks || []).map((m, i) => ({m, i})).sort((a, b) => a.m.t - b.m.t);
function moveMark(i, v) { return commit(t("h.moveMark"), () => { face.marks[i].t = Math.round(clamp(v, 0, face.src.frames)); face.marks[i].doubt = false; }); }
function pickTrack(i, play) { track = i; if (tool !== "tracks") { tool = "tracks"; } ui(); draw.over(); if (play) { head = face.marks[i].t; reveal(head); player.start(head); } }
function addMark() { const v = Math.round(player.on ? player.now() : sel ? sel.a : head); commit(t("h.addMark"), () => { face.marks = [...(face.marks || []), {t: v, title: "", artist: "", dur: 0, doubt: false}]; }); }
const findMarks = attempt(async (faces, label, o) => {   // from the silences and the durations known
  await sync();
  const got = new Map();
  for (const f of faces) {
    const m = marksSorted(f).map(x => x.m), breaks = m.map((x, i) => i && x.side && m[i - 1].side && x.side !== m[i - 1].side ? i : 0).filter(Boolean);
    got.set(f.id, (await api("tracks", {face: f.id, durations: m.map(x => x.dur || 0), breaks})).marks);
  }
  await commit(label || t("h.findMarks"), () => {
    for (const f of doc.faces) {
      const g = got.get(f.id); if (!g) continue;
      const old = marksSorted(f).map(x => x.m);
      f.marks = old.length ? old.map((m, i) => ({...m, t: g[i] ? g[i].t : f.trim.b - 1, doubt: g[i] ? g[i].doubt : true})) : g.map(x => ({t: x.t, title: "", artist: "", dur: 0, doubt: x.doubt}));
    }
  }, o);
});
// Tracks of an edition → files of the project. merged: a file holds several sides, one after the other.
const keptOf = f => (f.trim.b - f.trim.a) / f.src.rate, sumOf = l => l.reduce((n, x) => n + (x.dur || 200) + 2, 0);
function sidesOf(r) { const names = [...new Set(r.tracks.map(x => x.side).filter(Boolean))].sort((a, b) => a.length - b.length || (a < b ? -1 : 1)); return names.map(n => r.tracks.filter(x => x.side === n)); }
function share(r, merged) {
  const D = doc.faces, S = sidesOf(r), out = D.map(() => []);
  if (S.length && !merged) { S.forEach((l, i) => { if (i < D.length) out[i] = l; }); return {out, sides: S.length}; }
  if (D.length === 1) return {out: [r.tracks], sides: S.length};
  if (S.length) {   // the cut into files whose lengths are the nearest
    let best = null;
    const go = (f, s, cost, cut) => {
      if (best && cost >= best.cost) return;
      if (f === D.length) { if (s === S.length) best = {cost, cut}; return; }
      for (let e = s; e <= S.length; ++e) go(f + 1, e, cost + Math.abs(keptOf(D[f]) - sumOf(S.slice(s, e).flat())), [...cut, [s, e]]);
    };
    go(0, 0, 0, []);
    if (best) best.cut.forEach(([a, b], i) => { out[i] = S.slice(a, b).flat(); });
    return {out, sides: S.length};
  }
  let i = 0, left = D.length ? keptOf(D[0]) : 0;   // no side written: by the length of the files
  for (const x of r.tracks) { const d = x.dur || 200; if (out[i] && out[i].length && left < d * .7 && i + 1 < D.length) { ++i; left = keptOf(D[i]); } if (out[i]) out[i].push(x); left -= d + 2; }
  return {out, sides: 0};
}
// Fewer files than sides: are they several sides put together? By their length.
function looksMerged(r) {
  const D = doc.faces, S = sidesOf(r);
  if (!D.length || D.length >= S.length) return false;
  const all = D.reduce((n, f) => n + keptOf(f), 0);
  return r.tracks.every(x => x.dur) ? all > (sumOf(S.slice(0, D.length).flat()) + sumOf(r.tracks)) / 2 : all > D.length * 28 * 60;
}
const applyRelease = attempt(async (r, o) => {
  const {out, sides} = share(r, o.merged), alone = doc.faces.length === 1;
  await commit(t("h.release"), () => {
    Object.assign(doc.album, {artist: r.artist, title: r.title, year: r.year, label: r.label, catno: r.catno, release: {src: r.src, id: r.id, url: r.url}});
    if (r.genre) doc.album.genre = r.genre;
    doc.faces.forEach((f, i) => { if (out[i].length) f.marks = out[i].map(x => ({t: f.trim.a, title: x.title, artist: x.artist, dur: x.dur, side: x.side || "", doubt: true})); if (alone) f.whole = !!o.merged; });
  }, {key: "edition" + r.id});
  if (sides && !o.merged && sides !== doc.faces.length) toast(t("sidesDiffer", sides, doc.faces.length), true);
  await findMarks(doc.faces.filter((f, i) => out[i].length && !missing.has(f.id)), t("h.release"), {key: "edition" + r.id, merge: true});
  if (o.cover && r.cover) try { await setCover(await api("fetch_cover", {url: r.cover})); } catch (e) { toast(t("noCover", errText(e.message)), true); }
  tool = "tracks"; ui(); draw.over();
});
// Any picture → JPEG (kept as it is when it already is one of a reasonable size).
async function setCover(bytes) {
  const blob = new Blob([bytes]), u = URL.createObjectURL(blob), im = new Image();
  try {
    await new Promise((ok, no) => { im.onload = ok; im.onerror = () => no(new Error("image")); im.src = u; });
    const h = new Uint8Array(bytes.slice(0, 3)), jpg = h[0] === 0xFF && h[1] === 0xD8;
    let w = im.naturalWidth, hh = im.naturalHeight, out = blob;
    if (!jpg || Math.max(w, hh) > 2000 || blob.size > 6e6) {
      const k = Math.min(1, 1600 / Math.max(w, hh)), c = document.createElement("canvas");
      w = c.width = Math.round(w * k); hh = c.height = Math.round(hh * k);
      const x = c.getContext("2d"); x.fillStyle = "#fff"; x.fillRect(0, 0, w, hh); x.imageSmoothingQuality = "high"; x.drawImage(im, 0, 0, w, hh);
      out = await new Promise(r => c.toBlob(r, "image/jpeg", .92));
    }
    const rev = Date.now();   // (every picture stays in the program: undo)
    await api("cover", out, {r: rev, w, h: hh});
    await commit(t("h.cover"), () => { doc.cover = {w, h: hh, rev}; });
  } finally { URL.revokeObjectURL(u); }
}
let planGen = 0;
async function plan() {
  if (!doc || !doc.faces.length || lacking()) { planNow = null; return; }
  const n = ++planGen;
  try { const p = await api("plan", {}); if (n === planGen) { planNow = p; if ($("cueText")) $("cueText").textContent = p.cue.replaceAll("\r", ""); if ($("warnings")) $("warnings").replaceChildren(...warnings()); if ($("folderName")) $("folderName").textContent = p.folder; } } catch (e) { /* the next change will do it again */ }
}
const warnings = () => (planNow ? planNow.warnings : []).map(w => { const [k, a] = w.split(":"); return EL("p", {class: "warn"}, t("w." + k, a || "")); });
const doExport = attempt(async () => {
  await sync();
  settings.out = {...doc.out}; api("settings", {out: settings.out}).catch(() => {});
  exported(await job("export", {}, t("j.export")));
});
let cueOwn = true;   // the .cue alone: for the recordings themselves, or for the files exported from here
const cueDialog = attempt(async (dir = "") => {
  if (!doc.faces.length || lacking()) return;
  await sync();
  const body = EL("div", {class: "f"});
  let r;
  const look = async () => {
    r = await api("cue", {look: true, originals: cueOwn, dir});
    body.replaceChildren(F(t("cueFor"), seg(cueOwn, [[true, t("cueOwn")], [false, t("cueExported")]], v => { cueOwn = v; dir = ""; attempt(look)(); })), note(t(cueOwn ? "cueOwnNote" : "cueExportedNote")),
      ...r.warnings.map(w => { const [k, a] = w.split(":"); return EL("p", {class: "warn"}, t("w." + k, a || "")); }),
      F(t("folder"), EL("button", {class: "where", title: r.dir, onclick: async () => { const p = await browse("dir", t("destination"), r.dir); cueDialog(p ? p[0] : dir); }}, "\u200e" + r.dir)),
      EL("p", {}, r.name), EL("pre", {class: "cue"}, r.cue.replaceAll("\r", "")));
  };
  const save = async replace => {
    const x = await api("cue", {originals: cueOwn, dir: r.dir, replace});
    dialog(t("cueSaved"), EL("p", {}, x.dir), EL("p", {}, x.name), [[t("openFolder"), () => api("reveal", {path: x.dir})], [t("close"), null, true]]);
  };
  await look();
  dialog(t("cueOnly"), body, [[t("cancel"), null], [t("saveCue"), async () => {
    if (!r.exists) return save(false);
    dialog(t("cueOnly"), EL("p", {}, t("cueThere", r.name)), [[t("cancel"), null], [t("replaceIt"), () => save(true), true]]);
  }, true]]);
});
const exported = r =>
  dialog(t("exported"), EL("p", {}, r.dir), r.zip ? EL("p", {}, r.zip) : null,
    EL("p", {class: "note"}, r.files.join(" · ")), Math.abs(r.gain) > .005 ? EL("p", {}, t("gainUsed", db(r.gain, 2))) : null, r.lowered ? EL("p", {class: "warn"}, t("lowered")) : null,
    [[t("openFolder"), () => api("reveal", {path: r.dir})], [t("close"), null, true]]);

// ---------- Windows ----------
function dialog(title, ...parts) {
  const btns = Array.isArray(parts[parts.length - 1]) ? parts.pop() : [[t("close"), null, true]], d = $("dlg");
  if (d.open) d.close();
  d.replaceChildren(EL("div", {class: "in"}, EL("h2", {}, title), ...parts), EL("div", {class: "foot"}, btns.map(([l, f, main]) => EL("button", {class: main ? "main" : "", onclick: async () => { if (f) { const r = await attempt(f)(); if (r === false) return; } if (d.open && d.dataset.n === n) d.close(); }}, l))));
  const n = d.dataset.n = String(Math.random());
  d.showModal();
  return d;
}
// Files of this computer. kind: "audio" (several), "project", "image", "dir".
async function browse(kind, title, start = "") {
  return new Promise(done => {
    const list = EL("div", {class: "list"}), roots = EL("div", {class: "roots"}), path = EL("div", {class: "path"}), picked = new Set();
    let here = "", result = null;
    const okType = n => kind === "audio" ? /\.(flac|wav|wave)$/i.test(n) : kind === "project" ? /\.vcstudio$/i.test(n) : kind === "image" ? /\.(jpe?g|png)$/i.test(n) : false;
    const size = n => n > 1e9 ? num(n / 1e9, 2) + " " + t("GB") : n > 1e6 ? num(n / 1e6, 0) + " " + t("MB") : Math.ceil(n / 1e3) + " " + t("KB");
    const join = n => here.replace(/[\\/]$/, "") + "/" + n;
    const finishWith = r => { result = r; $("dlg").close(); };
    const go = attempt(async p => {
      const d = await api("ls", undefined, p ? {path: p} : {});
      here = d.path; picked.clear(); path.textContent = "\u200e" + here; list.scrollTop = 0;
      roots.replaceChildren(...d.roots.map(r => EL("button", {onclick: () => go(r.path), title: r.path}, has("root." + r.name) ? t("root." + r.name) : r.name)));
      const files = d.files.filter(f => okType(f.name));
      list.replaceChildren(d.up ? EL("button", {class: "dir", onclick: () => go(d.up)}, EL("span", {}, "↑ " + t("up")), EL("span", {})) : "",
        ...d.dirs.map(n => EL("button", {class: "dir", onclick: () => go(join(n))}, EL("span", {}, n), EL("span", {}, "›"))),
        ...files.map(f => { const b = EL("button", {onclick: () => { const q = join(f.name); if (kind === "audio") { picked.has(q) ? picked.delete(q) : picked.add(q); b.classList.toggle("on"); } else finishWith([q]); }, ondblclick: () => finishWith([join(f.name)])}, EL("span", {}, f.name), EL("span", {}, size(f.size))); return b; }),
        !d.dirs.length && !files.length ? EL("p", {class: "note", style: "padding:8px"}, t("emptyFolder")) : "");
    });
    const buttons = [[t("cancel"), null]];
    if (kind === "audio") buttons.push([t("open"), () => { if (!picked.size) { toast(t("pickFiles")); return false; } result = [...picked].sort(); }, true]);
    if (kind === "dir") buttons.push([t("chooseFolder"), () => { result = [here]; }, true]);
    const d = dialog(title, path, EL("div", {class: "fb"}, roots, list), kind === "audio" ? EL("p", {class: "note"}, t("several")) : null, buttons);
    const closed = () => { if (d.open) return; d.removeEventListener("close", closed); done(result); };   // (open: it was the window before this one)
    d.addEventListener("close", closed);
    go(start);
  });
}
const askFiles = async () => { const p = await browse("audio", t("openSides")); if (p) openFiles(p); };
const askProject = async () => { const p = await browse("project", t("openProject")); if (p) openProject(p[0]); };
const askCover = attempt(async () => { const p = await browse("image", t("chooseCover")); if (p) await setCover(await api("image", {path: p[0]})); });
const relocate = attempt(async f => {
  const p = await browse("audio", t("findFile", f.src.name));
  if (!p) return;
  await job("import", {path: p[0], face: f.id, hash: f.src.hash}, t("j.import", f.src.name), {relocate: f.id, path: p[0]});
  await relocated(f.id, p[0]);
});
async function relocated(id, path) {   // not a step to undo: the new place is written in all of them
  missing.delete(id);
  for (const h of hist) { const d = JSON.parse(h.doc), f = d.faces.find(x => x.id === id); if (f) { f.src.path = path; h.doc = JSON.stringify(d); } }
  fromHist();
  await sync(); plan();
  if (sideOf(id)) await showFace(id);
}
const saveAs = attempt(async () => {
  const p = await browse("dir", t("saveWhere"));
  if (!p) return;
  const inp = EL("input", {value: doc.name || "Album"});
  dialog(t("saveAs"), EL("div", {class: "f"}, EL("label", {}, t("name")), inp), EL("p", {class: "note"}, p[0]), [[t("cancel"), null], [t("save"), async () => {
    const path = p[0] + "/" + inp.value.replace(/[\\/:*?"<>|]/g, "-");
    try { project = (await api("save_as", {path})).path; } catch (e) { if (e.message !== "exists") throw e; if (!confirm(t("replace"))) return false; project = (await api("save_as", {path, over: true})).path; }
    toast(t("savedIn", project));
  }, true]]);
});

function searchDialog() {
  const a = doc.album, ar = EL("input", {value: a.artist}), al = EL("input", {value: a.title}), link = EL("input", {placeholder: "https://www.discogs.com/release/… , https://musicbrainz.org/release/…"}), tok = EL("input", {type: "password", autocomplete: "off", placeholder: settings.hasToken ? t("tokenSet") : ""}), vin = EL("input", {type: "checkbox", checked: true}), cov = EL("input", {type: "checkbox", checked: true}), out = EL("div", {});
  let src = settings.source || "mb";
  const from = EL("div", {class: "seg"}), tokBox = EL("div", {class: "f"}, EL("label", {}, t("token")), EL("div", {class: "row", style: "flex-wrap:nowrap"}, tok, EL("button", {onclick: attempt(async () => { await api("settings", {discogsToken: tok.value.trim()}); settings.hasToken = !!tok.value.trim(); tok.value = ""; tok.placeholder = settings.hasToken ? t("tokenSet") : ""; toast(t("tokenSaved")); })}, t("save"))), EL("p", {class: "note"}, t("tokenHelp"), " ", EL("a", {href: "https://www.discogs.com/settings/developers", target: "_blank", rel: "noreferrer"}, "discogs.com/settings/developers")));
  const paint = () => { from.replaceChildren(...[["mb", "MusicBrainz"], ["discogs", "Discogs"]].map(([k, l]) => EL("button", {class: src === k ? "on" : "", onclick: () => { src = settings.source = k; api("settings", {source: k}).catch(() => {}); paint(); }}, l))); tokBox.hidden = src !== "discogs"; };
  paint();
  const wait = () => out.replaceChildren(EL("p", {class: "note"}, t("searching")));
  const fail = e => out.replaceChildren(EL("p", {class: "bad"}, errText(e.message)));
  const credit = r => r.src === "discogs" ? EL("p", {class: "note"}, EL("a", {href: r.url, target: "_blank"}, "Data provided by Discogs."), " ", t("discogsNote")) : EL("p", {class: "note"}, EL("a", {href: r.url, target: "_blank", rel: "noreferrer"}, "MusicBrainz"));
  const show = async q => {
    wait();
    try {
      const {release: r} = await api("release", q), none = r.tracks.filter(x => !x.dur).length, sides = sidesOf(r).length, n = doc.faces.length;
      let merged = looksMerged(r);
      const body = EL("div", {class: "f"}), fill = () => {
        const used = new Set(share(r, merged).out.flat());
        body.replaceChildren(...[
          n && n < sides ? F(t(n === 1 ? "myFile" : "myFiles"), seg(merged, [[true, t(n === 1 ? "allInOne" : "severalSides")], [false, t(n === 1 ? "oneSideOnly" : "oneSideEach")]], v => { merged = v; fill(); })) : null,
          sides && !merged && sides !== n ? EL("p", {class: "warn"}, t("sidesDiffer", sides, n)) : null, none ? EL("p", {class: "warn"}, t("noDuration", none)) : null,
          EL("div", {class: "res"}, EL("table", {class: "tl"}, r.tracks.map(x => EL("tr", {class: used.has(x) ? "" : "unused"}, EL("td", {}, x.pos), EL("td", {}, x.title + (x.artist ? " – " + x.artist : "")), EL("td", {}, x.dur ? time(x.dur, 0) : "?"))))),
          EL("label", {class: "check"}, cov, EL("span", {}, r.cover ? t("withCover") : t("noCoverHere"))), credit(r),
          EL("button", {class: "main", disabled: !used.size, onclick: () => { $("dlg").close(); applyRelease(r, {cover: cov.checked, merged}); }}, t("useEdition"))].filter(Boolean));
      };
      fill();
      out.replaceChildren(EL("div", {class: "f"}, EL("h3", {}, r.artist + " – " + r.title), EL("p", {class: "note"}, [r.year, r.country, r.label, r.catno, r.format].filter(Boolean).join(" · ")), body));
    } catch (e) { fail(e); }
  };
  const go = async () => {
    if (link.value.trim()) return show({link: link.value.trim()});
    wait();
    try {
      const {results: l} = await api("search", {src, artist: ar.value, title: al.value, vinyl: vin.checked});
      out.replaceChildren(l.length ? EL("div", {class: "res"}, l.map(r => EL("button", {onclick: () => show({src: r.src, id: r.id})}, r.artist + " – " + r.title, EL("span", {}, [r.year, r.country, r.label, r.catno, r.format].filter(Boolean).join(" · "))))) : EL("p", {class: "note"}, t("noResult")));
      if (src === "discogs" && l.length) out.append(EL("p", {class: "note"}, EL("a", {href: "https://www.discogs.com/search/?type=release&q=" + encodeURIComponent(ar.value + " " + al.value), target: "_blank"}, "Data provided by Discogs."), " ", t("discogsNote")));
    } catch (e) { fail(e); }
  };
  const d = dialog(t("findEdition"), from, tokBox, EL("div", {class: "two"}, EL("div", {class: "f"}, EL("label", {}, t("artist")), ar), EL("div", {class: "f"}, EL("label", {}, t("album")), al)), EL("div", {class: "f"}, EL("label", {}, t("orLink")), link),
    EL("div", {class: "row"}, EL("label", {class: "check", style: "flex:1;align-items:center"}, vin, EL("span", {}, t("vinylOnly"))), EL("button", {class: "main", style: "flex:0 0 auto", onclick: go}, t("search"))), out, [[t("close"), null]]);
  for (const i of [ar, al, link]) i.addEventListener("keydown", e => { if (e.key === "Enter") go(); });
  d.querySelector("input").focus();
}
const keysDialog = () => dialog(t("keys"), EL("dl", {class: "keys"}, t("keyList").split("\n").flatMap(l => { const [k, v] = l.split("|"); return [EL("dt", {}, k), EL("dd", {}, v)]; })));
const aboutDialog = () => dialog("VinylClean Studio " + version, EL("p", {}, t("about")), EL("p", {class: "note"}, t("credits")), EL("p", {class: "note"}, "This application uses Discogs’ API but is not affiliated with, sponsored or endorsed by Discogs. “Discogs” is a trademark of Zink Media, LLC."), EL("p", {}, EL("a", {href: "https://github.com/Daxabeur/vinylclean", target: "_blank", rel: "noreferrer"}, "github.com/Daxabeur/vinylclean")));

// ---------- Tools ----------
const seg = (value, options, pick) => EL("div", {class: "seg", role: "group"}, options.map(([v, l, dis]) => EL("button", {class: v === value ? "on" : "", "aria-pressed": String(v === value), disabled: dis, onclick: () => pick(v)}, l)));
const F = (label, ...x) => EL("div", {class: "f"}, EL("div", {class: "l"}, label), ...x);
const KV = (k, v, c) => EL("div", {class: "kv"}, EL("span", {}, k), EL("span", {class: c}, v));
const note = (...s) => EL("p", {class: "note"}, ...s);
const field = (label, obj, k, o = {}) => EL("div", {class: "f"}, EL("label", {}, label), EL(o.area ? "textarea" : "input", {value: obj()[k] || "", type: o.type, placeholder: o.placeholder, rows: o.area ? 3 : undefined, oninput: e => commit(label, () => { obj()[k] = e.target.value; if (o.then) o.then(); }, {key: "i." + k, typing: true})}));
const ICON = {
  analyse: "M2 10h2l2-5 3 9 2-6 1 2h1M13.500 13.500l3.500 3.500M15 11.500a2.500 2.500 0 1 1-5 0 2.500 2.500 0 0 1 5 0z",
  clean: "M2 11h5l2-8 3 14 2-6h4", protect: "M10 2.5 16.500 5v5c0 4-3 6.500-6.500 7.500C6.500 16.500 3.500 14 3.500 10V5z", trim: "M5 3v14M15 3v14M5 10h10M8 7l-3 3 3 3M12 7l3 3-3 3",
  hand: "M4 16l1-4 9-9 3 3-9 9zM12 5l3 3", retouch: "M3.500 5.500h13v9h-13zM6 12l3-4 2 3 3-4", hum: "M2 10c2-7 4-7 5.500 0s3.500 7 5 0 3.500-7 5.500 0", clip: "M2 15 6 6h8l4 9M2 6h2M16 6h2", rumble: "M2 12c3-4 5-4 8 0s5 4 8 0", balance: "M10 3v14M3 7h14M3 7l-1 5h4L5 7M15 7l-1 5h4l-1-5",
  tracks: "M4 3v14M4 4h9l-2 3 2 3H4", album: "M10 2a8 8 0 1 0 0 16 8 8 0 0 0 0-16zM10 8.500a1.500 1.500 0 1 0 0 3 1.500 1.500 0 0 0 0-3z", export: "M10 3v9M6.500 8.500 10 12l3.500-3.500M3 14v3h14v-3", batch: "M3 5h14M3 10h14M3 15h9"
};
const humOf = () => face.hum || {on: false, width: 1, freqs: []}, rumOf = () => face.rumble || {on: false, fc: 20};
const measured = new Map();   // measurements of each side (not part of the document)
const M = (id = face.id) => { if (!measured.has(id)) measured.set(id, {}); return measured.get(id); };
const TOOLS = {
  analyse() {
    const a = analysis(), many = doc.faces.length > 1, sides = doc.faces.filter(f => !missing.has(f.id)), force = a ? A.force || a.strength : 0;
    if (A.scope !== "all" && !sides.some(f => f.id === A.scope)) A.scope = "all";
    return [F(t("toAnalyse"), seg(A.scope, [["all", many ? t("allAlbum") : t("wholeSide")], ...(many ? sides.map(f => [f.id, t("side", f.letter)]) : [])], v => { A.scope = v; ui(); })),
      EL("button", {class: a && scopeOf(a) === A.scope ? "" : "main", onclick: runAnalysis}, t(a && scopeOf(a) === A.scope ? "analyseAgain" : "analyse")),
      ...(a ? [KV(t("analysedPart"), scopeName(a)), KV(t("heard"), time(a.heard, 0) + " " + t("allOfIt")), KV(t("compared"), t("comparedV", a.ex.length, time(a.ex.reduce((n, e) => n + (e.b - e.a) / sideOf(e.face).src.rate, 0), 0))), KV(t("wear"), t(wear(a))),
        a.grooveSec >= 3 ? KV(t("grooveAlone"), t("perMin", about3(a.groove))) : null, KV(t("protectionAdvised"), t(["none", "normal", "maximum"][a.protect])), KV(t("tookTime"), time(a.took, 0)),
        EL("div", {style: "flex:1"}), EL("button", {class: a.confidence ? "" : "main", onclick: () => judge.open(0)}, t("judgeMyself")), Object.keys(a.votes).length ? EL("button", {onclick: () => { A.screen = "votes"; ui(); }}, t("seeVotes")) : null,
        EL("button", {class: a.confidence ? "main" : "", onclick: () => { P.strength = force; P.protect = a.protect; P.scope = scopeOf(a) === "all" ? many ? "all" : "face" : "face"; P.short = false; tool = "clean"; const id = a.sides[0].id; if (P.scope === "face" && face.id !== id) showFace(id); ui(); toast(t("forceReady", force)); }}, t("useForce", force)), note(t("nothingChanges"))] : [])];
  },
  clean() {
    const many = doc.faces.length > 1, n = reps.filter(r => r.kind === "clean"), off = n.filter(r => r.off).length, inSel = sel ? between(sel.a, sel.b).filter(r => !r.off) : [];
    if (P.scope === "sel" && !sel) P.scope = "face"; if (P.scope === "all" && !many) P.scope = "face";
    return [F(t("toClean"), seg(P.scope, [["sel", t("selection"), !sel], ["face", many ? t("side", face.letter) : t("wholeSide")], ...(many ? [["all", t("allSides")]] : [])], v => { P.scope = v; ui(); })),
      F(t("strength"), seg(P.strength, [1, 2, 3, 4, 5].map(v => [v, String(v)]), v => { P.strength = v; ui(); })),
      F(t("protection"), seg(P.protect, [[0, t("none")], [1, t("normal")], [2, t("maximum")]], v => { P.protect = v; ui(); })),
      P.protect === 2 ? note(t("maxNote")) : null,
      F(t("defects"), seg(P.short, [[false, t("allDefects")], [true, t("shortOnly")]], v => { P.short = v; ui(); })),
      EL("button", {class: "main", onclick: clean}, t(P.scope === "sel" ? "cleanSel" : P.scope === "all" ? "cleanAll" : "cleanSide")),
      note(t("cleanNote")),
      n.length ? KV(t("repairsMade"), String(n.length - off)) : null, off ? KV(t("repairsOff"), String(off)) : null,
      inSel.length ? EL("button", {onclick: () => setOff(inSel, true, t("h.music"))}, t("musicSel", inSel.length)) : null];
  },
  protect() {
    const z = face.protect || [];
    return [note(t("protectNote")), EL("button", {class: "main", disabled: !sel, onclick: protect}, t("protectSel")), sel ? null : note(t("selectFirst")),
      z.length ? EL("div", {class: "items"}, z.map((p, i) => EL("div", {}, EL("button", {class: "quiet", style: "flex:1;text-align:left", onclick: () => { select(p[0], p[1]); reveal(p[0], p[1]); }}, time(secs(p[0])) + " – " + time(secs(p[1]))), EL("button", {class: "x", "aria-label": t("remove"), title: t("remove"), onclick: () => commit(t("h.unprotect"), () => { face.protect.splice(i, 1); })}, "✕")))) : null];
  },
  trim() {
    const tr = face.trim, tm = (k, l) => EL("div", {class: "f"}, EL("label", {}, l), EL("input", {value: time(secs(tr[k]), 2), onchange: e => { const v = parseTime(e.target.value); if (!Number.isFinite(v)) { e.target.value = time(secs(tr[k]), 2); return; } commit(t("h.trim"), () => { const n = Math.round(v * fs()); face.trim[k] = k === "a" ? clamp(n, 0, Math.max(0, face.trim.b - fs())) : clamp(n, Math.min(face.src.frames, face.trim.a + fs()), face.src.frames); }); }}));
    const fade = (k, l) => F(l, seg([0, .05, .5, 1, 3].reduce((b, v) => Math.abs(v * fs() - tr[k]) < Math.abs(b * fs() - tr[k]) ? v : b, 0), [[0, t("none2")], [.05, num(.05, 2) + " s"], [.5, num(.5) + " s"], [1, "1 s"], [3, "3 s"]], v => commit(t("h.fade"), () => { face.trim[k] = Math.round(v * fs()); })));
    return [note(t("trimNote")), EL("div", {class: "two"}, tm("a", t("start")), tm("b", t("end"))), KV(t("kept"), time(secs(tr.b - tr.a), 0)),
      EL("div", {class: "row"}, EL("button", {onclick: () => { player.start(tr.a); reveal(tr.a); }}, t("hearStart")), EL("button", {onclick: () => { const a = Math.max(tr.a, tr.b - 5 * fs()); player.start(a); reveal(a); }}, t("hearEnd"))),
      fade("fi", t("fadeIn")), fade("fo", t("fadeOut")), EL("button", {disabled: !sel, onclick: () => commit(t("h.trim"), () => { face.trim.b = Math.min(face.src.frames, Math.max(sel.b, sel.a + fs())); face.trim.a = Math.min(sel.a, Math.max(0, face.trim.b - fs())); })}, t("keepSel")),
      EL("button", {onclick: attempt(async () => { const id = face.id, r = await api("trim", {face: id}), f = sideOf(id); if (f) commit(t("h.trim"), () => { f.trim.a = r.a; f.trim.b = r.b; }); })}, t("findAgain"))];
  },
  hand() {
    const ms = sel ? 1000 * secs(sel.b - sel.a) : 0, ok = sel && ms <= 50;
    return [note(t("handNote")), face.src.ch === 2 ? F(t("channel"), seg(P.chans, [[3, t("both")], [1, t("left")], [2, t("right")]], v => { P.chans = v; ui(); })) : null, KV(t("selection"), sel ? (ms < 100 ? num(ms, 2) + " ms" : num(ms / 1000, 2) + " s") : t("none")),
      EL("button", {class: "main", disabled: !ok, onclick: () => oneShot("hand", {face: face.id, a: sel.a, b: sel.b, chans: P.chans}, t("h.hand"))}, t("rebuild")),
      sel && !ok ? note(t("handLong")) : null, sel && !ok ? EL("button", {onclick: () => { P.scope = "sel"; P.strength = 5; P.protect = 0; tool = "clean"; ui(); }}, t("tryStrong")) : null, sel && ok ? null : EL("button", {disabled: !rep, onclick: () => { const c = rep.a + rep.n / 2, w = fs() * .02; setView(c - w, c + w); }}, t("zoomRepair"))];
  },
  retouch() {
    return [note(t("retouchNote")), KV(t("time"), sel ? num(secs(sel.b - sel.a), 2) + " s" : t("none")), KV(t("freqs"), band ? hz(band.f0) + " – " + hz(band.f1) : t("none")),
      F(t("amount") + " : " + P.retouch + " %", EL("input", {type: "range", min: 10, max: 100, value: P.retouch, oninput: e => { P.retouch = Number(e.target.value); e.target.previousSibling.textContent = t("amount") + " : " + P.retouch + " %"; }})),
      EL("button", {class: "main", disabled: !sel || !band, onclick: () => oneShot("retouch", {face: face.id, a: sel.a, b: sel.b, f0: band.f0, f1: band.f1, strength: P.retouch / 100}, t("h.retouch"))}, t("lowerBand")),
      sel && band ? null : EL("button", {onclick: () => { drag = "freq"; ui(); }}, t("useFreqTool"))];
  },
  hum() {
    const h = humOf(), m = M().hum, set = (label, fn) => commit(label, () => { const x = {...humOf()}; fn(x); face.hum = x; });
    return [note(t("humNote")), EL("button", {class: m ? "" : "main", onclick: measureHum}, t("measureHum")),
      m || h.freqs.length ? EL("label", {class: "check"}, EL("input", {type: "checkbox", checked: h.on, onchange: e => set(t("h.hum"), x => { x.on = e.target.checked; })}), EL("span", {}, t("humOn"))) : null,
      m ? EL("div", {class: "items"}, m.h.slice(0, 12).map(x => { const f = +x.f.toFixed(3), on = h.freqs.some(q => Math.abs(q - f) < 1); return EL("label", {class: "check"}, EL("input", {type: "checkbox", checked: on, onchange: e => set(t("h.hum"), q => { q.freqs = e.target.checked ? [...q.freqs, f].sort((a, b) => a - b) : q.freqs.filter(v => Math.abs(v - f) >= 1); if (e.target.checked) q.on = true; })}), EL("span", {}, num(x.f, 1) + " Hz"), EL("span", {class: x.over > 10 ? "warn" : "note", style: "margin-left:auto"}, t("above", num(Math.max(0, x.over), 0)))); })) : h.freqs.length ? note(h.freqs.map(f => num(f, 1) + " Hz").join(", ")) : null,
      h.freqs.length ? F(t("width"), seg(h.width, [[.5, t("narrow")], [1, t("normal")], [3, t("wide")]], v => set(t("h.hum"), x => { x.width = v; }))) : null];
  },
  clip() {
    const m = M().clip, made = (face.layers || []).some(l => l.kind === "clip");
    return [note(t("clipNote")), F(t("threshold") + " : " + num(P.ratio, 1) + " %", EL("input", {type: "range", min: 800, max: 1000, value: P.ratio * 10, oninput: e => { P.ratio = Number(e.target.value) / 10; e.target.previousSibling.textContent = t("threshold") + " : " + num(P.ratio, 1) + " %"; delete M().clip; }})),
      EL("button", {onclick: measure("clip", "clip_info", () => ({face: face.id, ratio: P.ratio / 100}), true)}, t("countPeaks")),
      m ? KV(t("clipped"), String(m.peaks), m.peaks > 20 ? "warn" : "") : null, m ? KV(t("level"), num(m.level, 2) + " dB") : null, m && m.peaks <= 20 ? note(t("noClip")) : null,
      EL("button", {class: "main", onclick: declip}, t("rebuildPeaks")),
      made ? note(t("clipLevel")) : null];
  },
  rumble() {
    const r = rumOf(), m = M().lev, set = fn => commit(t("h.rumble"), () => { const x = {...rumOf()}; fn(x); face.rumble = x; });
    return [note(t("rumbleNote")), F(t("rumbleBelow"), seg(r.on ? r.fc : 0, [[0, t("off")], [15, "15 Hz"], [20, "20 Hz"], [30, "30 Hz"], [40, "40 Hz"]], v => set(x => { x.on = v > 0; if (v) x.fc = v; }))),
      EL("button", {onclick: measure("lev", "levels", () => ({face: face.id}))}, t("measure")), m ? KV(t("rumbleLevel"), num(m.rumble) + " dB") : null, m ? note(t(m.rumble > -50 ? "rumbleHigh" : "rumbleLow")) : null];
  },
  balance() {
    if (face.src.ch !== 2) return [note(t("monoOnly"))];
    const b = face.balance || 0, m = M().lev, set = v => commit(t("h.balance"), () => { face.balance = Math.round(v * 10) / 10; }, {key: "bal"});
    return [note(t("balanceNote")), F(b === 0 ? t("noChange") : t(b > 0 ? "leftLower" : "rightLower", num(Math.abs(b))), EL("input", {type: "range", min: -60, max: 60, value: b * 10, onchange: e => set(Number(e.target.value) / 10)})),
      EL("button", {onclick: measure("lev", "levels", () => ({face: face.id}))}, t("measure")), m ? KV(t("left"), num(m.left) + " dB") : null, m ? KV(t("right"), num(m.right) + " dB") : null,
      m ? EL("button", {onclick: () => set(clamp(m.left - m.right, -6, 6))}, t("equalize")) : null, m ? note(t("equalizeNote")) : null, b ? EL("button", {class: "quiet", onclick: () => set(0)}, t("reset")) : null];
  },
  tracks() {
    const s = marksSorted(face), n0 = trackNumber(face);
    return [EL("div", {class: "row"}, EL("button", {class: "main", onclick: searchDialog}, t("findEdition"))),
      EL("div", {class: "row"}, EL("button", {onclick: () => findMarks([face])}, t(s.some(x => x.m.dur) ? "placeAgain" : "bySilence")), EL("button", {onclick: addMark}, t("addMark"))),
      s.length ? EL("div", {class: "items"}, s.map(({m, i}, k) => {
        const end = k + 1 < s.length ? s[k + 1].m.t : face.trim.b, len = secs(end - m.t), diff = m.dur ? len - m.dur : 0, outside = m.t >= face.trim.b;
        return EL("div", {class: "trk" + (i === track ? " on" : "")}, EL("span", {class: "n"}, String(n0 + k)),
          EL("input", {value: m.title, placeholder: t("untitled"), "aria-label": t("titleOf", n0 + k), oninput: e => commit(t("h.title"), () => { face.marks[i].title = e.target.value; }, {key: "t" + face.id + i, typing: true, light: true})}),
          EL("button", {class: "quiet", style: "padding:0 4px", title: t("hearMark"), onclick: () => pickTrack(i, true)}, time(secs(m.t), 0)), EL("button", {class: "x", title: t("remove"), "aria-label": t("remove"), onclick: () => { track = -1; commit(t("h.delMark"), () => { face.marks.splice(i, 1); }); }}, "✕"),
          EL("div", {class: "sub"}, EL("span", {class: outside ? "bad" : m.doubt ? "warn" : ""}, outside ? t("outside") : m.doubt ? t("toCheck") : ""), EL("span", {class: m.dur && Math.abs(diff) > 9 ? "warn" : ""}, time(Math.max(0, len), 0) + (m.dur ? " / " + time(m.dur, 0) : doc.album.release ? " / ?" : ""))),
          i === track ? EL("div", {class: "sub", style: "padding:0"}, EL("input", {value: m.artist || "", placeholder: t("artistOf", doc.album.artist || "…"), oninput: e => commit(t("h.title"), () => { face.marks[i].artist = e.target.value; }, {key: "a" + face.id + i, typing: true})}), m.doubt ? EL("button", {style: "flex:none", onclick: () => commit(t("h.checked"), () => { face.marks[i].doubt = false; })}, t("isRight")) : null) : null);
      })) : note(t("noTracks")),
      s.length ? note(t("tracksNote")) : null, F(t("cueNow"), EL("pre", {class: "cue", id: "cueText"}, planNow ? planNow.cue.replaceAll("\r", "") : "")),
      EL("button", {disabled: lacking(), onclick: () => cueDialog()}, t("cueOnly"))];
  },
  album() {
    const a = () => doc.album, eq = () => doc.album.equip, prof = settings.profiles || [], keep = () => { settings.equip = {...eq()}; clearTimeout(keep.t); keep.t = setTimeout(() => api("settings", {equip: settings.equip}).catch(() => {}), 600); };
    const cv = doc.cover;
    return [EL("button", {class: "main", onclick: searchDialog}, t("findEdition")), field(t("artist"), a, "artist"), field(t("album"), a, "title"),
      EL("div", {class: "two"}, field(t("year"), a, "year"), field(t("genre"), a, "genre")), EL("div", {class: "two"}, field(t("label"), a, "label"), field(t("catno"), a, "catno")),
      EL("div", {class: "coverBox"}, cv ? EL("img", {src: url("/api/cover", {r: cv.rev}), alt: t("cover")}) : EL("div", {class: "none"}, t("noCoverYet")), EL("div", {class: "f"}, cv ? note(cv.w + " × " + cv.h) : null, EL("button", {onclick: askCover}, t("chooseCover")), cv ? EL("button", {class: "quiet", onclick: attempt(async () => { await api("cover", new Blob([]), {w: 0, h: 0}); commit(t("h.cover"), () => { doc.cover = null; }); })}, t("remove")) : null)),
      EL("h3", {}, t("equipment")), prof.length ? EL("select", {onchange: e => { const p = prof[e.target.value]; if (p) commit(t("h.info"), () => { doc.album.equip = {...p.equip}; }).then(keep); }}, EL("option", {value: ""}, t("pickProfile")), prof.map((p, i) => EL("option", {value: i}, p.name))) : null,
      field(t("turntable"), eq, "turntable", {then: keep}), field(t("phono"), eq, "phono", {then: keep}), field(t("cartridge"), eq, "cartridge", {then: keep}), field(t("interface"), eq, "interface", {then: keep}),
      EL("div", {class: "row"}, EL("button", {onclick: () => { const n = EL("input", {value: eq().turntable}); dialog(t("saveProfile"), EL("div", {class: "f"}, EL("label", {}, t("name")), n), [[t("cancel"), null], [t("save"), async () => { settings.profiles = [...prof.filter(p => p.name !== n.value), {name: n.value || "…", equip: {...eq()}}]; await api("settings", {profiles: settings.profiles}); ui(); }, true]]); }}, t("saveProfile")),
        prof.length ? EL("button", {class: "quiet", onclick: () => dialog(t("profiles"), EL("div", {class: "items"}, prof.map((p, i) => EL("div", {}, EL("span", {style: "flex:1"}, p.name), EL("button", {class: "x", "aria-label": t("remove"), onclick: attempt(async e => { settings.profiles = prof.filter((_, k) => k !== i); await api("settings", {profiles: settings.profiles}); e.target.parentNode.remove(); ui(); })}, "✕")))))}, t("manage")) : null),
      field(t("processing"), a, "processing", {then: () => { doc.album.procAuto = !doc.album.processing; }}), field(t("ripday"), a, "ripday", {type: "date"}), field(t("notes"), a, "notes", {area: true, placeholder: t("notesHelp")})];
  },
  export() {
    const o = doc.out, set = (k, v) => commit(t("h.out"), () => { doc.out[k] = v; }), m = M().loud;
    return [F(t("format"), seg(o.fmt, [["flac", "FLAC"], ["wav", "WAV"]], v => set("fmt", v))), o.fmt === "wav" ? note(t("wavNote")) : null,
      F(t("bits"), seg(o.bits, [[0, t("asOriginal")], [16, "16"], [24, "24"], ...(o.fmt === "wav" ? [[32, "32"]] : [])], v => set("bits", v))),
      doc.faces.length > 1 ? F(t("files"), seg(o.mode, [["faces", t("oneBySide")], ["one", t("single")]], v => set("mode", v))) : null,
      F(t("loudness"), seg(o.level, [["norm", t("normalize")], ["rg", "ReplayGain"], ["none", t("none2")]], v => set("level", v))), note(t(o.level === "norm" ? "normNote" : o.level === "rg" ? "rgNote" : "noLevelNote", num(o.target, 0), num(o.ceiling, 0))),
      o.level === "norm" ? EL("div", {class: "two"}, F(t("target"), EL("input", {type: "number", step: 1, min: -30, max: -8, value: o.target, onchange: e => set("target", clamp(Number(e.target.value) || -18, -30, -8))})), F(t("ceiling"), EL("input", {type: "number", step: .5, min: -6, max: 0, value: o.ceiling, onchange: e => set("ceiling", clamp(Number(e.target.value), -6, 0))}))) : null,
      EL("button", {onclick: measure("loud", "measure", () => ({}), true)}, t("measureAlbum")),
      m ? KV(t("albumLevel"), num(m.lufs) + " LUFS") : null, m ? KV(t("peak"), num(m.peak) + " dB") : null, m && o.level === "norm" ? KV(t("gain"), db(m.gain) + (m.limited ? " (" + t("limited", db(m.wanted)) + ")" : ""), m.limited ? "warn" : "") : null,
      EL("label", {class: "check"}, EL("input", {type: "checkbox", checked: o.zip, onchange: e => set("zip", e.target.checked)}), EL("span", {}, t("alsoZip"))),
      F(t("destination"), EL("button", {style: "text-align:left;overflow:hidden;text-overflow:ellipsis;white-space:nowrap", title: o.dir || dirs.albums, onclick: async () => { const p = await browse("dir", t("destination")); if (p) set("dir", p[0]); }}, (o.dir || dirs.albums || "").split(/[\\/]/).slice(-2).join("/"))),
      EL("div", {class: "f", id: "warnings"}, warnings()), KV(t("folder"), EL("span", {id: "folderName"}, planNow ? planNow.folder : "")),
      EL("button", {class: "main", disabled: lacking(), onclick: doExport}, t("export")), EL("button", {disabled: lacking(), onclick: () => cueDialog()}, t("cueOnly")), F(t("cueNow"), EL("pre", {class: "cue", id: "cueText"}, planNow ? planNow.cue.replaceAll("\r", "") : ""))];
  },
  batch() {
    const q = TOOLS.queue || (TOOLS.queue = []);
    const add = p => { if (p && !q.some(x => x.path === p)) q.push({path: p}); ui(); };
    return [note(t("batchNote")), EL("div", {class: "row"}, project ? EL("button", {onclick: () => add(project)}, t("addThis")) : null, EL("button", {onclick: async () => { const p = await browse("project", t("openProject")); if (p) add(p[0]); }}, t("addProject"))),
      EL("div", {class: "items"}, q.map((x, i) => EL("div", {}, EL("span", {style: "flex:1;overflow:hidden;text-overflow:ellipsis", title: x.path}, x.path.split(/[\\/]/).pop().replace(/\.vcstudio$/, "")), x.state ? EL("span", {class: x.state === "ok" ? "" : "bad"}, x.state === "ok" ? "✓" : errText(x.state)) : null, EL("button", {class: "x", "aria-label": t("remove"), onclick: () => { q.splice(i, 1); ui(); }}, "✕")))),
      EL("label", {class: "check"}, EL("input", {type: "checkbox", checked: !!P.batchClean, onchange: e => { P.batchClean = e.target.checked; ui(); }}), EL("span", {}, t("batchClean"))),
      P.batchClean ? F(t("strength"), seg(P.strength, [1, 2, 3, 4, 5].map(v => [v, String(v)]), v => { P.strength = v; ui(); })) : null, P.batchClean ? F(t("protection"), seg(P.protect, [[0, t("none")], [1, t("normal")], [2, t("maximum")]], v => { P.protect = v; ui(); })) : null,
      EL("button", {class: "main", disabled: !q.length, onclick: attempt(async () => {
        await sync(); for (const x of q) delete x.state;
        const items = q.map(x => x.path);
        batchSeen = m => { q[m.i].state = m.error || "ok"; q[m.i].dir = m.dir; if (tool === "batch") ui(); };
        const r = await job("batch", {items, clean: !!P.batchClean, strength: P.strength, protect: P.protect}, t("j.batch"));
        toast(t("batchDone", r.filter(x => !x.error).length, r.length));
      })}, t("batchGo"))];
  }
};
const hz = f => f >= 1000 ? num(f / 1000, f < 10000 ? 2 : 1) + " kHz" : num(f, 0) + " Hz";
const GROUPS = [["g.clean", ["analyse", "clean", "protect", "trim"]], ["g.repair", ["hand", "retouch", "hum", "clip", "rumble", "balance"]], ["g.album", ["tracks", "album", "export", "batch"]]];

// ---------- Which strength? (analysis of the record) ----------
// The result and the votes are kept with the project, but are not steps to undo: they change nothing.
const A = {scope: "all", force: 0, screen: "", reset() { judge.stop(); ++judge.gen; A.force = 0; A.screen = ""; A.byEar = A.voteScope = null; }};   // screen: "", "judge" or "votes"
const analysis = () => { const a = doc && doc.analysis; return a && a.v === 1 && a.sides.every(x => sideOf(x.id)) ? a : null; };
const sideWord = id => { const s = t("side", sideOf(id).letter); return s[0].toLowerCase() + s.slice(1); };   // inside a sentence
const scopeOf = a => a.scope || (a.sides.length === doc.faces.length ? "all" : a.sides[0].id);
const scopeName = a => a.sides.length === doc.faces.length ? doc.faces.length > 1 ? t("allAlbum") : t("wholeSide") : a.sides.map(x => t("side", sideOf(x.id).letter)).join(", ");
function keepAnalysis(change) { change(); saved(t("unsaved")); clearTimeout(keepAnalysis.t); keepAnalysis.t = setTimeout(sync, 250); }
const runAnalysis = attempt(async () => {
  if (player.on) player.stop();
  const faces = A.scope === "all" ? doc.faces.filter(f => !missing.has(f.id)).map(f => f.id) : [A.scope];
  await sync();
  const scope = A.scope;
  analysed(await job("analyse", {faces}, t("j.analyse"), {scope}), scope);
});
function analysed(r, scope) {
  if (!r.sides.every(x => sideOf(x.id))) return toast(t("sideGone"), true);
  const old = analysis(), places = a => JSON.stringify([a.judge, a.judge.map(j => [a.ex[j.i].face, a.ex[j.i].a, a.ex[j.i].b])]);
  A.reset(); A.force = r.strength;
  // The same excerpts: the votes are still right.
  const same = old && places(old) === places(r);
  keepAnalysis(() => { doc.analysis = {...r, scope, votes: same ? old.votes : {}, blind: old ? old.blind : true}; });
  tool = "analyse"; ui();
}
const KIND = ["#8fc7e8", "#fdf9d6", "#f09a4a"], VOTE = {clicks: "#f0c36a", ok: "#c6e07e", hurt: "#ff7a68"};
const about3 = v => num(v >= 100 ? Math.round(v / 10) * 10 : v, v >= 2.95 || v < .05 ? 0 : 1);
const wear = a => a.damage < 10 ? "wear0" : a.damage < 100 ? "wear1" : a.damage < 600 ? "wear2" : "wear3";
// Kind of passage where strength s adds the most repairs.
function whereMost(a, s) { const k = [0, 0, 0]; for (const e of a.ex) k[e.kind] += e.at[s - 1][1] * e.w; return k.indexOf(Math.max(...k)); }
const fixes = (a, s) => a.clicks[s - 1][0] + a.crackles[s - 1][0];
function reasons(a) {
  const s = a.strength, out = [], fewer = s > 1 ? fixes(a, s) - fixes(a, s - 1) : 0;
  if (fixes(a, 5) < 3) return [t("why.clean")];
  if (fewer >= 1) out.push(t("why.less", s - 1, about3(fewer), t("in" + whereMost(a, s))));
  // (one unit of the cost is a clear error on the bench)
  const near = [s + 1, s - 1].filter(v => v >= 1 && v <= 5 && a.cost[v - 1] - a.cost[s - 1] < .2);
  if (near.length) return [...out, t("why.near", near[0])];
  out.push(s < 5 ? t("why.more", s + 1, t("in" + whereMost(a, s + 1))) : t("why.five"));
  return out;
}
function adviceView(a) {
  const force = A.force || a.strength, cells = f => [1, 2, 3, 4, 5].map((v, i) => EL("td", {class: v === force ? "on" : ""}, f(v, i))), row = (k, sub, f) => EL("tr", {}, EL("th", {scope: "row"}, t(k), EL("span", {}, t(sub))), cells(f));
  const range = x => [EL("b", {}, about3(x[0])), a.ex.length < 6 ? null : EL("span", {}, t("range", about3(x[1]), about3(x[2])))].filter(Boolean);
  const pct = v => num(100 * v, v < .0995 / 100 * 10 ? 2 : 1) + " %", weak = a.confidence === 0;
  return [EL("div", {class: "verdict" + (weak ? " weak" : "")}, EL("div", {class: "big", "aria-hidden": "true"}, a.strength),
      EL("div", {}, EL("h2", {}, t(weak ? "adviceWeak" : "advice", a.strength)), EL("p", {}, reasons(a).join(" ")),
        EL("p", {class: "conf"}, EL("i", {class: "on"}), EL("i", {class: a.confidence > 0 ? "on" : ""}), EL("i", {class: a.confidence > 1 ? "on" : ""}), EL("b", {}, t("conf" + a.confidence)), EL("span", {}, t(a.ex.length < 6 ? "confWhyFew" : !a.confidence && a.risk[a.strength - 1] === 2 ? "confWhyRisk" : "confWhy" + a.confidence))))),
    EL("div", {class: "tbox"}, EL("table", {class: "five", "aria-label": t("fiveCompared")}, EL("tbody", {},
      row("strength", "ofCleaning", v => EL("button", {class: v === force ? "on" : "", "aria-pressed": String(v === force), "aria-label": t("forceN", v), onclick: () => { A.force = v; ui(); }}, String(v))),
      row("clicksFixed", "perMinute", (v, i) => range(a.clicks[i])), row("cracklesFixed", "perMinute", (v, i) => range(a.crackles[i])),
      row("soundChanged", "shareOfMusic", (v, i) => EL("b", {}, pct(a.changed[i][0]))),
      row("riskMusic", "estimated", (v, i) => EL("b", {class: ["", "warn", "bad"][a.risk[i]], title: t("riskWhy" + a.risk[i])}, t("risk" + a.risk[i]))),
      row("listen", "whereItChanges", v => EL("button", {"aria-label": t("listen") + ", " + t("forceN", v), onclick: () => judge.open(mostChanged(a, v), v)}, t("listen")))))),
    EL("div", {class: "from"}, EL("div", {class: "hd"}, EL("h3", {}, t("whereFrom")), EL("div", {class: "lg"}, KIND.map((c, i) => EL("span", {}, EL("i", {style: "background:" + c}), t("kind" + i))), EL("span", {}, EL("i", {class: "out"}), t("cutPart")))),
      a.sides.map(x => { const f = sideOf(x.id), c = EL("canvas", {role: "img", "aria-label": t("excerptsOf", f.letter)}); sideDrawing(c, f, a); return EL("div", {class: "line"}, EL("b", {}, t("side", f.letter)), c); }),
      EL("p", {class: "note"}, t(["how", "howAll", "howMost"][a.stop || 0], a.ex.length)))];
}
const sideWaves = new Map();
async function sideDrawing(c, f, a) {
  const key = f.id + "/" + f.src.hash;
  const paint = () => {
    const w = sideWaves.get(key), W = c.width = Math.round(c.clientWidth * draw.dpr), H = c.height = Math.round(c.clientHeight * draw.dpr), x = c.getContext("2d");
    if (!W) return;
    x.fillStyle = "#0c1114"; x.fillRect(0, 0, W, H);
    const C = f.src.ch, n = 800, g = H * .47 / Math.max(.05, tops.get(f.id) || w && Math.max(...w) || 1);
    x.fillStyle = "#4d6b66";
    for (let i = 0; w && i < n; ++i) { let m = 0; for (let q = 0; q < C; ++q) m = Math.max(m, -w[3 * (i * C + q)], w[3 * (i * C + q) + 1]); x.fillRect(i * W / n, H / 2 - m * g, W / n + .5, Math.max(1, 2 * m * g)); }
    const k = W / f.src.frames;
    x.strokeStyle = "#a2b4b1"; x.lineWidth = draw.dpr;
    for (const [p, q] of [[0, f.trim.a], [f.trim.b, f.src.frames]]) if (q > p) x.strokeRect(p * k + 1, 1, Math.max(3, (q - p) * k - 2), H - 2);
    for (const e of a.ex) if (e.face === f.id) { x.fillStyle = KIND[e.kind]; x.fillRect(e.a * k, 0, Math.max(3 * draw.dpr, (e.b - e.a) * k), H); }
  };
  if (!sideWaves.has(key)) try { sideWaves.set(key, new Float32Array(await api("wave", undefined, {face: f.id, view: "before", a: 0, b: f.src.frames, w: 800}))); } catch (e) { /* drawn without it */ }
  requestAnimationFrame(paint);
}
// Excerpt where this strength changes the most compared with the one below.
function mostChanged(a, v) { let b = 0, m = -1; a.judge.forEach((j, i) => { const q = a.ex[j.i].at, d = Math.abs(q[v - 1][0] - (v > 1 ? q[v - 2][0] : 0)); if (d > m) { m = d; b = i; } }); return b; }
// The two neighbouring strengths that differ the most there.
function apart(e) { let b = 1; for (let s = 2; s < 5; ++s) if (e.at[s][1] > e.at[b][1]) b = s; return [b, b + 1]; }

// Strength chosen by the votes: the one with the least to blame on average, a damage counting
// twice as much as a click left. Only those judged at least half as often as the most judged.
function chosenByEar(votes, advice) {
  const n = {}, r = {most: 0, best: 0, judged: 0};
  for (let v = 1; v <= 5; ++v) n[v] = {clicks: 0, ok: 0, hurt: 0, all: 0};
  for (const e of Object.values(votes || {})) { let any = false; for (const [v, w] of Object.entries(e)) if (w && n[v]) { ++n[v][w]; ++n[v].all; any = true; } r.judged += any; }
  r.most = Math.max(...Object.values(n).map(x => x.all));
  const cost = v => (n[v].clicks + 2 * n[v].hurt) / n[v].all;
  for (let v = 1; v <= 5; ++v) if (n[v].all && n[v].all * 2 >= r.most) {
    const d = r.best ? cost(v) - cost(r.best) : -1;
    if (d < -1e-9 || (Math.abs(d) < 1e-9 && Math.abs(v - advice) < Math.abs(r.best - advice))) r.best = v;
  }
  r.n = n;
  return r;
}

// Listening to the excerpts: every version plays at the same time, one is heard.
const judge = {
  i: 0, ver: 0, last: 1, on: false, gen: 0, buf: null,   // ver: 0 original, 1 to 5, 6 removed
  a() { return analysis(); },
  blind() { return this.a().blind && !this.see; },   // see: opened from the table, on a given strength
  ex() { const a = this.a(); return a.ex[a.judge[this.i].i]; },
  order(i = this.i) {   // blind: another order for each excerpt, always the same one
    const a = this.a(), o = [1, 2, 3, 4, 5];
    if (!this.blind()) return o;
    let s = (a.ex[a.judge[i].i].a + 77 * i + 1) % 2147483647 || 1;
    for (let k = 4; k > 0; --k) { s = s * 48271 % 2147483647; const q = s % (k + 1); [o[k], o[q]] = [o[q], o[k]]; }
    return o;
  },
  async open(i = 0, v) {
    if (player.on) player.stop();
    A.screen = "judge"; this.stop();
    if (v) this.see = true;
    this.i = i; this.ver = v || this.order(i)[0]; this.last = this.ver; this.buf = null; this.failed = false;
    ui();
    await this.load();
  },
  load: attempt(async function () {
    const g = ++judge.gen;
   try {
    const e = judge.ex(), f = sideOf(e.face), get = () => Promise.all([0, 1, 2, 3, 4, 5].map(v => api("excerpt", undefined, {face: e.face, a: e.a, b: e.b, v})));
    let d;
    try { d = await get(); } catch (x) { if (x.message !== "no_excerpt") throw x; await sync(); await job("excerpt", {face: e.face, a: e.a, b: e.b}, t("j.excerpt"), {}); d = await get(); }
    if (g !== judge.gen) return;
    const C = f.src.ch, rate = f.src.rate, n = d[0].byteLength / 4 / C, fade = Math.round(rate * .005);
    judge.buf = d.map(x => { const s = new Float32Array(x), b = new AudioBuffer({numberOfChannels: C, length: n, sampleRate: rate}); for (let c = 0; c < C; ++c) { const o = b.getChannelData(c); for (let k = 0; k < n; ++k) o[k] = s[k * C + c] * Math.min(1, k / fade, (n - 1 - k) / fade); } return b; });
    judge.sec = n / rate; judge.pos = 0;
    ui();
    if (judge.want) { judge.want = false; judge.play(); }
   } catch (x) { if (g === judge.gen) { judge.failed = true; judge.paint(); } throw x; }
  }),
  async play() {
    if (!this.buf) { this.want = true; return; }
    const rate = this.buf[0].sampleRate;
    if (!this.ctx || this.rate !== rate) { if (this.ctx) this.ctx.close(); this.rate = rate; try { this.ctx = new AudioContext({sampleRate: rate, latencyHint: "interactive"}); } catch (e) { this.ctx = new AudioContext(); } this.out = this.ctx.createGain(); this.out.connect(this.ctx.destination); }
    await this.ctx.resume();
    if (this.on || !this.buf) return;
    this.volume();
    const at = this.ctx.currentTime + .05;
    this.gains = []; this.nodes = this.buf.map(b => { const s = this.ctx.createBufferSource(), g = this.ctx.createGain(); s.buffer = b; s.loop = true; s.connect(g); g.connect(this.out); this.gains.push(g); s.start(at, this.pos % this.sec); return s; });
    this.t0 = at - this.pos; this.on = true;
    this.mix(true); this.paint(); this.tick();
  },
  stop() { if (this.on) { this.pos = this.now(); for (const s of this.nodes) { try { s.stop(); } catch (e) { /* already ended */ } } } this.on = this.want = false; },
  now() { return Math.max(0, this.ctx.currentTime - (this.ctx.outputLatency || this.ctx.baseLatency || 0) - this.t0) % this.sec; },
  volume() { if (this.out) this.out.gain.value = Math.pow(Number($("vol").value) / 100, 2) * 1.4; },
  mix(now) { if (this.on) this.gains.forEach((g, k) => { const v = this.ver === 6 ? k === 0 ? 1 : k === this.last ? -1 : 0 : k === this.ver ? 1 : 0; if (now) g.gain.value = v; else g.gain.setTargetAtTime(v, this.ctx.currentTime, .004); }); },
  toggle() { if (this.on) { this.stop(); this.paint(); } else this.play(); },
  pick(v) { this.ver = v; if (v > 0 && v < 6) this.last = v; this.mix(); this.paint(); },
  vote(w) { if (this.ver < 1 || this.ver > 5) return; keepAnalysis(() => { const a = this.a(), e = a.votes[this.i] = a.votes[this.i] || {}; if (e[this.ver] === w) delete e[this.ver]; else e[this.ver] = w; if (!Object.keys(e).length) delete a.votes[this.i]; }); this.paint(); },
  go(i) { const was = this.on; this.stop(); this.open((i + this.a().judge.length) % this.a().judge.length).then(() => { if (was && A.screen === "judge") this.play(); }); },
  close(to = "") { this.stop(); ++this.gen; if (!to) this.see = false; A.screen = to; ui(); },
  tick() { if (!this.on || A.screen !== "judge") return; const h = $("jHead"); if (h) h.style.left = 100 * this.now() / this.sec + "%"; requestAnimationFrame(() => this.tick()); },
  name(e, i) { return t(i) + ", " + (doc.faces.length > 1 ? sideWord(e.face) + ", " : "") + time(e.a / sideOf(e.face).src.rate, 0); },
  paint() { if (A.screen === "judge") { const had = document.activeElement && document.activeElement.dataset ? document.activeElement.dataset.f : ""; $("full").replaceChildren(...this.view()); const e = had && $("full").querySelector(`[data-f="${had}"]`); if (e) e.focus(); this.wave(); } },
  view() {
    const a = this.a(), e = this.ex(), j = a.judge[this.i], ord = this.order(), mine = a.votes[this.i] || {}, done = Object.keys(a.votes).length, L = k => this.blind() ? "ABCDE"[ord.indexOf(k)] : String(k);
    const btn = (v, label, big) => EL("button", {class: (this.ver === v ? "on" : "") + (big ? " n" : ""), "data-f": "v" + v, "aria-pressed": String(this.ver === v), onclick: () => this.pick(v)}, label, EL("span", {}, mine[v] && big ? t("voted." + mine[v]) : ""));
    return [EL("header", {}, EL("button", {"data-f": "back", onclick: () => this.close()}, "‹ " + t("backToAdvice")), EL("h1", {}, t("judgeMyself")), EL("label", {class: "vol"}, t("volume"), EL("input", {type: "range", min: 0, max: 100, value: $("vol").value, oninput: x => { $("vol").value = x.target.value; this.volume(); $("vol").oninput(); }})),
        EL("label", {class: "switch"}, EL("input", {type: "checkbox", role: "switch", "data-f": "blind", checked: this.blind(), onchange: x => { this.see = false; keepAnalysis(() => { a.blind = x.target.checked; }); if (this.ver === 6) this.pick(this.last); else this.paint(); }}), EL("span", {}, t("blind")))),
      EL("div", {class: "cols"}, EL("nav", {"aria-label": t("excerpts")}, EL("h2", {}, t(done === 1 ? "judged1" : "judgedOf", done, a.judge.length)), a.judge.map((q, i) => { const x = a.ex[q.i], n = Object.keys(a.votes[i] || {}).length; return EL("button", {class: (i === this.i ? "on" : "") + (n ? " done" : ""), "data-f": "e" + i, "aria-current": i === this.i ? "true" : null, onclick: () => this.go(i)}, EL("b", {}, i + 1), EL("span", {}, t("kindOf" + x.kind), EL("i", {}, (doc.faces.length > 1 ? sideWord(x.face) + ", " : "") + time(x.a / sideOf(x.face).src.rate, 0))), EL("i", {}, n ? t(n > 1 ? "nVotes" : "oneVote", n) : "")); })),
        EL("section", {}, EL("div", {}, EL("h2", {}, this.name(e, "kindOf" + e.kind)), EL("p", {class: "note"}, j.random ? t("becauseRandom") : t("becauseDiffer", ...apart(e)))),
          EL("div", {class: "jwave"}, EL("canvas", {id: "jWave", role: "img", "aria-label": t("excerptWave")}), this.blind() ? EL("p", {}, t("marksHidden")) : null, EL("i", {id: "jHead", style: "left:" + (this.buf ? 100 * (this.on ? this.now() : this.pos || 0) / this.sec : 0) + "%"})),
          EL("div", {class: "jplay"}, EL("button", {class: "round", "data-f": "play", "aria-label": t(this.on ? "pause" : "play"), disabled: !this.buf, onclick: () => this.toggle()}, (() => { const s = SVG(this.on ? "M4 3h4v14H4zM12 3h4v14h-4z" : "M5 2.5 17 10 5 17.5z", 24); s.firstChild.setAttribute("fill", "currentColor"); return s; })()),
            EL("div", {class: "vers", role: "group", "aria-label": t("versions")}, btn(0, t("original")), ord.map(v => btn(v, L(v), true)), this.blind() ? null : btn(6, t("removed")))),
          this.failed ? EL("div", {class: "row"}, EL("button", {class: "main", style: "flex:none", "data-f": "again", onclick: () => this.open(this.i, this.see ? this.ver : undefined)}, t("prepareAgain"))) : EL("p", {class: "note"}, this.buf ? t("loopNote") : t("preparing")),
          EL("div", {}, EL("h3", {}, this.ver > 0 && this.ver < 6 ? t(this.blind() ? "askVersion" : "askForce", L(this.ver)) : t("pickVersion")), EL("div", {class: "votes"}, ["clicks", "ok", "hurt"].map(w => EL("button", {class: mine[this.ver] === w ? "on" : "", "data-f": "w" + w, style: "--c:" + VOTE[w], disabled: this.ver < 1 || this.ver > 5, "aria-pressed": String(mine[this.ver] === w), onclick: () => this.vote(w)}, t("vote." + w))))),
          EL("footer", {}, EL("span", {class: "note"}, t("stopAnytime")), EL("div", {class: "row"}, EL("button", {"data-f": "res", disabled: !done, onclick: () => this.close("votes")}, t("seeResult")), EL("button", {class: "main", "data-f": "next", onclick: () => this.go(this.i + 1)}, t("nextExcerpt"))))))];
  },
  wave() {
    const c = $("jWave");
    if (!c || !this.buf) return;
    const W = c.width = Math.round(c.clientWidth * draw.dpr), H0 = c.height = Math.round(c.clientHeight * draw.dpr), lane = 38 * draw.dpr, H = H0 - lane, x = c.getContext("2d"), C = this.buf[0].numberOfChannels, n = this.buf[0].length, blind = this.blind();
    const s = [...Array(C)].map((_, q) => this.buf[this.ver === 6 ? 0 : this.ver].getChannelData(q)), o = [...Array(C)].map((_, q) => this.buf[0].getChannelData(q)), y = [...Array(C)].map((_, q) => this.buf[this.last].getChannelData(q));
    let top = .05; for (const q of o) for (let i = 0; i < n; i += 7) top = Math.max(top, Math.abs(q[i]));
    x.fillStyle = this.ver === 6 ? "#3a4b4a" : "#86aaa2";
    // (blind: always the same drawing)
    for (let p = 0; p < W; p += 2) { let m = 0; for (const q of blind ? o : s) for (let i = Math.floor(p * n / W); i < (p + 2) * n / W; i += 3) m = Math.max(m, Math.abs(q[i] || 0)); x.fillRect(p, H / 2 - m / top * H * .46, 2, Math.max(1, m / top * H * .92)); }
    x.fillStyle = "#1a2327"; x.fillRect(0, H, W, lane); x.fillStyle = "#35444a"; x.fillRect(0, H, W, 1);
    if (blind || !this.ver) return;
    x.fillStyle = "#ff7a68";
    for (let p = 0; p < W; p += 3) { let m = 0; for (let q = 0; q < C; ++q) for (let i = Math.floor(p * n / W); i < (p + 3) * n / W; ++i) m = Math.max(m, Math.abs(o[q][i] - y[q][i]) || 0); if (m > 1e-5) { const h = clamp(4 + (20 * Math.log10(m) + 62) * .42, 4, 30) * draw.dpr; x.fillRect(p, H0 - 4 * draw.dpr - h, 3, h); } }
  }
};
function votesView() {
  const a = analysis(), r = chosenByEar(a.votes, a.strength), force = A.byEar && A.byEar.was === r.best ? A.byEar.force : r.best, many = doc.faces.length > 1, sides = doc.faces.filter(f => !missing.has(f.id));
  if (!A.voteScope || (A.voteScope !== "all" && !sideOf(A.voteScope))) A.voteScope = scopeOf(a);
  const what = A.voteScope === "all" ? many ? "cleanAlbum" : "cleanSide" : "cleanSideN", again = a.judge.map((_, i) => i).filter(i => ["clicks", "hurt"].includes((a.votes[i] || {})[r.best])), n = r.n[r.best] || {ok: 0, all: 0};
  return [EL("header", {}, EL("button", {onclick: () => judge.open(judge.i)}, "‹ " + t("backToListen")), EL("h1", {}, t("votesResult"))),
    EL("div", {class: "result"}, EL("section", {}, EL("h2", {}, t("earsChoose", r.best)), EL("p", {}, t("foundPerfect", n.ok, n.all) + " " + (r.best === a.strength ? t("sameAdvice") : t("otherAdvice", a.strength))),
        r.judged < 4 ? EL("p", {class: "warn"}, t("fewVotes", r.judged)) : null,
        F(t("cleanWith", force), seg(A.voteScope, [...(many ? [["all", t("allAlbum")]] : []), ...sides.map(f => [f.id, many ? t("side", f.letter) : t("wholeSide")])].map(([k, l]) => [many || k !== "all" ? k : "all", l]), v => { A.voteScope = v; ui(); })),
        EL("button", {class: "main", onclick: attempt(async () => { const ids = A.voteScope === "all" ? sides.map(f => f.id) : [A.voteScope]; P.strength = force; P.protect = 1; A.screen = ""; tool = "clean"; if (!ids.includes(face.id)) await showFace(ids[0]); ui(); await cleanSides(ids, {strength: force, protect: 1, short: false, part: null}); })}, t(what, A.voteScope !== "all" && many ? sideOf(A.voteScope).letter : "")),
        note(t("cleanLong"))),
      EL("section", {}, EL("div", {class: "lg"}, ["clicks", "ok", "hurt"].map(w => EL("span", {}, EL("i", {style: "background:" + VOTE[w]}), t("vote." + w)))),
        [1, 2, 3, 4, 5].map(v => EL("button", {class: "bar" + (v === force ? " on" : ""), "aria-pressed": String(v === force), "aria-label": t("barOf", v, r.n[v].clicks, r.n[v].ok, r.n[v].hurt), onclick: () => { A.byEar = {was: r.best, force: v}; ui(); }}, EL("b", {}, t("forceN", v)), EL("span", {}, r.n[v].all ? ["clicks", "ok", "hurt"].filter(w => r.n[v][w]).map(w => EL("i", {style: `flex:${r.n[v][w]} 1 0;background:${VOTE[w]}`}, r.n[v][w])) : EL("em", {}, t("notJudged"))))),
        again.length ? EL("footer", {}, EL("p", {}, t(again.length > 1 ? "notPerfectN" : "notPerfect1", r.best, again.length)), EL("button", {onclick: () => judge.open(again[0])}, t("listenAgain"))) : null))];
}
// Result instead of the drawing of the side; listening and votes over everything.
ui.analysis = () => {
  const a = tool === "analyse" && face && !missing.has(face.id) ? analysis() : null, v = $("advice"), f = $("full");
  if (!a || tool !== "analyse") { if (A.screen) judge.stop(); A.screen = ""; }
  v.hidden = tool !== "analyse" || !face || missing.has(face.id);
  const top = v.scrollTop;
  v.replaceChildren(...(v.hidden ? [] : a ? adviceView(a) : [EL("div", {class: "start"}, EL("h2", {}, t("whichForce")), EL("p", {}, t("analyseNote")), EL("button", {class: "main", onclick: runAnalysis}, t("analyse")))]));
  v.scrollTop = top;
  f.hidden = !A.screen;
  document.querySelectorAll("#top, main, body > footer").forEach(e => { e.inert = !!A.screen; });
  if (A.screen === "judge") judge.paint(); else f.replaceChildren(...(A.screen === "votes" ? votesView() : []));
};

// ---------- Interface ----------
function ui() {
  const had = document.activeElement && document.activeElement.closest && document.activeElement.closest("#tool input, #tool textarea") ? [...$("tool").querySelectorAll("input,textarea")].indexOf(document.activeElement) : -1;
  const open = !!(face && !missing.has(face.id)), any = !!(doc && doc.faces.length);
  // Tools and history.
  const mark = {protect: (face && face.protect || []).length || "", tracks: any ? doc.faces.reduce((s, f) => s + (f.marks || []).length, 0) || "" : "", hum: face && face.hum && face.hum.on ? "•" : "", rumble: face && face.rumble && face.rumble.on ? "•" : "", balance: face && face.balance ? "•" : "", clip: face && (face.layers || []).some(l => l.kind === "clip") ? "•" : ""};
  const scroll = $("tools").scrollTop;
  $("tools").replaceChildren(...GROUPS.map(([g, l]) => EL("section", {}, EL("h2", {}, t(g)), l.map(k => EL("button", {class: tool === k ? "on" : "", "aria-pressed": String(tool === k), disabled: k !== "batch" && !open, onclick: () => { tool = k; drag = k === "retouch" ? "freq" : drag === "freq" ? "time" : drag; ui(); draw.over(); $("panel").scrollTop = 0; }}, SVG(ICON[k]), EL("span", {}, t("tool." + k)), mark[k] ? EL("span", {class: "badge"}, String(mark[k])) : null)))),
    EL("section", {class: "hist"}, EL("h2", {}, t("history")), hist.map((h, i) => ({h, i})).slice(-60).map(({h, i}) => EL("button", {class: (i === hi ? "on" : "") + (i > hi ? " later" : ""), onclick: () => jump(i)}, EL("i"), EL("span", {}, h.label)))));
  $("tools").scrollTop = scroll;
  const cur = $("tools").querySelector(".hist .on"), box = $("tools").querySelector(".hist"); if (cur) box.scrollTop = cur.offsetTop - box.offsetTop - box.clientHeight + 60;
  // Sides.
  $("faces").replaceChildren(...(any ? [...doc.faces.map(f => EL("button", {role: "tab", class: (f === face || (face && f.id === face.id) ? "on" : "") + (missing.has(f.id) ? " bad" : ""), "aria-selected": String(!!face && f.id === face.id), title: f.src.path, onclick: () => showFace(f.id), ondblclick: () => faceDialog(f)}, f.whole && doc.faces.length === 1 ? t("wholeRecord") : t("side", f.letter))), EL("button", {title: t("openSides"), "aria-label": t("openSides"), onclick: askFiles}, "+"), face ? EL("button", {class: "quiet", onclick: () => faceDialog(face)}, "…") : null].filter(Boolean) : []));
  // Bar.
  $("modes").replaceChildren(...[["time", "M6 3v14M14 3v14M8 10h4"], ["freq", "M3.500 5.500h13v9h-13z"], ["pan", "M3 10h14M6 7l-3 3 3 3M14 7l3 3-3 3"]].map(([k, d]) => EL("button", {class: "ico" + (drag === k ? " on" : ""), title: t("drag." + k), "aria-label": t("drag." + k), "aria-pressed": String(drag === k), onclick: () => { drag = k; ui(); }}, SVG(d, 18))));
  $("undo").replaceChildren(SVG("M8 3 4 7l4 4M4 7h7a4.500 4.500 0 0 1 0 9H8", 18)); $("redo").replaceChildren(SVG("m12 3 4 4-4 4M16 7H9a4.500 4.500 0 0 0 0 9h3", 18));
  $("undo").disabled = hi <= 0; $("redo").disabled = hi >= hist.length - 1;
  for (const [id, k] of [["undo", "undo"], ["redo", "redo"]]) { $(id).title = t(k); $(id).setAttribute("aria-label", t(k)); }
  $("grip").title = t("panelGrip"); $("grip").setAttribute("aria-label", t("panelGrip"));
  $("fileInfo").replaceChildren(...(face ? [EL("strong", {title: face.src.path}, face.src.name), EL("span", {}, `${face.src.bits} bits, ${num(face.src.rate / 1000, face.src.rate % 1000 ? 1 : 0)} kHz, ${time(face.src.frames / face.src.rate, 0)}`), EL("span", {}, t("intact"))] : []));
  $("goExport").disabled = !open;
  // Panel.
  const ps = $("panel").scrollTop;
  $("tool").replaceChildren(...(tool === "batch" || open ? [EL("h2", {}, t("tool." + tool)), ...TOOLS[tool]().filter(Boolean)] : []));
  $("panel").scrollTop = ps;
  if (had >= 0) { const e = $("tool").querySelectorAll("input,textarea")[had]; if (e) e.focus(); }
  ui.repair(); ui.views(); ui.play(); info(); empty(); ui.analysis();
}
ui.views = () => $("views").replaceChildren(...["before", "after", "removed"].map((k, i) => EL("button", {class: mode === k ? "on" : "", "aria-pressed": String(mode === k), title: String(i + 1), onclick: () => setMode(k)}, t(k))));
ui.play = () => { $("play").replaceChildren((() => { const s = SVG(player.on ? "M4 3h4v14H4zM12 3h4v14h-4z" : "M5 2.5 17 10 5 17.5z", 20); s.firstChild.setAttribute("fill", "currentColor"); return s; })()); $("play").setAttribute("aria-label", t(player.on ? "pause" : "play")); };
ui.repair = () => {
  const show = face && !missing.has(face.id) && reps.length && !["analyse", "album", "export", "batch"].includes(tool);
  $("repair").hidden = !show;
  if (!show) return;
  const i = rep ? reps.indexOf(rep) : -1;
  $("repair").replaceChildren(EL("div", {class: "hd"}, EL("h2", {}, i >= 0 ? t("repairOf", i + 1, reps.length) : t("repairs", reps.length)), EL("div", {class: "row"}, EL("button", {"aria-label": t("prev"), title: t("prev"), onclick: () => stepRep(-1)}, "‹"), EL("button", {"aria-label": t("next"), title: t("next"), onclick: () => stepRep(1)}, "›"))),
    ...(rep ? [EL("canvas", {id: "repCanvas", role: "img", "aria-label": t("repairDrawing")}), EL("div", {class: "lg"}, EL("span", {class: "bad"}, t("before")), EL("span", {style: "color:var(--ink)"}, t("after")), EL("span", {}, time(secs(rep.a), 2)), EL("span", {}, num(1000 * secs(rep.n), 2) + " ms"), EL("span", {}, num(rep.db, 0) + " dB")),
      rep.prot ? note(t("inProtected")) : EL("button", {class: "line", onclick: () => setOff([rep], !rep.off, t(rep.off ? "h.again" : "h.music"))}, t(rep.off ? "repairAgain" : "wasMusic")), EL("div", {class: "row"}, EL("button", {onclick: listenRep}, t("hearIt")), EL("button", {onclick: () => { const c = rep.a + rep.n / 2, w = Math.max(rep.n * 3, fs() * .01); setView(c - w, c + w); }}, t("zoomIt")))] : [note(t("pickRepair"))]));
  if (rep) drawRep(rep);
};
const drawRep = async r => {
  const w = Math.max(Math.round(fs() * .0016), r.n), pos = Math.round(r.a - w), n = r.n + 2 * w, c = r.ch === 2 && face.src.ch === 2 ? 1 : 0, C = face.src.ch, l = (face.layers || []).find(x => x.id === r.l);
  try {
    const [b, a] = (await Promise.all(["before", "repaired"].map(v => api("pcm", undefined, {face: face.id, view: v, pos, n})))).map(x => new Float32Array(x));
    const cv = $("repCanvas"); if (!cv || rep !== r) return;
    const d = draw.dpr, q = cv.getBoundingClientRect(), W = cv.width = Math.round(q.width * d), H = cv.height = Math.round(q.height * d), x = cv.getContext("2d");
    let lo = 1e9, hi2 = -1e9; for (const s of [a, b]) for (let i = 0; i < n; ++i) { lo = Math.min(lo, s[i * C + c]); hi2 = Math.max(hi2, s[i * C + c]); }
    const k = (H - 14) / Math.max(1e-6, hi2 - lo);
    for (const [s, col, lw] of [[b, "#ff7a68", 1.6], [a, "#e8f0ed", 1.9]]) { if (s === a && r.off) x.globalAlpha = .3; x.strokeStyle = col; x.lineWidth = lw * d; x.lineJoin = "round"; x.beginPath(); for (let i = 0; i < n; ++i) x[i ? "lineTo" : "moveTo"](i / (n - 1) * W, H - 7 - (s[i * C + c] - lo) * k); x.stroke(); }
    void l;
  } catch (e) { /* the next one will do */ }
};
function info() {
  const s = sel && face, rows = [[t("start"), s ? time(secs(sel.a), 3) : "–"], [t("end"), s ? time(secs(sel.b), 3) : "–"], [t("length"), s ? num(secs(sel.b - sel.a), 3) + " s" : "–"], [t("freqs"), s ? band ? hz(band.f0) + " – " + hz(band.f1) : t("allFreqs") : "–"]];
  $("selInfo").replaceChildren(...rows.map(r => EL("dt", {}, r[0])), ...rows.map(r => EL("dd", {}, r[1])));
}
function empty() {
  const e = $("empty"), bad = face && missing.has(face.id);
  e.hidden = !!(face && !bad);
  if (e.hidden) { e.replaceChildren(); return; }
  if (bad) { e.replaceChildren(EL("div", {class: "drop"}, EL("h2", {}, t(missing.get(face.id) === "changed" ? "fileChanged" : "fileMissing", face.src.name)), EL("p", {}, face.src.path), EL("p", {}, t("fileMissingNote")), EL("div", {class: "row"}, EL("button", {class: "main", onclick: () => relocate(face)}, t("showFile")), EL("button", {onclick: () => removeFace(face)}, t("removeSide"))))); return; }
  if (e.dataset.on === lang && e.children.length) return;
  e.dataset.on = lang;
  const rec = EL("div", {class: "recent"});
  e.replaceChildren(EL("div", {class: "drop"}, EL("h2", {}, t("welcome")), EL("p", {}, t("welcomeNote")), EL("div", {class: "row"}, EL("button", {class: "main", onclick: askFiles}, t("openSides")), EL("button", {onclick: askProject}, t("openProject"))), rec));
  api("ls", undefined, {path: dirs.projects}).then(d => { const l = d.path === dirs.projects ? d.files.filter(f => /\.vcstudio$/.test(f.name)).slice(0, 8) : []; if (l.length) rec.replaceChildren(EL("h3", {}, t("recent")), ...l.map(f => EL("button", {onclick: () => openProject(d.path + "/" + f.name)}, f.name.replace(/\.vcstudio$/, "")))); }).catch(() => {});
}
function removeFace(f) { const id = f.id; if (player.on) player.stop(); commit(t("h.removeSide", f.letter), () => { doc.faces = doc.faces.filter(x => x.id !== id); }).then(() => showFace(doc.faces[0] && doc.faces[0].id)); }
function faceDialog(f) {
  const i = doc.faces.findIndex(x => x.id === f.id), l = EL("input", {value: f.letter, maxLength: 6});
  const move = d => { commit(t("h.order"), () => { const a = doc.faces; [a[i], a[i + d]] = [a[i + d], a[i]]; }); $("dlg").close(); };
  dialog(t("side", f.letter), note(f.src.path), EL("div", {class: "f"}, EL("label", {}, t("sideName")), l), EL("div", {class: "row"}, EL("button", {disabled: i <= 0, onclick: () => move(-1)}, "← " + t("earlier")), EL("button", {disabled: i >= doc.faces.length - 1, onclick: () => move(1)}, t("later") + " →"), EL("button", {class: "bad", onclick: () => { $("dlg").close(); removeFace(f); }}, t("removeSide"))),
    [[t("cancel"), null], [t("save"), () => { const v = l.value.trim(); if (v && v !== f.letter) commit(t("h.order"), () => { doc.faces[i].letter = v; }); }, true]]);
}
function closeMenus() { document.querySelectorAll("#menus .drop").forEach(e => e.remove()); }
function menus() {
  const all = [["file", [["openSides", askFiles, "Ctrl+O"], ["openProject", askProject], ["newProject", newProject], null, ["saveAs", saveAs, "", () => doc.faces.length], ["export", () => { tool = "export"; ui(); }, "Ctrl+E", () => face], ["cueOnly", () => cueDialog(), "", () => face && !lacking()], null, ["quit", () => { api("quit", {}).catch(() => {}); saved(""); document.body.replaceChildren(EL("p", {style: "padding:40px;font-size:18px"}, t("bye"))); window.close(); }]]],
    ["edit", [["undo", () => jump(hi - 1), "Ctrl+Z", () => hi > 0], ["redo", () => jump(hi + 1), "Ctrl+Y", () => hi < hist.length - 1], null, ["selectAll", () => select(face.trim.a, face.trim.b), "Ctrl+A", () => face], ["protectSel", protect, "P", () => sel], ["addMark", addMark, "M", () => face]]],
    ["display", [["wholeSide", () => setView(0, face.src.frames), "0", () => face], ["zoomSel", () => { const m = (sel.b - sel.a) * .1; setView(sel.a - m, sel.b + m); }, "S", () => sel], ["zoomIn", () => zoom(.5), "+", () => face], ["zoomOut", () => zoom(2), "−", () => face], null, ["language", () => setLang(lang === "fr" ? "en" : "fr")]]],
    ["help", [["keys", keysDialog, "F1"], ["about2", aboutDialog]]]];
  $("menus").replaceChildren(...all.map(([k, items]) => {
    const box = EL("div", {}, EL("button", {"aria-haspopup": "true", onclick: () => { const was = box.querySelector(".drop"); closeMenus(); if (was) return; box.append(EL("div", {class: "drop", role: "menu"}, items.map(x => x ? EL("button", {role: "menuitem", disabled: x[3] ? !x[3]() : false, onclick: () => { closeMenus(); x[1](); }}, EL("span", {}, t(x[0])), x[2] ? EL("kbd", {}, x[2]) : null) : EL("hr")))); }}, t("menu." + k)));
    return box;
  }));
}
function setLang(l) {
  lang = l; settings.lang = l; api("settings", {lang: l}).catch(() => {});
  document.documentElement.lang = l;
  document.querySelectorAll("[data-t]").forEach(e => { e.textContent = t(e.dataset.t); });
  $("center").dataset.drop = t("dropHere"); $("levels").setAttribute("aria-label", t("levels"));
  menus(); $("empty").dataset.on = ""; ui(); clock(); draw.over(); draw.ruler();
}

function setupKeys() {
  addEventListener("keydown", e => {
    const inField = e.target.closest && e.target.closest("input:not([type=range]):not([type=checkbox]), textarea, select, dialog[open]"), c = e.ctrlKey || e.metaKey, k = e.key;
    if (A.screen && !document.querySelector("dialog[open]")) {   // listening to the excerpts
      if (k === "Escape") { e.preventDefault(); return judge.close(); }
      if (A.screen !== "judge" || c || inField) return;
      const o = judge.order(), i = "abcde".indexOf(k.toLowerCase()), v = k >= "1" && k <= "5" ? o[k - 1] : k.length === 1 && i >= 0 ? o[i] : k.toLowerCase() === "o" ? 0 : k.toLowerCase() === "r" && !judge.blind() ? 6 : -1;
      if (v >= 0) { e.preventDefault(); judge.pick(v); }
      else if (k === " ") { e.preventDefault(); if (judge.buf) judge.toggle(); }
      else if ((k === "ArrowDown" || k === "ArrowUp") && e.target.type !== "range") { e.preventDefault(); judge.go(judge.i + (k === "ArrowDown" ? 1 : -1)); }
      return;
    }
    if (k === "Escape") { closeMenus(); if (!inField && sel) { select(null); ui(); } return; }
    if (c && k.toLowerCase() === "e" && face) { tool = "export"; ui(); e.preventDefault(); return; }
    if (inField) return;
    const go = f => { e.preventDefault(); f(); };
    if (c) { if (k.toLowerCase() === "z") go(() => jump(hi + (e.shiftKey ? 1 : -1))); else if (k.toLowerCase() === "y") go(() => jump(hi + 1)); else if (k.toLowerCase() === "o") go(askFiles); else if (k.toLowerCase() === "a" && face) go(() => { select(face.trim.a, face.trim.b); ui(); }); else if (k.toLowerCase() === "s") go(() => sync().then(() => saved(t("saved")))); return; }
    if (k === "F1") return go(keysDialog);
    if (!face || missing.has(face.id)) return;
    if (k === " ") { if (e.target.tagName === "BUTTON" && e.target.id !== "play") e.target.blur(); return go(() => player.toggle()); }
    if (k === "1" || k === "2" || k === "3") return go(() => setMode(["before", "after", "removed"][k - 1]));
    if (k === "+" || k === "=") return go(() => zoom(.5, player.on ? head : undefined)); if (k === "-" || k === "−") return go(() => zoom(2)); if (k === "0") return go(() => setView(0, face.src.frames));
    if (k === "s" || k === "S") return sel && go(() => { const m = (sel.b - sel.a) * .1; setView(sel.a - m, sel.b + m); });
    if (k === "m" || k === "M") return go(addMark); if (k === "p" || k === "P") return sel && go(protect); if (k === "l" || k === "L") return go(() => $("loop").click());
    if (k === "n" || k === "N") return go(() => stepRep(1)); if (k === "b" || k === "B") return go(() => stepRep(-1)); if ((k === "x" || k === "X") && rep && !rep.prot) return go(() => setOff([rep], !rep.off, t(rep.off ? "h.again" : "h.music")));
    if (e.target.type === "range") return;
    if (k === "ArrowLeft" || k === "ArrowRight") return go(() => { const w = view.b - view.a, d = (k === "ArrowLeft" ? -1 : 1) * w * (e.shiftKey ? .5 : .1); setView(view.a + d, view.b + d); });
    if (k === "Home") go(() => { player.seek(face.trim.a); reveal(face.trim.a); }); if (k === "End") go(() => { player.seek(Math.max(face.trim.a, face.trim.b - 5 * fs())); reveal(head); });
  });
}
function setupDrop() {
  let n = 0;
  const files = e => e.dataTransfer && [...e.dataTransfer.types].includes("Files");
  addEventListener("dragenter", e => { if (files(e)) { ++n; document.body.classList.add("drag"); e.preventDefault(); } });
  addEventListener("dragover", e => { if (files(e)) e.preventDefault(); });
  addEventListener("dragleave", e => { if (files(e) && --n <= 0) { n = 0; document.body.classList.remove("drag"); } });
  addEventListener("drop", attempt(async e => {
    if (!files(e)) return;
    e.preventDefault(); n = 0; document.body.classList.remove("drag");
    const all = [...e.dataTransfer.files], im = all.find(f => /\.(jpe?g|png)$/i.test(f.name)), au = all.filter(f => /\.(flac|wav|wave)$/i.test(f.name)).sort((a, b) => a.name < b.name ? -1 : 1);
    if (im && doc.faces.length) await setCover(await im.arrayBuffer());
    if (!au.length) { if (!im) toast(t("e.unreadable"), true); return; }
    const paths = [];
    for (const f of au) { $("jobName").textContent = t("copying", f.name); $("jobBar").style.width = "0"; $("jobEta").textContent = ""; $("job").hidden = false; try { paths.push((await api("upload", f, {name: f.name})).path); } finally { $("job").hidden = true; } }
    await openFiles(paths);
  }));
}
// Right panel: as wide as wanted (mouse, touch, arrow keys; double click: usual width).
function setupGrip() {
  const g = $("grip"), p = $("panel"), usual = 306;
  const most = () => Math.max(260, Math.min(900, innerWidth - $("tools").offsetWidth - 380));
  let want = settings.panel || 0, raf = 0;
  const show = () => { p.style.width = want ? clamp(want, 260, most()) + "px" : ""; g.setAttribute("aria-valuenow", String(p.offsetWidth)); cancelAnimationFrame(raf); raf = requestAnimationFrame(() => { draw.size(); draw.all(); if (face) { draw.later(); draw.fetchOver(); } }); };
  const set = (w, done) => { want = w && Math.round(clamp(w, 260, most())); show(); if (done) { settings.panel = want; api("settings", {panel: want}).catch(() => {}); } };
  g.onpointerdown = e => {
    if (e.button) return;
    e.preventDefault(); g.focus({preventScroll: true}); g.setPointerCapture(e.pointerId); g.classList.add("on");
    const x0 = e.clientX, w0 = p.offsetWidth;
    let moved = false;
    g.onpointermove = m => { if (moved || Math.abs(m.clientX - x0) > 2) { moved = true; set(w0 + x0 - m.clientX); } };
    g.onpointerup = g.onpointercancel = () => { g.onpointermove = g.onpointerup = g.onpointercancel = null; g.classList.remove("on"); if (moved) set(want, true); };
  };
  g.ondblclick = () => set(0, true);
  g.onkeydown = e => { const d = {ArrowLeft: 20, ArrowRight: -20}[e.key]; if (d) { e.preventDefault(); e.stopPropagation(); set(p.offsetWidth + d, true); } else if (e.key === "Home") { e.preventDefault(); e.stopPropagation(); set(usual, true); } };
  addEventListener("resize", show);
  show();
}
async function boot() {
  setupMouse(); setupKeys(); setupDrop();
  await listen();   // first: nothing said by the program must be lost
  const b = await api("boot");
  settings = b.settings || {}; version = b.version; dirs = {albums: b.albums, projects: b.projects}; project = b.project; session = b.session; page = b.page;
  lang = settings.lang || ((navigator.language || "en").toLowerCase().startsWith("fr") ? "fr" : "en");
  doc = newDoc();
  $("play").onclick = () => player.toggle();
  $("loop").onclick = () => { $("loop").classList.toggle("on"); if (player.on) player.refresh(); };
  $("vol").value = settings.vol ?? 80; $("vol").oninput = () => { player.volume(); clearTimeout(boot.v); boot.v = setTimeout(() => api("settings", {vol: Number($("vol").value)}).catch(() => {}), 700); };
  $("zt").oninput = () => { if (!face) return; const N = face.src.frames, w = N * Math.pow(minSpan / N, $("zt").value / 1000), c = head > view.a && head < view.b ? head : (view.a + view.b) / 2, r = (c - view.a) / (view.b - view.a); setView(c - r * w, c - r * w + w, {slider: true}); };
  $("zf").oninput = () => face && setBandView(Number($("zf").value));
  $("lum").oninput = () => { draw.colors(); if (draw.specD) { draw.paint(); draw.spec(); } };
  $("all").onclick = () => face && setView(0, face.src.frames);
  $("undo").onclick = () => jump(hi - 1); $("redo").onclick = () => jump(hi + 1);
  $("goExport").onclick = () => { tool = "export"; ui(); $("panel").scrollTop = 0; };
  $("jobStop").onclick = () => api("cancel", {}).catch(() => {});
  document.addEventListener("pointerdown", e => { if (!e.target.closest("#menus")) closeMenus(); });
  addEventListener("resize", () => { draw.size(); draw.all(); if (face) { draw.later(); draw.fetchOver(); } });
  setupGrip();
  setLang(lang); draw.size(); draw.all();
  document.fonts.ready.then(() => draw.over());
  // Page loaded again: the program still has the project.
  if (b.doc && b.doc.faces && b.doc.faces.length) {
    doc = b.doc;
    missing = new Map(b.missing.map(m => [m.face, m.why]));
    hist = [{label: t("h.project"), doc: snap(), at: 0}]; hi = 0;
    await showFace(doc.faces[0].id); plan();
  }
  if (b.job && b.job.kind) await resume(b.job);
  const pr = b.open.filter(p => /\.vcstudio$/i.test(p)), au = b.open.filter(p => /\.(flac|wav|wave)$/i.test(p)).sort();
  if (pr.length) await openProject(pr[0]); else if (au.length) await openFiles(au);
}
boot().catch(e => toast(errText(e.message), true));
