// The viewer of an interactive HTML export (io/html_export.cpp): draws the figure
// of the page on a canvas and lets the reader zoom, pan and read values.
//
// It loads nothing and knows no HTML of the figure: every text is drawn, or set as
// textContent.  Layout, frame and ticks follow core/figure_layout.cpp,
// draw/axes_frame.cpp, core/axis_ticks.cpp and core/datetime_ticks.cpp;
// tests/unit/test_html_export.cpp compares the ticks with those of the C++ code.
// Dates are in the zone of the figure, or without one: never in that of the browser.
(function () {
'use strict';

const fig = JSON.parse(document.getElementById('figure').textContent);
const theme = fig.theme;
const stage = document.getElementById('stage');
const foot = document.getElementById('foot');
const FAMILY = 'Inter, system-ui, sans-serif';
const LINE = 1.25;              // line height of plot text
const SETTLE_MS = 400;          // labels may take less room again after this long without a move

// ─── Numbers of the page ────────────────────────────────────────────────────

function decode(index) {
  const text = atob(fig.data[index]);
  const bytes = new Uint8Array(text.length);
  for (let i = 0; i < text.length; ++i) bytes[i] = text.charCodeAt(i);
  return bytes;
}
const columns = new Map();
// A column of numbers: v[i] + o.
function column(ref) {
  if (!ref) return null;
  const key = ref.join();
  let c = columns.get(key);
  if (!c) {
    const bytes = decode(ref[0]);
    const v = ref[1] === 1 ? bytes : ref[1] === 8 ? new Float64Array(bytes.buffer) : new Float32Array(bytes.buffer);
    c = { v, o: ref[2], n: v.length, key };
    columns.set(key, c);
  }
  return c;
}
// Whether the values only go up and have no gap: then the part in view is one run.
function sorted(c) {
  if (c.sorted === undefined) {
    c.sorted = true;
    for (let i = 0; i < c.n && c.sorted; ++i) c.sorted = Number.isFinite(c.v[i]) && (i === 0 || c.v[i] >= c.v[i - 1]);
  }
  return c.sorted;
}
// The first of the indices from lo to n that is not `before` a place.
function firstNot(lo, n, before) {
  while (lo < n) {
    const mid = (lo + n) >> 1;
    if (before(mid)) lo = mid + 1; else n = mid;
  }
  return lo;
}
// First index whose value is not below x.
function lowerBound(v, x) { return firstNot(0, v.length, (i) => v[i] < x); }

// ─── Text ───────────────────────────────────────────────────────────────────

const ruler = document.createElement('canvas').getContext('2d');
const widths = new Map();
const face = (cssPx, bold) => (bold ? 'bold ' : '') + cssPx + 'px ' + FAMILY;
function rawWidth(text, cssPx, bold) {
  const key = (bold ? 'b' : '') + cssPx + '|' + text;
  let w = widths.get(key);
  if (w === undefined) {
    if (widths.size > 20000) widths.clear();
    ruler.font = face(cssPx, bold);
    w = ruler.measureText(text).width;
    widths.set(key, w);
  }
  return w;
}
// Runs of a text with math, with their places: [text, x, font px, raise].
function runs(t, cssPx, bold) {
  const out = [];
  let x = 0, back = 0, widest = 0;
  for (const [text, scale, shift, kind] of t) {
    if (kind === 1) { back = x; widest = 0; }
    else if (kind === 2) { widest = x; x = back; }
    else if (kind === 3) { x = Math.max(x, widest); }
    else {
      out.push([text, x, cssPx * scale, cssPx * shift]);
      x += rawWidth(text, cssPx * scale, bold);
    }
  }
  return { out, w: x };
}
function cssWidth(t, cssPx, bold) { return typeof t === 'string' ? rawWidth(t, cssPx, bold) : runs(t, cssPx, bold).w; }
// px is a size of the figure: the height from the top of the font to its bottom.
function textWidth(t, px, bold) { return cssWidth(t, px * fig.em, bold); }
function plain(t) { return typeof t === 'string' ? t : t.map((r) => (r[3] === 0 ? r[0] : '')).join(''); }

// h: 0 left, 1 centre, 2 right of x; v: 0 top, 1 middle, 2 bottom of y.
function drawText(ctx, t, x, y, px, color, h, v, turn, halo, bold) {
  if (!t.length) return;
  const css = px * fig.em;
  ctx.save();
  ctx.translate(x, y);
  if (turn) ctx.rotate(-turn * Math.PI / 180);
  const base = [0.8, 0.3, -0.2][v] * px;
  const parts = typeof t === 'string' ? { out: [[t, 0, css, 0]], w: h ? rawWidth(t, css, bold) : 0 } : runs(t, css, bold);
  const left = -parts.w * h / 2;
  ctx.textBaseline = 'alphabetic';
  if (halo) {
    ctx.strokeStyle = halo.color;
    ctx.lineWidth = 2 * halo.w;
    ctx.lineJoin = 'round';
  }
  ctx.fillStyle = color;
  for (const pass of halo ? [1, 0] : [0])
    for (const [text, dx, size, raise] of parts.out) {
      ctx.font = face(size, bold);
      if (pass) ctx.strokeText(text, left + dx, base - raise);
      else ctx.fillText(text, left + dx, base - raise);
    }
  ctx.restore();
}
// The text at most `room` wide: smaller down to `least`, then cut off.
function fit(t, px, least, room, bold) {
  let w = textWidth(t, px, bold);
  if (w <= room) return { t, px };
  const small = Math.max(least, px * room / w);
  if (textWidth(t, small, bold) <= room + 0.5) return { t, px: small };
  const chars = Array.from(plain(t));
  let lo = 0, hi = chars.length;
  while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    if (textWidth(chars.slice(0, mid).join('') + '…', least, bold) <= room) lo = mid; else hi = mid - 1;
  }
  return { t: lo ? chars.slice(0, lo).join('') + '…' : '', px: least, cut: true };
}
// A text with math as elements.
function setText(el, t) {
  if (typeof t === 'string') { el.textContent = t; return; }
  for (const [text, scale, shift, kind] of t) {
    if (kind) continue;
    const s = document.createElement('span');
    s.className = 'math';
    s.style.fontSize = scale + 'em';
    s.style.top = -shift / scale + 'em';
    s.textContent = text;
    el.append(s);
  }
}

// ─── Number formats ─────────────────────────────────────────────────────────

const SUPER = '⁰¹²³⁴⁵⁶⁷⁸⁹';
function superscript(e) { return (e < 0 ? '⁻' : '') + String(Math.abs(e)).replace(/\d/g, (d) => SUPER[d]); }
function pow10(e) { return Number('1e' + e); }
function clean(v) { return v === 0 || !Number.isFinite(v) ? v : Number(v.toPrecision(14)); }
// As %.<digits>g
function general(v, digits) {
  if (!Number.isFinite(v)) return Number.isNaN(v) ? 'nan' : v > 0 ? 'inf' : '-inf';
  if (v === 0) return '0';
  const [mantissa, exp] = v.toExponential(digits - 1).split('e');
  const e = Number(exp);
  const trim = (s) => (s.includes('.') ? s.replace(/\.?0+$/, '') : s);
  if (e < -4 || e >= digits) return trim(mantissa) + 'e' + (e < 0 ? '-' : '+') + String(Math.abs(e)).padStart(2, '0');
  return trim(v.toFixed(Math.max(0, digits - 1 - e)));
}
function readout(v) {
  const a = Math.abs(v);
  return a >= 1e6 && a < 1e12 ? v.toFixed(3).replace(/\.?0+$/, '') : general(v, 6);
}
function comma(s) { return fig.comma ? s.replace(/\./g, ',') : s; }

// ─── Ticks (core/axis_ticks.cpp) ────────────────────────────────────────────

const MAX_TICKS = 200, CHAR_PX = 8, LABEL_GAP = 16;

function chooseFormat(at, step, lo, hi) {
  const fmt = { offset: 0, exponent: 0, decimals: 0 };
  if (!at.length || !(step > 0) || !Number.isFinite(step)) return fmt;
  const span = Math.max(hi - lo, step);
  const most = Math.max(Math.abs(lo), Math.abs(hi));
  if (fig.numbers === 0 && ((lo > 0 && hi > 0) || (lo < 0 && hi < 0)) && most >= 1e4 * span) {
    const p = pow10(Math.floor(Math.log10(span)) + 1);
    const inside = Math.ceil(lo / p) * p;
    fmt.offset = clean(inside < hi ? inside : Math.floor(lo / p) * p);
  }
  let mag = 0;
  for (const v of at) mag = Math.max(mag, Math.abs(v - fmt.offset));
  if (mag > 0 && Number.isFinite(mag)) {
    const e = Math.floor(Math.log10(mag) + 1e-9);
    if (fig.numbers === 1 || (fig.numbers === 0 && (e >= 6 || e <= -4))) fmt.exponent = e;
  }
  const s = step / pow10(fmt.exponent);
  for (; fmt.decimals < 15; ++fmt.decimals) {
    const x = s * pow10(fmt.decimals);
    const r = Math.round(x);
    if (r >= 1 && Math.abs(x - r) <= 1e-6 * Math.max(1, x)) break;
  }
  return fmt;
}
function tickLabel(v, fmt) {
  let x = (v - fmt.offset) / pow10(fmt.exponent);
  if (Math.abs(x) < 0.5 * pow10(-fmt.decimals)) x = 0;
  return comma(x.toFixed(fmt.decimals));
}
function compactNumber(a) {
  if (a >= 1e-3 && a < 1e5) return general(a, 14);
  let e = Math.floor(Math.log10(a));
  let m = general(a / pow10(e), 14);
  if (m === '10') { m = '1'; ++e; }
  return m === '1' ? '10' + superscript(e) : m + '×10' + superscript(e);
}
function offsetLabel(fmt) {
  let out = fmt.exponent ? '×10' + superscript(fmt.exponent) : '';
  if (fmt.offset) out += (out ? ' ' : '') + (fmt.offset > 0 ? '+' : '-') + comma(compactNumber(Math.abs(fmt.offset)));
  return out;
}
function labelled(at, step, lo, hi) {
  const fmt = chooseFormat(at, step, lo, hi);
  return { at, labels: at.map((v) => tickLabel(v, fmt)), offset: offsetLabel(fmt) };
}
function indexRange(lo, hi, step) {
  const a = Math.ceil(lo / step - 1e-9), b = Math.floor(hi / step + 1e-9);
  return Number.isFinite(a) && Number.isFinite(b) && Math.abs(a) <= 9e15 && Math.abs(b) <= 9e15 ? [a, b] : null;
}
function tickCount(lo, hi, step) {
  const r = indexRange(lo, hi, step);
  return r ? Math.max(0, r[1] - r[0] + 1) : 0;
}
function multiples(lo, hi, step, most) {
  const out = [], r = indexRange(lo, hi, step);
  if (r) for (let i = r[0]; i <= r[1] && i - r[0] < most; ++i) {
    const v = i * step;
    out.push(Math.abs(v) < step * 1e-6 ? 0 : v);
  }
  return out;
}
function stepCandidates(raw, whole) {
  let k0 = Math.floor(Math.log10(raw)) - 1;
  if (whole) k0 = Math.max(k0, 0);
  const out = [];
  for (let k = k0; k <= k0 + 6; ++k) for (const m of whole ? [1, 2, 5] : [1, 2, 2.5, 5]) out.push(clean(m * pow10(k)));
  return out.filter(Number.isFinite);
}
function longest(labels) { return labels.reduce((n, l) => Math.max(n, Array.from(l).length), 0) * CHAR_PX; }
function nearestStep(steps, raw) {
  let best = 0;
  steps.forEach((s, i) => { if (Math.abs(Math.log(s / raw)) < Math.abs(Math.log(steps[best] / raw))) best = i; });
  return best;
}
// o: {px, target, side: labels side by side, whole: categories, cats, least: with so
// many whole numbers in the range no ticks between them}
function linearTicks(lo, hi, o) {
  if (!Number.isFinite(lo) || !Number.isFinite(hi)) return { at: [], labels: [], offset: '' };
  if (hi < lo) [lo, hi] = [hi, lo];
  const range = hi - lo;
  const most = Math.max(Math.abs(lo), Math.abs(hi));
  const middle = () => { const m = lo * 0.5 + hi * 0.5; return { at: [m], labels: [general(m, 15)], offset: '' }; };
  if (range < Math.max(most * Number.EPSILON * 16, 1e-300)) return middle();
  const px = o.px > 1 ? o.px : 540;
  const perUnit = px / range, raw = range * o.target / px;
  if (!Number.isFinite(raw)) return middle();
  if (o.whole && o.cats.length) {
    const tol = range * 1e-9;
    const seen = o.cats.filter((c) => c >= lo - tol && c <= hi + tol);
    if (seen.length && seen.length <= 100) {
      let gap = 1;
      for (let i = 1; i < seen.length; ++i) gap = i === 1 ? seen[1] - seen[0] : Math.min(gap, seen[i] - seen[i - 1]);
      const cat = labelled(seen, gap, lo, hi);
      const need = o.side ? Math.max(30, longest(cat.labels) + LABEL_GAP) : 30;
      if (seen.length === 1 || gap * perUnit >= need) return cat;
    }
  }
  const whole = o.whole && range >= 2;
  const steps = stepCandidates(raw, whole || (o.least > 0 && Math.floor(hi) - Math.ceil(lo) + 1 >= o.least));
  let i = 0;
  if (whole) while (i + 1 < steps.length && steps[i] * perUnit < 30) ++i;
  else i = nearestStep(steps, raw);
  while (tickCount(lo, hi, steps[i]) < 2 && i > 0 && steps[i - 1] * perUnit >= 0.35 * o.target) --i;
  const build = () => labelled(multiples(lo, hi, steps[i], MAX_TICKS), steps[i], lo, hi);
  let r = build();
  while (i + 1 < steps.length) {
    if ((!o.side || steps[i] * perUnit >= longest(r.labels) + LABEL_GAP) && r.at.length < MAX_TICKS) break;
    ++i;
    r = build();
  }
  return r;
}

// ── Square-root axes ──

function ssqrt(v) { return v < 0 ? -Math.sqrt(-v) : Math.sqrt(v); }
function is125(s) {
  if (!(s > 0) || !Number.isFinite(s)) return false;
  const m = clean(s / pow10(Math.floor(Math.log10(s) + 1e-9)));
  return m === 1 || m === 2 || m === 5;
}
function sqrtValues(lo, hi, px, raw, gapPx, splitPx, whole) {
  const steps = stepCandidates(raw, whole).filter(is125);
  let at = [], finest = 0;
  for (let i = nearestStep(steps, raw); i < steps.length; ++i) {
    if (tickCount(lo, hi, steps[i]) > MAX_TICKS) continue;
    const t = multiples(lo, hi, steps[i], MAX_TICKS + 1);
    if (t.length < 2) break;
    if (t.every((v, k) => !k || px(v) - px(t[k - 1]) >= gapPx)) { at = t; finest = steps[i]; break; }
  }
  if (at.length < 2) return null;
  const work = [];
  if (lo < at[0]) work.push([lo, at[0], finest, false, true]);
  for (let i = 1; i < at.length; ++i) work.push([at[i - 1], at[i], finest, true, true]);
  if (at[at.length - 1] < hi) work.push([at[at.length - 1], hi, finest, true, false]);
  while (work.length && at.length < MAX_TICKS) {
    const [a, b, step, aTick, bTick] = work.pop();
    if (px(b) - px(a) < splitPx) continue;
    for (const d of [2, 2.5, 5, 10]) {
      const s = clean(step / d);
      if (!is125(s) || (whole && s < 1)) continue;
      const tol = s * 1e-6;
      const cand = multiples(a, b, s, MAX_TICKS + 1).filter((v) => (v > a + tol || !aTick) && (v < b - tol || !bTick));
      if (!cand.length || cand.length > 64) continue;
      cand.sort((x, y) => Math.abs(x) - Math.abs(y));
      const inner = [];
      for (const v of cand)
        if ((!aTick || px(v) - px(a) >= gapPx) && (!bTick || px(b) - px(v) >= gapPx)
            && inner.every((u) => Math.abs(px(v) - px(u)) >= gapPx)) inner.push(v);
      if (!inner.length) continue;
      inner.sort((x, y) => x - y);
      finest = Math.min(finest, s);
      work.push([a, inner[0], s, aTick, true]);
      for (let i = 1; i < inner.length; ++i) work.push([inner[i - 1], inner[i], s, true, true]);
      work.push([inner[inner.length - 1], b, s, true, bTick]);
      at.push(...inner);
      break;
    }
  }
  return { at: at.sort((x, y) => x - y), finest };
}
function sqrtTicks(lo, hi, o) {
  if (hi < lo) [lo, hi] = [hi, lo];
  const a = ssqrt(lo), span = ssqrt(hi) - a;
  const px = o.px > 1 ? o.px : 540, raw = (hi - lo) * o.target / px;
  if (!(span > 0) || !Number.isFinite(span) || (o.whole && o.cats.length) || !(raw > 0) || !Number.isFinite(raw))
    return linearTicks(lo, hi, o);
  let gap = 0.5 * o.target, r = null;
  for (let pass = 0; pass < 4; ++pass) {
    const t = sqrtValues(lo, hi, (v) => (ssqrt(v) - a) / span * px, raw, gap, Math.max(2 * o.target, 2 * gap),
                         o.whole && hi - lo >= 2);
    if (!t) return linearTicks(lo, hi, o);
    r = labelled(t.at, t.finest, lo, hi);
    const need = longest(r.labels) + LABEL_GAP;
    if (!o.side || need <= gap) break;
    gap = need;
  }
  return r;
}

// ── Logarithmic axes (core/axes.cpp) ──

function logTicks(lo, hi, base, o) {
  if (hi < lo) [lo, hi] = [hi, lo];
  if (!(lo > 0) || !(hi > lo) || !Number.isFinite(hi)) {
    const v = lo > 0 ? lo : 1;
    return { at: [v], labels: [general(v, 6)], offset: '' };
  }
  const log = base === 2 ? Math.log2 : Math.log10;
  const first = Math.ceil(log(lo) - 1e-9), last = Math.min(Math.floor(log(hi) + 1e-9), 1023);
  if (last - first < 1) {
    const r = linearTicks(lo, hi, o);
    const keep = r.at.map((v) => v > 0);
    const out = { at: r.at.filter((v, i) => keep[i]), labels: r.labels.filter((l, i) => keep[i]), offset: r.offset };
    return out.at.length ? out : { at: [lo], labels: [general(lo, 6)], offset: '' };
  }
  const stride = Math.ceil((last - first + 1) / 8);
  const e = [];
  for (let k = Math.ceil(first / stride) * stride; k <= last; k += stride) e.push(k === 0 ? 0 : k);
  const simple = e.every((k) => k >= -4 && k <= (base === 10 ? 4 : 16));
  return {
    at: e.map((k) => (base === 10 ? pow10(k) : Math.pow(2, k))),
    labels: e.map((k) => (simple ? Math.pow(base, k).toFixed(Math.max(0, -k)) : base + superscript(k))),
    offset: '',
  };
}

// ── Times (core/datetime_ticks.cpp) ──

const DAY = 86400;
const MONTHS = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];
const pad2 = (v) => String(v).padStart(2, '0');
const year4 = (y) => (y < 0 ? '-' + String(-y).padStart(3, '0') : String(y).padStart(4, '0'));
const [FRACTION, SECOND, MINUTE, HOUR, DAYS, MONTH, YEAR] = [0, 1, 2, 3, 4, 5, 6];
const STEPS = (() => {
  const out = [];
  for (let e = -6; e <= -1; ++e) for (const m of [1, 2, 5]) out.push([FRACTION, m * pow10(e), m * pow10(e)]);
  for (const c of [1, 2, 5, 10, 15, 30]) out.push([SECOND, c, c]);
  for (const c of [1, 2, 5, 10, 15, 30]) out.push([MINUTE, c, c * 60]);
  for (const c of [1, 2, 3, 6, 12]) out.push([HOUR, c, c * 3600]);
  for (const c of [1, 2, 7, 14]) out.push([DAYS, c, c * DAY]);
  for (const c of [1, 2, 3, 6]) out.push([MONTH, c, c * 30.436875 * DAY]);
  for (let k = 1; k <= 1e7; k *= 10) for (const m of [1, 2, 5]) out.push([YEAR, m * k, m * k * 365.2425 * DAY]);
  return out;
})();
function daysOf(y, m, d) {
  if (m <= 2) --y;
  const era = Math.floor(y / 400), yoe = y - era * 400, mp = m > 2 ? m - 3 : m + 9;
  const doy = Math.floor((153 * mp + 2) / 5) + d - 1;
  return era * 146097 + yoe * 365 + Math.floor(yoe / 4) - Math.floor(yoe / 100) + doy - 719468;
}
function dateOf(z) {
  z += 719468;
  const era = Math.floor(z / 146097), doe = z - era * 146097;
  const yoe = Math.floor((doe - Math.floor(doe / 1460) + Math.floor(doe / 36524) - Math.floor(doe / 146096)) / 365);
  const doy = doe - (365 * yoe + Math.floor(yoe / 4) - Math.floor(yoe / 100));
  const mp = Math.floor((5 * doy + 2) / 153);
  const m = mp < 10 ? mp + 3 : mp - 9;
  return { year: yoe + era * 400 + (m <= 2 ? 1 : 0), month: m, day: doy - Math.floor((153 * mp + 2) / 5) + 1 };
}
function ulp(v) { return v < 2.3e-308 ? 5e-324 : Math.pow(2, Math.floor(Math.log2(v)) - 52); }
function civil(t) {
  t = Math.min(Math.max(t, -1e15), 1e15);
  let days = Math.floor(t / DAY), sod = t - days * DAY;
  const whole = Math.round(sod);
  if (Math.abs(sod - whole) <= 1e-9 + 2 * ulp(Math.abs(t))) sod = whole;
  if (sod >= DAY) { sod -= DAY; ++days; }
  const c = dateOf(days);
  c.hour = Math.floor(sod / 3600);
  c.minute = Math.floor((sod - c.hour * 3600) / 60);
  c.second = sod - c.hour * 3600 - c.minute * 60;
  return c;
}
const timeOfDay = (t) => t >= -DAY && t < 2 * DAY;
const isoDate = (c) => year4(c.year) + '-' + pad2(c.month) + '-' + pad2(c.day);
const monthDay = (c) => MONTHS[c.month - 1] + ' ' + pad2(c.day);
const seconds = (s, decimals) => s.toFixed(decimals).padStart(decimals + 3, '0');

// The clock of a zone (core/time_zone.cpp): seconds east of UTC, and when they change.
class Zone {
  constructor({ first, changes }) {
    this.at = changes.map((c) => c[0]);
    this.offsets = [first, ...changes.map((c) => c[1])];
  }
  after(t) { return firstNot(0, this.at.length, (i) => this.at[i] <= t); }   // the first change after t
  offset(t) { return this.offsets[this.after(t)]; }
  toWall(t) { return t + this.offset(t); }
  // When the clock shows this first, or passes it where it is put forward.
  fromWall(wall) {
    for (let i = this.after(wall - 2 * DAY); ; ++i) {
      const t = wall - this.offsets[i];
      if (i >= this.at.length || t < this.at[i]) return i ? Math.max(t, this.at[i - 1]) : t;
    }
  }
  // Whether it shows the same at another time near t: when it is put back.
  repeats(t) {
    const i = this.after(t), back = (k) => this.offsets[k] - this.offsets[k + 1];
    return (i > 0 && t < this.at[i - 1] + back(i - 1)) || (i < this.at.length && t >= this.at[i] - back(i) && back(i) > 0);
  }
  changes(lo, hi) { return this.at.slice(this.after(lo), this.after(hi)); }
  label(lo, hi) {
    const all = [...new Set([lo, ...this.changes(lo, hi)].map((t) => this.offset(t)))];
    if (all.length === 1) return zoneLabel(all[0]);
    return all.length === 2 ? zoneLabel(all[0]) + '/' + hours(all[1])
      : 'UTC' + hours(Math.min(...all)) + '…' + hours(Math.max(...all));
  }
}
function hours(offset) {
  const a = Math.abs(offset), part = (v) => (v ? ':' + pad2(v) : '');
  return (offset < 0 ? '-' : '+') + Math.floor(a / 3600) + (a % 3600 ? ':' + pad2(Math.floor(a / 60) % 60) : '') + part(a % 60);
}
function zoneLabel(offset) { return offset ? 'UTC' + hours(offset) : 'UTC'; }
const clock = fig.zone ? new Zone(fig.zone) : null;
// What a clock of the zone shows.
function civilIn(t, zone) { return civil(zone && !timeOfDay(t) ? zone.toWall(t) : t); }

function timePositions(lo, hi, step, zone) {
  if (!zone) return utcPositions(lo, hi, step);
  const [unit, , nominal] = step, out = [];
  const add = (t) => { if (out.length < MAX_TICKS && (!out.length || t > out[out.length - 1])) out.push(t); };
  if (unit >= DAYS) {
    // The start of the day, also where the clock skips midnight.
    for (const wall of utcPositions(zone.toWall(lo), zone.toWall(hi), step)) {
      const t = zone.fromWall(wall);
      if (t >= lo - 1e-6 && t <= hi + 1e-6) add(t);
    }
    return out;
  }
  // Whole hours of the clock before each change and of the one after it.
  let from = lo;
  const ends = [...zone.changes(lo, hi), hi];
  ends.forEach((end, i) => {
    const last = i + 1 === ends.length, offset = zone.offset(from);
    let first = i > 0;
    for (const wall of utcPositions(from + offset, end + offset, step)) {
      const t = wall - offset;
      if (!last && t >= end) break;
      // Room for the label that names the change.
      if (first && out.length && t - out[out.length - 1] < 0.75 * nominal) out.pop();
      first = false;
      add(t);
    }
    from = end;
  });
  return out;
}
function utcPositions(lo, hi, [unit, count]) {
  const out = [];
  const inside = (t) => t >= lo - 1e-6 && t <= hi + 1e-6;
  if (unit <= HOUR) {
    const step = count * (unit === MINUTE ? 60 : unit === HOUR ? 3600 : 1);
    const last = Math.floor(hi / step + 1e-9);
    for (let i = Math.ceil(lo / step - 1e-9); i <= last && out.length < MAX_TICKS; ++i) out.push(i * step);
  } else if (unit === DAYS) {
    const last = Math.floor(hi / DAY + 1e-9);
    for (let d = Math.ceil(lo / DAY - 1e-9); d <= last && out.length < MAX_TICKS; ++d) {
      const day = dateOf(d).day;
      if ((day - 1) % count === 0 && (count === 1 || day + count <= 31)) out.push(d * DAY);
    }
  } else if (unit === MONTH) {
    const a = civil(lo), b = civil(hi);
    for (let m = a.year * 12 + a.month - 1; m <= b.year * 12 + b.month - 1 && out.length < MAX_TICKS; ++m) {
      const y = Math.floor(m / 12), t = daysOf(y, m - y * 12 + 1, 1) * DAY;
      if ((m - y * 12) % count === 0 && inside(t)) out.push(t);
    }
  } else {
    const last = civil(hi).year;
    for (let y = Math.ceil(civil(lo).year / count) * count; y <= last && out.length < MAX_TICKS; y += count) {
      const t = daysOf(y, 1, 1) * DAY;
      if (inside(t)) out.push(t);
    }
  }
  return out;
}
function yearSpan(at, zone) {
  const a = civilIn(at[0], zone).year, b = civilIn(at[at.length - 1], zone).year;
  return a === b ? String(a) : a + '–' + b;
}
function timeLabels(at, [unit, count], reversed, zone) {
  const r = { at, labels: [], offset: '' };
  let january = false;
  for (const t of at) {
    const c = civilIn(t, zone);
    const midnight = c.hour === 0 && c.minute === 0 && !timeOfDay(t);
    if (unit === FRACTION) {
      const d = Math.min(Math.max(Math.ceil(-Math.log10(count) - 1e-9), 1), 6);
      let s = Math.round(c.second * pow10(d)) / pow10(d);
      if (s >= 60) s -= 60;
      r.labels.push(seconds(s, d));
    } else if (unit === SECOND)
      r.labels.push(midnight && c.second < 1 ? monthDay(c)
                    : pad2(c.hour) + ':' + pad2(c.minute) + ':' + pad2(Math.floor(c.second + 1e-6)));
    else if (unit <= HOUR) r.labels.push(midnight ? monthDay(c) : pad2(c.hour) + ':' + pad2(c.minute));
    else if (unit === DAYS) r.labels.push(monthDay(c));
    else if (unit === MONTH && c.month !== 1) r.labels.push(MONTHS[c.month - 1]);
    else { january = true; r.labels.push(String(c.year)); }
  }
  if (!at.length) return r;
  const low = Math.min(...at), high = Math.max(...at), corner = reversed ? low : high;
  // The first tick after a change of the clock names the new one.
  if (zone && unit < DAYS)
    for (const change of zone.changes(low, high)) {
      let next = -1;
      at.forEach((t, i) => { if (t >= change && (next < 0 || t < at[next])) next = i; });
      if (next >= 0) r.labels[next] += ' ' + zoneLabel(zone.offset(change));
    }
  const c = civilIn(unit === FRACTION ? corner + count * 0.5 : corner, zone);
  const dated = !timeOfDay(corner);
  if (unit === FRACTION) r.offset = (dated ? isoDate(c) + ' ' : '') + pad2(c.hour) + ':' + pad2(c.minute);
  else if (unit <= HOUR) r.offset = dated ? isoDate(c) : '';
  else if (unit === DAYS || (unit === MONTH && !january)) r.offset = yearSpan(at, zone);
  if (zone && dated) r.offset += (r.offset ? ' ' : '') + zone.label(low, high);
  return r;
}
// Whether labels side by side do not touch.  With a zone each pair counts for itself:
// the one label that names a change is wider than the others.
function labelsFit(r, perSecond, each) {
  const w = r.labels.map((l) => rawWidth(l, 13)), widest = Math.max(0, ...w);
  return r.at.every((t, i) => !i || (t - r.at[i - 1]) * perSecond >= (each ? (w[i - 1] + w[i]) / 2 : widest) + LABEL_GAP);
}
function timeTicks(lo, hi, o) {
  const reversed = hi < lo;
  if (reversed) [lo, hi] = [hi, lo];
  const range = hi - lo;
  if (Math.max(Math.abs(lo), Math.abs(hi)) > 1e15 || !(range > 0) || range < STEPS[0][2]) return linearTicks(lo, hi, o);
  const zone = timeOfDay(lo) && timeOfDay(hi) ? null : o.zone;
  const px = o.px > 1 ? o.px : 540, perSecond = px / range, raw = range * o.target / px;
  let i = 0;
  while (i + 1 < STEPS.length && STEPS[i][2] < raw * 0.75) ++i;
  let at = timePositions(lo, hi, STEPS[i], zone);
  while (at.length < 2 && i > 0 && STEPS[i - 1][2] * perSecond >= 0.35 * o.target) at = timePositions(lo, hi, STEPS[--i], zone);
  let r = timeLabels(at, STEPS[i], reversed, zone);
  while (i + 1 < STEPS.length) {
    if ((!o.side || labelsFit(r, perSecond, !!zone)) && r.at.length < MAX_TICKS) break;
    ++i;
    r = timeLabels(timePositions(lo, hi, STEPS[i], zone), STEPS[i], reversed, zone);
  }
  return r.at.length ? r : linearTicks(lo, hi, o);
}
// Labels for given times: the coarsest unit that names all of them.
function labelTimes(at, reversed, zone) {
  const c = at.map((t) => civilIn(t, zone));
  const midnight = (t) => t.hour === 0 && t.minute === 0 && t.second === 0;
  let step = [FRACTION, 1e-6];
  if (c.every((t) => midnight(t) && t.month === 1 && t.day === 1)) step = [YEAR, 1];
  else if (c.every((t) => midnight(t) && t.day === 1)) step = [MONTH, 1];
  else if (c.every(midnight)) step = [DAYS, 1];
  else if (c.every((t) => t.second === 0)) step = [MINUTE, 1];
  else if (c.every((t) => t.second === Math.floor(t.second))) step = [SECOND, 1];
  else for (let d = 1; d < 6; ++d) {
    const k = pow10(d);
    if (c.every((t) => Math.abs(t.second * k - Math.round(t.second * k)) < 5e-7 * k)) { step = [FRACTION, 1 / k]; break; }
  }
  const r = timeLabels(at, step, reversed, zone);
  if (!at.length || step[0] >= DAYS) return r;
  const a = c[0], b = c[c.length - 1];
  const oneDay = isoDate(a) === isoDate(b), oneMinute = oneDay && a.hour === b.hour && a.minute === b.minute;
  c.forEach((t, i) => {
    const named = timeOfDay(at[i]) || (step[0] !== FRACTION && t.hour === 0 && t.minute === 0 && t.second < 1);
    if (step[0] === FRACTION && !oneMinute) r.labels[i] = pad2(t.hour) + ':' + pad2(t.minute) + ':' + r.labels[i];
    if (!oneDay && !named) r.labels[i] = monthDay(t) + ' ' + r.labels[i];
  });
  if (step[0] === FRACTION && !oneMinute && r.offset)
    r.offset = timeOfDay(at[0]) ? '' : isoDate(reversed ? a : b) + (zone ? ' ' + zone.label(Math.min(...at), Math.max(...at)) : '');
  return r;
}
// A time with the digits that one pixel can tell apart.
function timeReadout(t, resolution, zone) {
  if (!Number.isFinite(t)) return general(t, 6);
  const timed = timeOfDay(t);
  let suffix = '', decimals = 0, showSeconds = true;
  if (zone && !timed) {
    if (zone.repeats(t)) suffix = ' ' + zoneLabel(zone.offset(t));
    t = zone.toWall(t);
  }
  if (resolution > 0 && Number.isFinite(resolution)) {
    if (resolution >= DAY) return isoDate(civil(t));
    if (resolution >= 60) showSeconds = false;
    else if (resolution < 1) decimals = Math.min(Math.max(Math.ceil(-Math.log10(resolution) - 1e-9), 1), 6);
  } else decimals = Math.abs(t - Math.round(t)) >= 5e-4 ? 3 : 0;
  const k = pow10(decimals);
  const c = civil(showSeconds ? Math.round(t * k) / k : Math.floor(t / 60) * 60);
  const time = pad2(c.hour) + ':' + pad2(c.minute);
  const out = timed ? time : isoDate(c) + ' ' + time;
  if (!showSeconds) return out + suffix;
  return out + ':' + (decimals ? seconds(c.second, decimals) : pad2(Math.floor(c.second + 1e-9))) + suffix;
}

// ── Named categories and fixed ticks (core/axes.cpp) ──

function namedTicks(names, lo, hi, o) {
  if (hi < lo) [lo, hi] = [hi, lo];
  const tol = (hi - lo) * 1e-9;
  const all = names.filter(([v], i) => v >= lo - tol && v <= hi + tol && (!i || names[i - 1][0] !== v));
  let stride = 1;
  if (all.length >= 2 && hi > lo) {
    let gap = Infinity;
    for (let i = 1; i < all.length; ++i) gap = Math.min(gap, all[i][0] - all[i - 1][0]);
    const gapPx = gap * (o.px > 1 ? o.px : 540) / (hi - lo);
    const need = o.side ? all.reduce((w, [, name]) => Math.max(w, cssWidth(name, 13)), 0) + LABEL_GAP : 18;
    if (gapPx < need) stride = gapPx * all.length > need ? Math.ceil(need / gapPx) : all.length;
  }
  const kept = all.filter((c, i) => i % stride === 0);
  return { at: kept.map((c) => c[0]), labels: kept.map((c) => c[1]), offset: '' };
}
function fixedTicks(ticks, lo, hi, time, zone) {
  const reversed = hi < lo;
  if (reversed) [lo, hi] = [hi, lo];
  const eps = (hi - lo) * 1e-9;
  let spacing = hi - lo;
  for (let i = 1; i < ticks.at.length; ++i) {
    const d = Math.abs(ticks.at[i] - ticks.at[i - 1]);
    if (d > 0) spacing = Math.min(spacing, d);
  }
  const keep = ticks.at.map((v) => v !== null && v >= lo - eps && v <= hi + eps);
  const at = ticks.at.filter((v, i) => keep[i]);
  if (ticks.labels) return { at, labels: ticks.labels.filter((l, i) => keep[i]), offset: '' };
  if (time) return labelTimes(at, reversed, zone);
  let decimals = 0;
  while (decimals <= 9 && !at.every((v) => Math.abs(v - Math.round(v * pow10(decimals)) / pow10(decimals))
                                           <= Math.max(spacing * 1e-9, Math.abs(v) * 1e-15))) ++decimals;
  return {
    at,
    labels: at.map((v) => (decimals > 9 || v === 0 || Math.abs(v) >= 1e12 ? general(v, 6)
                           : tickLabel(v, { offset: 0, exponent: 0, decimals }))),
    offset: '',
  };
}
function minorTicks(scale, at, lo, hi) {
  if (hi < lo) [lo, hi] = [hi, lo];
  const out = [];
  if (scale === 'log10' || scale === 'log2') {
    const two = scale === 'log2', log = two ? Math.log2 : Math.log10;
    if (!(lo > 0) || !(hi > lo) || log(hi) - log(lo) > (two ? 32 : 12)) return out;
    for (let e = Math.floor(log(lo)); e <= Math.ceil(log(hi)); ++e)
      for (const k of two ? [1.25, 1.5, 1.75] : [2, 3, 4, 5, 6, 7, 8, 9]) {
        const v = k * Math.pow(two ? 2 : 10, e);
        // A second line under a major one would show through its colour.
        if (v >= lo && v <= hi && !at.some((m) => Math.abs(m - v) <= 1e-9 * v)) out.push(v);
      }
    return out;
  }
  const n = at.length;
  if (n < 2) return out;
  for (let i = 0; i + 1 < n; ++i) for (let k = 1; k < 5; ++k) out.push(at[i] + (at[i + 1] - at[i]) / 5 * k);
  const before = (at[1] - at[0]) / 5, after = (at[n - 1] - at[n - 2]) / 5;
  for (let k = 1; before > 0 && k <= 20 && at[0] - before * k >= lo; ++k) out.push(at[0] - before * k);
  for (let k = 1; after > 0 && k <= 20 && at[n - 1] + after * k <= hi; ++k) out.push(at[n - 1] + after * k);
  return out;
}
function ticksFor(d, lo, hi, o) {
  if (d.ticks) return fixedTicks(d.ticks, lo, hi, d.time, o.zone);
  if (!d.scale && o.names && o.names.length) return namedTicks(o.names, lo, hi, o);
  if (d.scale === 'sqrt') return sqrtTicks(lo, hi, o);
  if (d.scale) return logTicks(lo, hi, d.scale === 'log2' ? 2 : 10, o);
  if (d.time) return timeTicks(lo, hi, o);
  // Values that are all whole numbers have no ticks between them.
  const close = !o.whole && Math.abs(hi - lo) * o.target / (o.px > 1 ? o.px : 540) < 4;
  return linearTicks(lo, hi, close ? o : { ...o, least: 0 });
}

// ─── Axes ───────────────────────────────────────────────────────────────────

const SCALES = {
  linear: { to: (v) => v, from: (a) => a },
  sqrt: { to: ssqrt, from: (a) => a * Math.abs(a) },
  log10: { to: (v) => (v > 0 ? Math.log10(v) : v <= 0 ? -307.6 : NaN), from: (a) => Math.pow(10, a) },
  log2: { to: (v) => (v > 0 ? Math.log2(v) : v <= 0 ? -1022 : NaN), from: (a) => Math.pow(2, a) },
};

class Axis {
  constructor(d, isX) {
    this.d = d;
    this.isX = isX;
    this.scale = SCALES[d.scale || 'linear'];
    this.linear = !d.scale;
    this.home = d.back ? [d.max, d.min] : [d.min, d.max];
    this.auto = !!d.auto;   // until a gesture sets the range
    [this.min, this.max] = this.home;
    this.place(0, 1);
  }
  // The pixels of min and max.
  place(p0, p1) {
    this.p0 = p0;
    this.p1 = p1;
    this.a0 = this.scale.to(this.min);
    this.a1 = this.scale.to(this.max);
    this.k = (p1 - p0) / ((this.a1 - this.a0) || 1);
  }
  px(v) { return this.p0 + (this.scale.to(v) - this.a0) * this.k; }
  value(p) { return this.scale.from(this.a0 + (p - this.p0) / this.k); }
  // Pixels of the values v + o.
  mapper(o) {
    const { k, a0, p0 } = this;
    if (this.linear) {
      const b = p0 + (o - a0) * k;
      return (v) => v * k + b;
    }
    const to = this.scale.to;
    return (v) => p0 + (to(v + o) - a0) * k;
  }
  // Limits that can be shown: not closer than numbers can tell, not past the largest.
  set(lo, hi) {
    if (!Number.isFinite(lo) || !Number.isFinite(hi)) return false;
    const most = Math.max(Math.abs(lo), Math.abs(hi));
    if (most > 1e300 || !(Math.abs(hi - lo) > most * 1e-13) || Math.abs(hi - lo) < 1e-290) return false;
    if (this.d.scale && this.d.scale !== 'sqrt' && !(Math.min(lo, hi) > 1e-300)) return false;
    this.min = lo;
    this.max = hi;
    this.place(this.p0, this.p1);
    return true;
  }
  // Limits after zooming by f around the pixel p and moving by `shift` pixels.
  zoomed(p, f, shift) {
    const at = this.a0 + (p - this.p0) / this.k, d = shift / this.k * f;
    return [this.scale.from(at + (this.a0 - at) * f - d), this.scale.from(at + (this.a1 - at) * f - d)];
  }
  // Whether the range keeps to what x shows.
  follows() { return this.auto && !!this.d.fitted; }
  ticks() {
    if (this.rows && !this.d.ticks) return this.rows();
    const o = { px: Math.abs(this.p1 - this.p0), target: this.isX ? 90 : 80, side: this.isX,
                whole: this.whole, cats: this.cats, names: this.names, least: this.least, zone: clock };
    const key = [this.min, this.max, o.px, this.catKey].join();
    if (this.tickKey !== key) {
      this.tickKey = key;
      this.made = ticksFor(this.d, this.min, this.max, o);
    }
    return this.made;
  }
  // Categories come from the series that are shown.
  collect(series) {
    const cats = [], names = [];
    this.whole = false;
    for (const s of series) {
      const c = s.hidden ? null : this.isX ? s.d.catx : s.d.caty;
      if (!c) continue;
      if (c.at) { this.whole = true; cats.push(...c.at); }
      if (c.names) names.push(...c.names);
    }
    const set = [...new Set(cats)].sort((a, b) => a - b);
    this.cats = set.every((v) => v === Math.round(v)) ? set : [];
    this.names = names.sort((a, b) => a[0] - b[0]);
    this.catKey = series.map((s) => (s.hidden ? 0 : 1)).join('');
    // Whole numbers: all values are, and between the points of a line there are others,
    // so that 0, 1 and 2 alone are too few ticks for one.
    const curves = this.isX ? [] : series.filter((s) => !s.hidden && !s.d.noWhole).map((s) => s.d);
    this.least = !curves.some((d) => !d.noValue) || !curves.every((d) => d.whole) ? 0 : curves.some((d) => d.whole === 1) ? 4 : 2;
  }
  // Values of the axis as the app reads them out.
  read(v) { return this.d.time ? timeReadout(v, Math.min(1, Math.abs((this.max - this.min) / (this.p1 - this.p0))), clock) : readout(v); }
}

class Plot {
  constructor(d) {
    this.d = d;
    this.vp = { x: 0, y: 0, w: 0, h: 0 };
    if (d.picture) return;
    this.x = new Axis(d.x, true);
    this.sides = [d.left, d.right].filter(Boolean).map((side, index) => ({
      y: new Axis(side.y, false),
      texts: side.texts || [],
      series: side.series.map((s) => ({ d: s, side: index, hidden: false })),
    }));
    this.hold = { left: 0, right: 0, over: 0, xRow: false, yRow: false };
    // The strips of states from the top row to the last, and whether there is nothing else.
    this.strips = this.sides.slice().reverse().flatMap((side) => side.series.filter((s) => s.d.strip));
    this.onlyStrips = this.strips.length > 0 && this.sides.every((side) => side.series.every((s) => s.d.strip || s.d.noFit));
    if (this.onlyStrips) {
      this.sides.forEach((side, i) => { side.y.rows = () => stripTicks(this, i); });
      delete d.legend;   // their names are on the axis
    }
    this.collect();
  }
  collect() {
    this.x.collect(this.sides[0].series);
    for (const side of this.sides) side.y.collect(side.series);
  }
  setViewport(x, y, w, h) {
    this.vp = { x, y, w, h };
    this.x.place(x, x + w);
    for (const side of this.sides) side.y.place(y + h, y);
  }
  showX() { return !this.d.hidden && !this.d.x.bare && !this.innerX; }
  showY(i) { return !this.d.hidden && !this.sides[i].y.d.bare && !(i === 0 && this.innerY); }
}

// ─── Strips of states (core/state_strips.cpp, draw/state_bands.cpp) ─────────

const STRIP_GAP = 3, BAND_PX = 2;
function rowsOverData(plot, plotHeight) {
  const h = Math.round(plot.d.tickPx * 1.6), f = Math.min(1, 0.4 * plotHeight / (plot.strips.length * (h + STRIP_GAP)));
  return { h: h * f, gap: STRIP_GAP * f };
}
// The rows of the strips that are shown: {s, y, h}, at the bottom of the plot.
function stripRows(plot) {
  const { vp, strips } = plot, seen = strips.filter((s) => !s.hidden), all = strips.length;
  if (!seen.length || !(vp.h > 0)) return [];
  let rows = rowsOverData(plot, vp.h);
  if (plot.onlyStrips) {
    const gap = Math.min(STRIP_GAP, vp.h * 0.2 / all);
    rows = { h: Math.min(plot.d.tickPx * 3.2, (vp.h - gap) / all - gap), gap };
  }
  return seen.map((s, i) => ({ s, y: vp.y + vp.h - (seen.length - i) * (rows.h + rows.gap), h: rows.h }));
}
// Their names at the height of their rows, for a plot with nothing else.
function stripTicks(plot, side) {
  const rows = stripRows(plot).filter((r) => r.s.side === side);
  return { at: rows.map((r) => plot.sides[side].y.value(r.y + r.h / 2)), labels: rows.map((r) => r.s.d.strip.row), offset: '' };
}
// The height of a plot with nothing but strips; 0 for others.
function stripsHeight(plot) {
  return plot.onlyStrips ? Math.round(plot.strips.length * (plot.d.tickPx * 2.2 + STRIP_GAP) + STRIP_GAP) : 0;
}
// How much of the y range below the data they need, as a part of it.
function stripRoom(plot) {
  const seen = plot.strips.filter((s) => !s.hidden).length;
  if (!seen || plot.onlyStrips || !(plot.vp.h > 0)) return 0;
  const { h, gap } = rowsOverData(plot, plot.vp.h), part = seen * (h + gap) / plot.vp.h;
  return part / (1 - part);
}
// The bands of a strip in view, from the left: {x0, x1, state}.  None is narrower than
// two pixels; one that short covers what follows.
function stripBands(plot, strip) {
  const X = column(strip.x), E = column(strip.e), S = column(strip.s).v, bands = [];
  const left = plot.vp.x, right = left + plot.vp.w, reversed = plot.x.k < 0;
  const pixel = (v) => {
    const p = plot.x.px(v);
    return Math.min(Math.max(reversed ? left + right - p : p, left - 1), right + 1);
  };
  const begin = (i) => pixel(X.v[i] + X.o), end = (i) => pixel(E.v[i] + E.o);
  for (let pen = left, i = 0; pen < right;) {
    i = firstNot(i, X.n, (k) => end(k) < pen || (end(k) === pen && begin(k) < pen));
    if (i === X.n || begin(i) > right) break;
    const x0 = Math.min(Math.max(begin(i), pen), right - BAND_PX), x1 = Math.min(Math.max(end(i), x0 + BAND_PX), right);
    pen = Math.max(x1, pen + 1e-3);
    const last = bands[bands.length - 1];
    if (last && last.state === S[i] && last.x1 >= x0 - 0.01) last.x1 = x1; else bands.push({ x0, x1, state: S[i] });
  }
  return reversed ? bands.map((b) => ({ ...b, x0: left + right - b.x1, x1: left + right - b.x0 })) : bands;
}
function drawStrips(ctx, plot) {
  const snap = (v) => Math.round(v * ratio) / ratio, { tickPx } = plot.d;
  for (const { s, y, h } of stripRows(plot)) {
    const { strip } = s.d, bands = stripBands(plot, strip);
    ctx.globalAlpha = strip.op;
    for (const b of bands) {
      ctx.fillStyle = strip.states[b.state][1];
      ctx.fillRect(snap(b.x0), snap(y), snap(b.x1) - snap(b.x0), snap(y + h) - snap(y));
    }
    ctx.globalAlpha = 1;
    for (const { x0, x1, state } of bands) {
      const [name, , ink] = strip.states[state];
      if (tickPx <= h && textWidth(name, tickPx) + 6 <= x1 - x0) drawText(ctx, name, (x0 + x1) / 2, y + h / 2, tickPx, ink, 1, 1);
    }
  }
}
// The band of the strip at x, or -1.
function runAt(strip, x) {
  const X = column(strip.x), E = column(strip.e), begin = (i) => X.v[i] + X.o, end = (i) => E.v[i] + E.o;
  const i = firstNot(0, X.n, (k) => begin(k) <= x) - 1;
  if (i < 0) return -1;
  return x < end(i) || x === begin(i) || (i === X.n - 1 && x === end(i)) ? i : -1;
}

// ─── Marked ranges (draw/marked_ranges.cpp) ─────────────────────────────────

// The bands in view, with the place of their names: inside, or beside a narrow one.
function markedBands(plot) {
  const { vp, d } = plot, right = vp.x + vp.w, out = [];
  for (const r of d.ranges || []) {
    let a = plot.x.px(r.a), b = plot.x.px(r.b);
    if (!Number.isFinite(a + b)) continue;
    if (a > b) [a, b] = [b, a];
    if (b < vp.x || a > right) continue;
    out.push({ r, x0: Math.max(a, vp.x), x1: Math.min(b, right), starts: a >= vp.x, ends: b <= right });
  }
  const line = d.tickPx * LINE, gap = d.tickPx * 0.35;
  const rows = Array.from({ length: Math.min(Math.max(Math.floor(vp.h * 0.4 / line), 0), 6) }, () => []);
  for (const band of out.slice().sort((p, q) => p.x0 - q.x0)) {
    const f = fit(band.r.t, d.tickPx, d.tickPx, vp.w / 2);
    if (!f.t) continue;
    const w = textWidth(f.t, d.tickPx);
    let x = band.x0 + gap;
    if (x + w + gap > band.x1 && band.x1 + gap + w <= right) x = band.x1 + gap;
    else if (x + w > right) x = band.x0 - gap - w >= vp.x ? band.x0 - gap - w : right - w;
    let row = rows.findIndex((used) => used.every(([p, q]) => x - gap >= q || x + w + gap <= p));
    if (row < 0) row = rows.length; else rows[row].push([x - gap, x + w + gap]);
    const y = vp.y + gap + row * line;
    if (y + line <= vp.y + vp.h / 2) band.name = { t: f.t, x, y, w, cut: f.cut };
  }
  return out;
}

// ─── Ranges that y takes by itself (core/axes.cpp) ──────────────────────────

class Extent {
  constructor() { this.lo = Infinity; this.hi = -Infinity; this.above0 = Infinity; }
  take(v) {
    if (v - v !== 0) return;
    this.lo = Math.min(this.lo, v);
    this.hi = Math.max(this.hi, v);
    if (v > 0) this.above0 = Math.min(this.above0, v);
  }
}
// What the series has between two x.
function reachOf(d, x0, x1, all) {
  const points = (X, Y) => {
    let any = false;
    const run = sorted(X);
    for (let i = run ? Math.max(0, lowerBound(X.v, x0 - X.o) - 1) : 0; i < X.n; ++i) {
      const x = X.v[i] + X.o;
      if (x > x1 && run) break;
      if (x >= x0 && x <= x1) { all.take(Y.v[i] + Y.o); any = true; }
    }
    return any;
  };
  if (d.pts) {
    if (!d.pts.only && points(column(d.pts.x), column(d.pts.y))) for (const v of d.stick || []) all.take(v);
  } else if (d.boxes) {
    const [l, r, t, b] = [d.boxes.x0, d.boxes.x1, d.boxes.y0, d.boxes.y1].map(column);
    const seen = (x) => x >= x0 && x <= x1;
    for (let i = 0; i < l.n; ++i) {
      const a = l.v[i] + l.o, c = r.v[i] + r.o;
      if (seen(a) || seen(c) || seen((a + c) / 2)) { all.take(t.v[i] + t.o); all.take(b.v[i] + b.o); }
    }
  } else if (d.grid) {
    if (d.grid[0] <= x1 && d.grid[1] >= x0) d.stick.forEach((v) => all.take(v));
  } else for (const p of d.parts) {
    if (p.k === 'band') { points(column(p.x), column(p.lo)); points(column(p.x), column(p.hi)); }
    else if (p.x && p.y && !p.endless) points(column(p.x), column(p.y));
    else if (p.at) for (const i of [0, 2]) if (p.at[i] >= x0 && p.at[i] <= x1) all.take(p.at[i + 1]);
  }
}
// The y range of the data between two x, with a little room; null when there is none.
function fitted(plot, i, x0, x1) {
  const { y: { d }, series } = plot.sides[i];
  const counted = series.filter((s) => !s.d.noFit), seen = counted.filter((s) => !s.hidden);
  const all = new Extent(), stick = new Extent();
  for (const s of seen.length ? seen : counted) {
    reachOf(s.d, Math.min(x0, x1), Math.max(x0, x1), all);
    for (const v of s.d.stick || []) stick.take(v);
  }
  if (!(all.lo <= all.hi)) return null;
  const single = (v) => { const a = Math.abs(v); return a > 0 && a < 0.05 ? a / 2 : Math.max(0.5, 1e-12 * a); };
  let { lo, hi } = all;
  if (d.scale === 'log10' || d.scale === 'log2') {
    if (all.above0 === Infinity) return null;
    lo = all.above0;
    if (hi <= lo) return [lo / 2, hi * 2];
    const f = d.tight ? 1 : Math.pow(hi / lo, 0.05);
    return [lo / f, hi * f];
  }
  if (d.scale === 'sqrt' && !d.tight) {
    const { to, from } = SCALES.sqrt, a = to(lo), b = to(hi), pad = (b - a) * 0.05 || single(a);
    return [from(a - pad), from(b + pad)];
  }
  const pad = d.tight ? (hi === lo ? single(lo) : 0) : (hi - lo) * 0.05 || single(lo);
  lo -= pad;
  hi += pad;
  // The room ends at the foot of bars and at the edge of an image.
  if (!d.tight && !d.scale && stick.lo <= stick.hi) {
    if (all.lo >= stick.lo && lo < stick.lo) lo = stick.lo;
    if (all.hi <= stick.hi && hi > stick.hi && stick.hi > lo) hi = stick.hi;
  }
  return [lo, hi];
}
// The first view of the plot: nothing is zoomed and no curve is hidden.
function untouched(plot, i) {
  return plot.x.min === plot.x.home[0] && plot.x.max === plot.x.home[1]
    && plot.sides[i].series.every((s) => !s.hidden);
}
// Gives the y axes that no gesture has set their range: with room for the strips below
// the data, and fitted to what x shows if they keep to that; not while it `moves`.
function setAutoRanges(moves) {
  for (const plot of plots) if (!plot.d.picture) plot.sides.forEach((side, i) => {
    const y = side.y;
    if (!y.auto || (moves && y.d.fitted)) return;
    const group = i ? [plot] : plots.filter((p) => !p.d.picture && p.d.yg === plot.d.yg);
    const room = Math.max(...group.map(stripRoom));
    if (!room && !y.d.fitted && !group.some((p) => p.strips.length)) return;
    let range = [y.d.min, y.d.max];
    if (y.d.fitted && !group.every((p) => untouched(p, i))) {
      let found = group.map((p) => fitted(p, i, p.x.min, p.x.max)).filter(Boolean);
      if (!found.length) found = group.map((p) => fitted(p, i, -Infinity, Infinity)).filter(Boolean);
      if (found.length) range = [Math.min(...found.map((r) => r[0])), Math.max(...found.map((r) => r[1]))];
    }
    if (room > 0) {
      const lo = y.scale.to(range[0]), hi = y.scale.to(range[1]);
      range[0] = y.scale.from(lo - (hi - lo) * room);
    }
    if (y.d.back) range.reverse();
    if (range[0] !== y.min || range[1] !== y.max) y.set(...range);
  });
}

// ─── Layout (core/figure_layout.cpp) ────────────────────────────────────────

const plots = fig.plots.map((p) => new Plot(p));
let width = 0, height = 0, ratio = 1;   // of the stage; device pixels per CSS pixel
let cut = [];                           // labels that were cut off: where, and the whole text
let titleRect = null;
let lastMove = -1e9;
let moveEnded = false;                  // since the last layout: what waited for it can follow

function labelRoom(plot, i, moving) {
  if (plot.d.hidden) return 0;
  const side = plot.sides[i], d = plot.d, key = i ? 'right' : 'left';
  let w = 0;
  if (plot.showY(i)) for (const l of side.y.ticks().labels) w = Math.max(w, cssWidth(l, d.tickPx));
  plot.hold[key] = w = moving ? Math.max(w, plot.hold[key]) : w;
  return d.tickLen + 5 + w + (side.y.d.label.length ? 6 + d.labelPx * LINE : 0) + 6;
}
function decor(plot, moving) {
  const d = plot.d, hold = plot.hold;
  const out = { left: labelRoom(plot, 0, moving), right: 0, top: 0, bottom: 0, after: 0 };
  if (plot.sides[1]) out.after += labelRoom(plot, 1, moving);
  if (d.bar) out.after += Math.min(plot.vp.w * 0.3, 82 + (d.bar.label ? 20 : 0));
  const tickRow = d.tickPx * LINE;
  if (plot.showX()) {
    const t = plot.x.ticks();
    let over = 0;
    for (const l of t.labels) over = Math.max(over, (typeof l === 'string' ? rawWidth(l.replace(/\d/g, '0'), d.tickPx)
                                                     : cssWidth(l, d.tickPx)) / 2);
    hold.over = over = moving ? Math.max(over, hold.over) : over;
    if (over) {
      out.left = Math.max(out.left, over + 2);
      out.right = over + 2;
    }
  }
  if (!d.hidden) {
    out.bottom = d.tickLen + (plot.showX() ? 5 + tickRow : 0);
    const xRow = plot.showX() && (!!plot.x.ticks().offset || (moving && hold.xRow));
    hold.xRow = xRow;
    const row = Math.max(d.x.label.length ? d.labelPx * LINE : 0, xRow ? tickRow : 0);
    if (row) out.bottom = d.tickLen + 5 + tickRow + 4 + row;
    out.bottom += 6;
  }
  if (d.title.length) out.top = d.titlePx * LINE + 5;
  const yRow = plot.sides.some((s, i) => plot.showY(i) && !!s.y.ticks().offset) || (moving && hold.yRow);
  hold.yRow = yRow;
  if (yRow) out.top = Math.max(out.top, tickRow + 4);
  if (d.bar && d.bar.shared) out.top = Math.max(out.top, tickRow + 4);
  if (out.top) out.top += 6;
  if (d.legend && d.legend.at === 'out' && plot.legend) out.after += Math.min(plot.vp.w * 0.5 || 200, plot.legend.w + 12);
  return out;
}
function outerX(plot, cols) {
  const col = plot.slot % cols, row = Math.floor(plot.slot / cols);
  const peer = (group, share, test) => plot.d[share] && plots.some((p) => p !== plot && p.d[share]
    && p.d[group] === plot.d[group] && test(p.slot % cols, Math.floor(p.slot / cols)));
  plot.innerX = peer('xg', 'shareX', (c, r) => c === col && r > row);
  plot.innerY = peer('yg', 'shareY', (c, r) => r === row && c < col);
}

function layout() {
  const now = performance.now();
  const moving = now - lastMove < SETTLE_MS, held = pointers.size > 0 || (moving && !moveEnded);
  moveEnded = false;
  width = Math.max(1, document.documentElement.clientWidth);
  const room = Math.max(120, window.innerHeight - foot.offsetHeight);
  // Next to each other only as many plots as there is room for.
  const small = width < 640;
  let cols = Math.max(1, Math.min(fig.cols, Math.floor(width / 260)));
  const reflowed = cols < fig.cols;
  plots.forEach((p, i) => { p.slot = reflowed ? i : p.d.slot; });
  let rows = reflowed ? Math.ceil(plots.length / cols) : fig.rows;
  rows = Math.max(rows, 1 + Math.max(0, ...plots.map((p) => Math.floor(p.slot / cols))));
  for (const p of plots) if (!p.d.picture) outerX(p, cols);

  const band = fig.title.length ? 8 + 18 * 1.15 * LINE : 0;
  const [ml, mr, mt, mb] = small ? [6, 8, 6, 6] : fig.margins;
  const [gapH, gapV] = small ? [8, 14] : fig.gaps;
  const least = reflowed ? 220 : Math.max(120, Math.min(fig.minRow, 150));
  const list = (n, v) => new Array(n).fill(v);
  let s = { l: ml, r: mr, t: mt, b: mb, cg: list(cols - 1, gapH), rg: list(rows - 1, gapV) };
  const sum = (a) => a.reduce((x, y) => x + y, 0);
  // Rows with nothing but strips of states are as high as those need.
  let own = list(rows, 0).map((v, r) => {
    const heights = plots.filter((p) => Math.floor(p.slot / cols) === r).map((p) => (p.d.picture ? 0 : stripsHeight(p)));
    return heights.length && heights.every(Boolean) ? Math.max(...heights) : 0;
  });
  if (own.every(Boolean)) own = list(rows, 0);
  const shared = own.filter((h) => !h).length;
  const grid = () => {
    const cw = Math.max(20, (width - s.l - s.r - sum(s.cg)) / cols), fixed = s.t + s.b + sum(s.rg) + sum(own) + band;
    height = Math.max(room, fixed + least * shared);
    const heights = own.map((h) => h || (height - fixed) / shared);
    return (slot) => {
      const c = slot % cols, r = Math.floor(slot / cols);
      return [s.l + c * cw + sum(s.cg.slice(0, c)), band + s.t + sum(heights.slice(0, r)) + sum(s.rg.slice(0, r)), cw, heights[r]];
    };
  };
  // Twice: how much the labels need depends on the ticks, and those on the size.
  let after = list(cols, 0);
  for (let pass = 0; pass < 3; ++pass) {
    const cell = grid();
    for (const p of plots) {
      const [x, y, w, h] = cell(p.slot);
      if (p.d.picture) p.vp = { x, y, w, h };
      else p.setViewport(x, y, Math.max(10, w - Math.min(after[p.slot % cols], w * 0.7)), h);
    }
    setAutoRanges(held);
    if (pass === 2) break;
    const L = list(cols, 0), R = list(cols, 0), T = list(rows, 0), B = list(rows, 0);
    after = list(cols, 0);
    const bare = list(rows, true);
    for (const p of plots) {
      const c = p.slot % cols, r = Math.floor(p.slot / cols);
      if (p.d.picture) { bare[r] = false; T[r] = Math.max(T[r], 34); continue; }
      if (p.showX() || p.d.x.label.length) bare[r] = false;
      const d = decor(p, moving);
      L[c] = Math.max(L[c], d.left);
      R[c] = Math.max(R[c], d.right);
      T[r] = Math.max(T[r], d.top);
      B[r] = Math.max(B[r], d.bottom);
      // Every plot of a column ends at the same x.
      after[c] = Math.max(after[c], d.after);
    }
    if (fig.fixed && !small && !reflowed) continue;
    s = {
      l: Math.max(ml, L[0]), r: Math.max(mr, R[cols - 1]), t: Math.max(mt, T[0]), b: Math.max(mb, B[rows - 1]),
      cg: list(cols - 1, 0).map((v, c) => Math.max(gapH, R[c] + L[c + 1])),
      rg: list(rows - 1, 0).map((v, r) => Math.max(bare[r] ? 10 : gapV, B[r] + T[r + 1])),
    };
    // A window too small for all labels: they may be cut, the plots stay.
    const cap = width * 0.6, all = s.l + s.r + sum(s.cg);
    if (all > cap) { const f = cap / all; s.l *= f; s.r *= f; s.cg = s.cg.map((g) => g * f); }
  }
  const first = grid()(0);
  titleRect = band ? { x: first[0], w: width - s.l - s.r, y: 8 } : null;

  // The canvas has the pixels of the screen, up to what a browser can hold.
  ratio = Math.min(window.devicePixelRatio || 1, Math.sqrt(6e7 / (width * height)), 16000 / Math.max(width, height));
  stage.style.height = height + 'px';
  for (const c of [canvas, over]) {
    const w = Math.round(width * ratio), h = Math.round(height * ratio);
    if (c.width !== w || c.height !== h) {
      c.width = w;
      c.height = h;
      c.style.width = width + 'px';
      c.style.height = height + 'px';
    }
  }
  over.style.touchAction = height > room + 1 ? 'pan-y' : 'none';
  for (const p of plots) placeElements(p);
}

// ─── Drawing ────────────────────────────────────────────────────────────────

const canvas = document.createElement('canvas'), over = document.createElement('canvas');
const g = canvas.getContext('2d'), top2d = over.getContext('2d');

const FAR = 30000;   // canvases lose precision far outside: lines are cut there
function clipLine(x0, y0, x1, y1) {
  let t0 = 0, t1 = 1;
  const dx = x1 - x0, dy = y1 - y0;
  for (const [p, q] of [[-dx, x0 + FAR], [dx, FAR - x0], [-dy, y0 + FAR], [dy, FAR - y0]]) {
    if (p === 0) { if (q < 0) return null; continue; }
    const t = q / p;
    if (p < 0) { if (t > t1) return null; if (t > t0) t0 = t; }
    else { if (t < t0) return null; if (t < t1) t1 = t; }
  }
  return [x0 + dx * t0, y0 + dy * t0, x0 + dx * t1, y0 + dy * t1];
}
const near = (x, y) => x > -FAR && x < FAR && y > -FAR && y < FAR;
// A path of connected points; up() starts a new line.
class Pen {
  constructor(ctx, steps) { this.ctx = ctx; this.steps = steps || 0; this.down = false; }
  up() { this.down = false; }
  to(x, y) {
    if (!this.down) {
      this.down = true;
      if (near(x, y)) this.ctx.moveTo(x, y);
    } else if (this.steps) {
      const { x: x0, y: y0 } = this;
      if (this.steps === 1) this.segment(x0, y0, x0, y), this.segment(x0, y, x, y);
      else if (this.steps === 3) this.segment(x0, y0, x, y0), this.segment(x, y0, x, y);
      else {
        const m = (x0 + x) / 2;
        this.segment(x0, y0, m, y0); this.segment(m, y0, m, y); this.segment(m, y, x, y);
      }
    } else this.segment(this.x, this.y, x, y);
    this.x = x;
    this.y = y;
  }
  segment(x0, y0, x1, y1) {
    if (near(x0, y0) && near(x1, y1)) { this.ctx.lineTo(x1, y1); return; }
    const c = clipLine(x0, y0, x1, y1);
    if (!c) return;
    this.ctx.moveTo(c[0], c[1]);
    this.ctx.lineTo(c[2], c[3]);
  }
}
// The run of samples in view, with one more on each side.
function inView(X, axis) {
  if (!sorted(X)) return [0, X.n];
  let lo = Math.min(axis.min, axis.max) - X.o, hi = Math.max(axis.min, axis.max) - X.o;
  return [Math.max(0, lowerBound(X.v, lo) - 2), Math.min(X.n, lowerBound(X.v, hi) + 3)];
}
// The points of a line: with many of them in one pixel column only the first, the
// lowest, the highest and the last.
function trace(ctx, X, Y, ax, ay, steps) {
  const pen = new Pen(ctx, steps);
  const fx = ax.mapper(X.o), fy = ay.mapper(Y.o), xv = X.v, yv = Y.v;
  const [begin, end] = inView(X, ax);
  const wpx = Math.abs(ax.p1 - ax.p0) * ratio;
  if (sorted(X) && end - begin > 4 * wpx) {
    let col = NaN, i0 = 0, i1 = 0, lo = 0, hi = 0, open = false;
    const flush = () => {
      if (!open) return;
      const at = [i0, Math.min(lo, hi), Math.max(lo, hi), i1];
      for (let k = 0; k < 4; ++k) if (!k || at[k] !== at[k - 1]) pen.to(fx(xv[at[k]]), fy(yv[at[k]]));
      open = false;
    };
    for (let i = begin; i < end; ++i) {
      const y = yv[i];
      if (y !== y || y - y !== 0) { flush(); pen.up(); continue; }
      const c = Math.floor(fx(xv[i]) * ratio);
      if (!open || c !== col) { flush(); col = c; i0 = lo = hi = i; open = true; }
      else if (y < yv[lo]) lo = i;
      else if (y > yv[hi]) hi = i;
      i1 = i;
    }
    flush();
    return;
  }
  const thin = end - begin > 5000 ? 0.2 : 0;
  let px = 0, py = 0, skipped = false;
  for (let i = begin; i < end; ++i) {
    const x = fx(xv[i]), y = fy(yv[i]);
    if (x - x !== 0 || y - y !== 0) {
      if (skipped) pen.to(px, py);
      skipped = false;
      pen.up();
      continue;
    }
    if (thin && pen.down && Math.abs(x - pen.x) < thin && Math.abs(y - pen.y) < thin) { px = x; py = y; skipped = true; continue; }
    pen.to(x, y);
    skipped = false;
  }
  if (skipped) pen.to(px, py);
}
function lineStyle(ctx, color, w, dash) {
  ctx.strokeStyle = color;
  ctx.lineWidth = w;
  ctx.lineCap = ctx.lineJoin = 'round';
  ctx.setLineDash(dash || []);
}
// The opacity of a dense line drawn see-through: less with more samples in a column.
function density(X, ax) {
  const f = ax.mapper(X.o), [begin, end] = inView(X, ax);
  let n = 0;
  for (let i = begin; i < end; ++i) { const p = f(X.v[i]); if (p >= ax.p0 && p <= ax.p1) ++n; }
  const cols = Math.ceil(Math.abs(ax.p1 - ax.p0));
  return n > cols ? Math.min(Math.max(0.4 / Math.sqrt(n / cols), 0.01), 1) : 1;
}
function drawLine(ctx, plot, p, ax, ay) {
  let X = column(p.x), Y = column(p.y);
  if (p.endless) {
    const own = p.endless === 'x' ? Y : X, v = own.v[0] + own.o;
    lineStyle(ctx, p.c, p.w, p.dash);
    ctx.beginPath();
    const at = p.endless === 'x' ? ay.px(v) : ax.px(v);
    if (near(at, at)) {
      if (p.endless === 'x') { ctx.moveTo(ax.p0, at); ctx.lineTo(ax.p1, at); }
      else { ctx.moveTo(at, ay.p0); ctx.lineTo(at, ay.p1); }
      ctx.stroke();
    }
    return;
  }
  lineStyle(ctx, p.c, p.w, p.dash);
  const faint = p.fade ? density(X, ax) : 1;
  if (p.thin) {
    // Outlines of bars that are narrower than the line would hide them.
    const [axis, w, edge] = p.thin;
    const a = axis === 'x' ? ax : ay;
    const px = a.linear ? w * Math.abs(a.k) : Infinity;
    const shown = Math.min(Math.max(px / (2 * edge) - 1, 0), 1);
    if (!(shown > 0)) return;
    ctx.globalAlpha = shown;
  }
  if (faint < 1) {
    // Short pieces that lie over each other add up.
    const fx = ax.mapper(X.o), fy = ay.mapper(Y.o), [begin, end] = inView(X, ax);
    ctx.globalAlpha = faint;
    for (let i = begin; i + 1 < end; i += 8) {
      const pen = new Pen(ctx, p.steps);
      ctx.beginPath();
      for (let k = i; k <= i + 8 && k < end; ++k) {
        const x = fx(X.v[k]), y = fy(Y.v[k]);
        if (x - x !== 0 || y - y !== 0) pen.up(); else pen.to(x, y);
      }
      ctx.stroke();
    }
  } else {
    ctx.beginPath();
    if (p.round) roundBars(ctx, plot, p.round, X, Y, 6, 2, ax, ay, () => {});
    else trace(ctx, X, Y, ax, ay, p.steps);
    ctx.stroke();
  }
  ctx.globalAlpha = 1;
}

// ── Markers ──

function shapeOf(part) {
  if (part.path) return part.path;
  const path = new Path2D(part.d || '');
  if (part.r !== undefined) path.arc(0, 0, part.r, 0, 2 * Math.PI);
  if (part.g) {
    for (let i = 0; i < part.g.length; i += 2) path[i ? 'lineTo' : 'moveTo'](part.g[i], part.g[i + 1]);
    path.closePath();
  }
  return (part.path = path);
}
function drawMarker(ctx, mk, color) {
  mk.p.forEach((part, i) => {
    const path = shapeOf(part);
    if (part.w === undefined) { ctx.fillStyle = part.c || color; ctx.fill(path); return; }
    if (i === 0 && mk.in) { ctx.fillStyle = mk.in; ctx.fill(path); }
    ctx.strokeStyle = part.c || color;
    ctx.lineWidth = part.w;
    ctx.stroke(path);
  });
}
function lookup(d) {
  if (d.map) return d.map;
  const rgba = decode(d.b), n = rgba.length / 4, span = d.hi - d.lo;
  return (d.map = {
    rgba,
    // Entry of a value, or -1 for none.
    index: (v) => {
      if (v !== v || v - v !== 0) return -1;
      const t = Math.abs(span) > 1e-20 ? (v - d.lo) / span : 0.5;
      if (d.bands && (t < -1e-6 || t > 1 + 1e-6)) return -1;
      return Math.min(n - 1, Math.max(0, Math.floor(t * n)));
    },
  });
}
function drawMarks(ctx, plot, p, ax, ay) {
  const X = column(p.x), Y = column(p.y), V = p.v ? column(p.v) : null;
  const fx = ax.mapper(X.o), fy = ay.mapper(Y.o), mk = p.mk, lut = p.lut ? lookup(p.lut) : null;
  const [begin, end] = inView(X, ax);
  const vp = plot.vp, r = mk.s / 2 + 3;
  const x0 = vp.x - r, x1 = vp.x + vp.w + r, y0 = vp.y - r, y1 = vp.y + vp.h + r;
  const xs = [], ys = [], cs = [];
  const lo = p.within && p.within[0] !== null ? p.within[0] : -Infinity;
  const hi = p.within && p.within[1] !== null ? p.within[1] : Infinity;
  for (let i = begin; i < end; ++i) {
    const x = fx(X.v[i]), y = fy(Y.v[i]);
    if (!(x >= x0 && x <= x1 && y >= y0 && y <= y1)) continue;
    xs.push(x);
    ys.push(y);
    if (lut) cs.push(lut.index(V.v[i] + V.o));
  }
  const n = xs.length;
  ctx.lineCap = 'butt';
  ctx.lineJoin = 'miter';
  ctx.setLineDash([]);
  if (p.fade) ctx.globalAlpha = density(X, ax);
  const alpha = ctx.globalAlpha;
  const color = (c) => (c < 0 ? p.c : `rgb(${lut.rgba[4 * c]},${lut.rgba[4 * c + 1]},${lut.rgba[4 * c + 2]})`);
  // The opacity of the points is in p.c, and the colours of a map have none.
  const seen = lut ? alphaOf(p.c) : 1;
  if (n <= 2000) {
    for (let i = 0; i < n; ++i) {
      ctx.save();
      ctx.translate(xs[i], ys[i]);
      if (lut && cs[i] >= 0) ctx.globalAlpha = alpha * seen;
      drawMarker(ctx, mk, lut ? color(cs[i]) : p.c);
      ctx.restore();
    }
  } else {
    // Many: copies of one picture, and none that another hides.
    const size = Math.ceil(2 * r * ratio) + 2;
    const made = new Map();
    const picture = (c) => {
      let s = made.get(c);
      if (!s) {
        s = document.createElement('canvas');
        s.width = s.height = size;
        const q = s.getContext('2d');
        q.setTransform(ratio, 0, 0, ratio, size / 2, size / 2);
        drawMarker(q, mk, lut ? color(c) : p.c);
        made.set(c, s);
      }
      return s;
    };
    const w = Math.ceil((vp.w + 2 * r) * ratio) + 1, h = Math.ceil((vp.h + 2 * r) * ratio) + 1;
    const taken = !lut && mk.solid && !p.fade && alphaOf(p.c) >= 1 ? new Uint8Array(w * h) : null;
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    if (lut) ctx.globalAlpha = alpha * seen;
    for (let i = 0; i < n; ++i) {
      const px = Math.round(xs[i] * ratio), py = Math.round(ys[i] * ratio);
      if (taken) {
        const at = (py - Math.floor(y0 * ratio)) * w + px - Math.floor(x0 * ratio);
        if (taken[at]) continue;
        taken[at] = 1;
      }
      ctx.drawImage(picture(lut ? cs[i] : 0), px - size / 2, py - size / 2);
    }
    ctx.restore();
  }
  ctx.globalAlpha = 1;
}
function alphaOf(css) { const m = /rgba\(.*,([\d.]+)\)/.exec(css); return m ? Number(m[1]) : 1; }

// ── Areas ──

// Adds a path for each bar, whose corners get round.  Of every `each` points the first is
// a corner on the start of the bar, the one at `far` the corner opposite.  round.at has
// for each bar 0: square, 1: round at its end, 2: round at both ends.
function roundBars(ctx, plot, round, X, Y, each, far, ax, ay, done) {
  const fx = ax.mapper(X.o), fy = ay.mapper(Y.o), vp = plot.vp;
  const cap = (v) => Math.min(Math.max(v, -FAR), FAR);
  for (let k = 0; k < round.at.length; ++k) {
    if (round.at[k] === '3') continue;   // hidden
    const i = each * k, j = i + far;
    const x0 = cap(fx(X.v[i])), y0 = cap(fy(Y.v[i])), x1 = cap(fx(X.v[j])), y1 = cap(fy(Y.v[j]));
    if (!Number.isFinite(x0 + y0 + x1 + y1)) continue;
    if (Math.max(x0, x1) < vp.x - 9 || Math.min(x0, x1) > vp.x + vp.w + 9
        || Math.max(y0, y1) < vp.y - 9 || Math.min(y0, y1) > vp.y + vp.h + 9) continue;
    const ends = Number(round.at[k]), wide = Math.abs(x1 - x0), high = Math.abs(y1 - y0);
    const length = (round.up ? high : wide) / ends, r = Math.min(round.r, (round.up ? wide : high) / 2, length);
    const end = ends && r >= 0.5 ? r : 0, start = ends === 2 ? end : 0;
    const corners = round.up ? [[x0, y0], [x0, y1], [x1, y1], [x1, y0]] : [[x0, y0], [x1, y0], [x1, y1], [x0, y1]];
    ctx.moveTo((corners[0][0] + corners[3][0]) / 2, (corners[0][1] + corners[3][1]) / 2);
    corners.forEach((c, n) => ctx.arcTo(...c, ...corners[(n + 1) % 4], n === 1 || n === 2 ? end : start));
    ctx.closePath();
    done(i, x0, y0, x1, y1);
  }
}
function drawRoundFill(ctx, plot, p, ax, ay) {
  const X = column(p.x), Y = column(p.y), A = p.a ? column(p.a).v : null;
  const [r, g, b] = rgbOf(p.c), full = alphaOf(p.c);
  const rgba = (a) => `rgba(${r},${g},${b},${(full * a).toFixed(4)})`;
  ctx.fillStyle = p.c;
  ctx.beginPath();
  roundBars(ctx, plot, p.round, X, Y, 6, 5, ax, ay, (i, x0, y0, x1, y1) => {
    if (A) {
      // From one side of the bar to the other.
      ctx.fillStyle = p.round.up ? ctx.createLinearGradient(x0, 0, x1, 0) : ctx.createLinearGradient(0, y0, 0, y1);
      ctx.fillStyle.addColorStop(0, rgba(A[i]));
      ctx.fillStyle.addColorStop(1, rgba(A[i + 5]));
    }
    ctx.fill();
    ctx.beginPath();
  });
}
function drawFill(ctx, plot, p, ax, ay) {
  if (p.round) { drawRoundFill(ctx, plot, p, ax, ay); return; }
  const X = column(p.x), Y = column(p.y), A = p.a ? column(p.a).v : null;
  const fx = ax.mapper(X.o), fy = ay.mapper(Y.o), vp = plot.vp;
  const cap = (v) => Math.min(Math.max(v, -FAR), FAR);
  const [r, gr, b] = rgbOf(p.c), full = alphaOf(p.c);
  let paint = null;   // alpha over the plane, of triangles filled together
  const finish = () => {
    if (!paint) return;
    ctx.fillStyle = paint.style;
    ctx.fill();
    paint = null;
  };
  for (let i = 0; i + 2 < X.n; i += 3) {
    let xa = fx(X.v[i]), ya = fy(Y.v[i]), xb = fx(X.v[i + 1]), yb = fy(Y.v[i + 1]), xc = fx(X.v[i + 2]), yc = fy(Y.v[i + 2]);
    if (!Number.isFinite(xa + ya + xb + yb + xc + yc)) continue;
    if (Math.max(xa, xb, xc) < vp.x || Math.min(xa, xb, xc) > vp.x + vp.w
        || Math.max(ya, yb, yc) < vp.y || Math.min(ya, yb, yc) > vp.y + vp.h) continue;
    const area = (xb - xa) * (yc - ya) - (xc - xa) * (yb - ya);
    if (area === 0) continue;
    if (A) {
      // The alpha is a plane over the triangle: a linear gradient.
      const da = A[i + 1] - A[i], dc = A[i + 2] - A[i];
      const gx = (da * (yc - ya) - dc * (yb - ya)) / area, gy = (dc * (xb - xa) - da * (xc - xa)) / area;
      const at0 = A[i] - gx * xa - gy * ya, d2 = gx * gx + gy * gy;
      const same = paint && Math.abs(paint.gx - gx) < 1e-6 && Math.abs(paint.gy - gy) < 1e-6
        && Math.abs(paint.gx * xa + paint.gy * ya + paint.at0 - A[i]) < 2e-3;
      if (!same) {
        finish();
        ctx.beginPath();
        const rgba = (a) => `rgba(${r},${gr},${b},${(full * Math.min(Math.max(a, 0), 1)).toFixed(4)})`;
        let style = rgba(A[i]);
        const lo = Math.min(A[i], A[i + 1], A[i + 2]), hi = Math.max(A[i], A[i + 1], A[i + 2]);
        if (hi - lo > 1e-3 && d2 > 0) {
          const s = (lo - A[i]) / d2, e = (hi - A[i]) / d2;
          style = ctx.createLinearGradient(cap(xa + gx * s), cap(ya + gy * s), cap(xa + gx * e), cap(ya + gy * e));
          style.addColorStop(0, rgba(lo));
          style.addColorStop(1, rgba(hi));
        }
        paint = { gx, gy, at0, style };
      }
    } else if (!paint || ++paint.n > 20000) {
      finish();
      ctx.beginPath();
      paint = { style: p.c, n: 0 };
    }
    // One way round, so that triangles that touch show no line between them.
    if (area < 0) [xb, yb, xc, yc] = [xc, yc, xb, yb];
    ctx.moveTo(cap(xa), cap(ya));
    ctx.lineTo(cap(xb), cap(yb));
    ctx.lineTo(cap(xc), cap(yc));
    ctx.closePath();
  }
  finish();
}
function rgbOf(css) {
  if (css[0] === '#') return [1, 3, 5].map((i) => parseInt(css.slice(i, i + 2), 16));
  return /\((.*)\)/.exec(css)[1].split(',').slice(0, 3).map(Number);
}
function drawBand(ctx, plot, p, ax, ay) {
  const X = column(p.x), L = column(p.lo), H = column(p.hi);
  const fx = ax.mapper(X.o), fl = ay.mapper(L.o), fh = ay.mapper(H.o);
  const [begin, end] = inView(X, ax);
  const dense = sorted(X) && end - begin > 2 * Math.abs(ax.p1 - ax.p0) * ratio;
  const cap = (v) => Math.min(Math.max(v, -FAR), FAR);
  let run = [], col = NaN;
  ctx.fillStyle = p.c;
  const finish = () => {
    if (run.length > 1) {
      ctx.beginPath();
      for (const q of run) ctx.lineTo(cap(q[0]), cap(q[2]));
      for (let i = run.length - 1; i >= 0; --i) ctx.lineTo(cap(run[i][0]), cap(run[i][1]));
      ctx.fill();
    }
    run = [];
  };
  for (let i = begin; i < end; ++i) {
    const x = fx(X.v[i]), lo = fl(L.v[i]), hi = fh(H.v[i]);
    if (!Number.isFinite(x + lo + hi)) { finish(); continue; }
    const last = run[run.length - 1], c = Math.floor(x * ratio);
    if (dense && last && c === col) {
      // All of a pixel column: as far as any of its samples reaches.
      const down = ay.k < 0 ? 1 : -1;
      if ((lo - last[1]) * down > 0) last[1] = lo;
      if ((hi - last[2]) * down < 0) last[2] = hi;
    } else run.push([x, lo, hi]);
    col = c;
  }
  finish();
  if (p.ec) {
    lineStyle(ctx, p.ec, p.ew);
    for (const E of [L, H]) { ctx.beginPath(); trace(ctx, X, E, ax, ay, 0); ctx.stroke(); }
  }
}
function drawPoly(ctx, plot, p, ax, ay) {
  const X = column(p.x), Y = column(p.y), fx = ax.mapper(X.o), fy = ay.mapper(Y.o);
  const cap = (v) => Math.min(Math.max(v, -FAR), FAR);
  ctx.beginPath();
  let run = [];
  const finish = () => {
    let area = 0;
    run.forEach((q, i) => { const r = run[(i + 1) % run.length]; area += q[0] * r[1] - r[0] * q[1]; });
    if (area < 0) run.reverse();
    run.forEach((q, i) => ctx[i ? 'lineTo' : 'moveTo'](q[0], q[1]));
    if (run.length) ctx.closePath();
    run = [];
  };
  for (let i = 0; i < X.n; ++i) {
    const x = fx(X.v[i]), y = fy(Y.v[i]);
    if (Number.isFinite(x + y)) run.push([cap(x), cap(y)]); else finish();
  }
  finish();
  ctx.fillStyle = p.c;
  ctx.fill();
}
function drawArrow(ctx, plot, p, ax, ay) {
  const x1 = ax.px(p.at[0]), y1 = ay.px(p.at[1]), x2 = ax.px(p.at[2]), y2 = ay.px(p.at[3]);
  const len = Math.hypot(x2 - x1, y2 - y1);
  if (!(len > 1e-6) || !Number.isFinite(len)) return;
  const ux = (x2 - x1) / len, uy = (y2 - y1) / len;
  const head = Math.min(Math.max(14, 7 * p.lw), len * 0.6), half = head * 0.4;
  const bx = x2 - ux * head, by = y2 - uy * head;
  lineStyle(ctx, p.c, p.w);
  ctx.beginPath();
  const pen = new Pen(ctx);
  pen.to(x1, y1);
  pen.to(x2 - ux * head / 2, y2 - uy * head / 2);
  ctx.stroke();
  if (!near(x2, y2)) return;
  ctx.beginPath();
  ctx.moveTo(x2, y2);
  ctx.lineTo(bx - uy * half, by + ux * half);
  ctx.lineTo(bx + uy * half, by - ux * half);
  ctx.closePath();
  ctx.fillStyle = p.c;
  ctx.fill();
  ctx.stroke();
}

// ── Images ──

// Column and row of a data point in an image, as a fraction of its cells.
function cellAt(p, x, y) {
  let u = (x - p.x0) / (p.x1 - p.x0), v = (y - p.y0) / (p.y1 - p.y0);
  if (p.upper) v = 1 - v;
  return p.nodes ? [u * (p.cols - 1) + 0.5, v * (p.rows - 1) + 0.5] : [u * p.cols, v * p.rows];
}
function cellCentre(p, c, r) {
  const n = p.nodes ? [Math.max(1, p.cols - 1), Math.max(1, p.rows - 1), 0] : [p.cols, p.rows, 0.5];
  const row = p.upper ? p.rows - 1 - r : r;
  return [p.x0 + (c + n[2]) * (p.x1 - p.x0) / n[0], p.y0 + (row + n[2]) * (p.y1 - p.y0) / n[1]];
}
// For each of n pixels the place among the `count` samples of an axis, and the
// samples that lie in it.
function placesOf(n, count, cell) {
  const at = new Float64Array(n), lo = new Float64Array(n), hi = new Float64Array(n);
  let many = false;
  for (let i = 0; i < n; ++i) {
    const c = cell(i + 0.5), half = Math.abs(cell(i + 1) - cell(i)) / 2;
    at[i] = Math.min(Math.max(c - 0.5, 0), count - 1);
    lo[i] = Math.min(Math.max(c - half, 0), count);
    hi[i] = Math.min(Math.max(c + half, 0), count);
    many = many || half > 0.505;
  }
  return { at, lo, hi, many };
}
// Values of an image for a grid of pixels, as the renderer samples them (image2d.frag):
// between the samples when it is smooth, their mean where a pixel has several, and
// the nearest one beside a gap.
function resample(v, cols, rows, xs, ys, smooth) {
  const w = xs.at.length, h = ys.at.length, out = new Float32Array(w * h), mean = xs.many || ys.many;
  const c0 = Int32Array.from(xs.at, Math.floor), near = Int32Array.from(xs.at, (x) => Math.floor(x + 0.5));
  for (let j = 0, o = 0; j < h; ++j) {
    const y = ys.at[j], r0 = Math.floor(y), fy = y - r0, row = Math.floor(y + 0.5) * cols;
    const a = r0 * cols, b = Math.min(r0 + 1, rows - 1) * cols, top = Math.floor(ys.lo[j]), end = ys.hi[j];
    for (let i = 0; i < w; ++i, ++o) {
      let value = NaN;
      if (mean) {
        let sum = 0, weight = 0;
        for (let r = top; r < end; ++r) {
          const part = Math.min(end, r + 1) - Math.max(ys.lo[j], r);
          for (let c = Math.floor(xs.lo[i]); c < xs.hi[i]; ++c) {
            const q = v[r * cols + c], k = part * (Math.min(xs.hi[i], c + 1) - Math.max(xs.lo[i], c));
            if (q - q === 0) { sum += q * k; weight += k; }
          }
        }
        value = sum / weight;
      } else if (smooth) {
        const l = c0[i], r = l + 1 < cols ? l + 1 : l, f = xs.at[i] - l;
        const upper = v[a + l] + (v[a + r] - v[a + l]) * f, lower = v[b + l] + (v[b + r] - v[b + l]) * f;
        value = upper + (lower - upper) * fy;
      }
      out[o] = value - value === 0 ? value : v[row + near[i]];
    }
  }
  return out;
}
function rasterize(p, xs, ys, out) {
  if (p.rgba) {
    // Colours are mixed by their opacity.
    if (!p.layers) {
      const px = column(p.rgba).v;
      p.layers = [0, 1, 2, 3].map((c) => Float32Array.from({ length: p.cols * p.rows }, (_, i) => (c < 3 ? px[4 * i + c] / 255 : 1) * px[4 * i + 3]));
    }
    const [r, g, b, a] = p.layers.map((v) => resample(v, p.cols, p.rows, xs, ys, p.smooth));
    for (let i = 0, o = 0; i < a.length; ++i, o += 4) {
      const k = a[i] > 0 ? 255 / a[i] : 0;
      out[o] = r[i] * k;
      out[o + 1] = g[i] * k;
      out[o + 2] = b[i] * k;
      out[o + 3] = a[i];
    }
    return;
  }
  const V = column(p.v), lut = lookup(p.lut), colors = new Uint32Array(lut.rgba.slice().buffer);
  const v = resample(V.v, p.cols, p.rows, xs, ys, p.smooth), to = new Uint32Array(out.buffer);
  for (let i = 0; i < v.length; ++i) {
    const k = lut.index(v[i] + V.o);
    if (k >= 0) to[i] = colors[k];
  }
}
function drawImagePart(ctx, plot, p, ax, ay) {
  const { vp } = plot, xa = ax.px(p.x0), xb = ax.px(p.x1), ya = ay.px(p.y0), yb = ay.px(p.y1);
  ctx.globalAlpha = p.op;
  const cell = [Math.abs(xb - xa) / p.cols * ratio, Math.abs(yb - ya) / p.rows * ratio];
  if (ax.linear && ay.linear && !p.nodes && !p.smooth && p.cols <= 8192 && p.rows <= 8192
      && Math.min(...cell) >= 0.99 && Math.abs(xb - xa) < 1e6 && Math.abs(yb - ya) < 1e6) {
    // Cells of one colour: a picture with a pixel for each, enlarged.
    if (!p.picture) {
      p.picture = document.createElement('canvas');
      p.picture.width = p.cols;
      p.picture.height = p.rows;
      const q = p.picture.getContext('2d'), data = q.createImageData(p.cols, p.rows);
      const each = (n) => { const at = Float64Array.from({ length: n }, (_, i) => i); return { at, lo: at, hi: at, many: false }; };
      rasterize(p, each(p.cols), each(p.rows), data.data);
      q.putImageData(data, 0, 0);
    }
    ctx.save();
    ctx.translate(xa, p.upper ? yb : ya);
    ctx.scale((xb - xa) / p.cols, (p.upper ? ya - yb : yb - ya) / p.rows);
    ctx.imageSmoothingEnabled = false;
    ctx.drawImage(p.picture, 0, 0);
    ctx.restore();
  } else {
    const whole = (v) => Math.round(v * ratio);
    const x0 = whole(Math.max(vp.x, Math.min(xa, xb))), x1 = whole(Math.min(vp.x + vp.w, Math.max(xa, xb)));
    const y0 = whole(Math.max(vp.y, Math.min(ya, yb))), y1 = whole(Math.min(vp.y + vp.h, Math.max(ya, yb)));
    const w = x1 - x0, h = y1 - y0;
    if (w > 0 && h > 0) {
      const c = document.createElement('canvas');
      c.width = w;
      c.height = h;
      const q = c.getContext('2d'), data = q.createImageData(w, h);
      rasterize(p, placesOf(w, p.cols, (i) => cellAt(p, ax.value((x0 + i) / ratio), p.y0)[0]),
                placesOf(h, p.rows, (i) => cellAt(p, p.x0, ay.value((y0 + i) / ratio))[1]), data.data);
      q.putImageData(data, 0, 0);
      ctx.imageSmoothingEnabled = false;
      ctx.drawImage(c, x0 / ratio, y0 / ratio, w / ratio, h / ratio);
    }
  }
  ctx.globalAlpha = 1;
  if (p.digits !== undefined && p.cols * p.rows <= 40000) drawCellValues(ctx, plot, p, ax, ay);
}
function drawCellValues(ctx, plot, p, ax, ay) {
  const V = column(p.v), lut = lookup(p.lut), vp = plot.vp;
  const cell = (a, v0, v1, n) => {
    const step = (v1 - v0) / n;
    return Math.min(Math.abs(a.px(v0 + step) - a.px(v0)), Math.abs(a.px(v1) - a.px(v1 - step)));
  };
  let lo = Infinity, hi = -Infinity;
  for (const v of V.v) if (Number.isFinite(v)) { lo = Math.min(lo, v); hi = Math.max(hi, v); }
  const cw = cell(ax, p.x0, p.x1, p.cols), ch = cell(ay, p.y0, p.y1, p.rows);
  const fits = (v) => textWidth(v.toFixed(p.digits).replace(/\d/g, '0'), 13) <= cw - 2;
  if (!(lo <= hi) || cw < 12 || ch < 13 + 2 || !fits(lo) || !fits(hi)) return;
  for (let r = 0; r < p.rows; ++r) for (let c = 0; c < p.cols; ++c) {
    const v = V.v[r * p.cols + c], at = cellCentre(p, c, r), x = ax.px(at[0]), y = ay.px(at[1]);
    if (!Number.isFinite(v) || x < vp.x || x > vp.x + vp.w || y < vp.y || y > vp.y + vp.h) continue;
    const k = 4 * Math.max(0, lut.index(v));
    const light = 0.2126 * lut.rgba[k] + 0.7152 * lut.rgba[k + 1] + 0.0722 * lut.rgba[k + 2] > 127.5;
    drawText(ctx, v.toFixed(p.digits), x, y, 13, light ? '#1a1a1a' : '#ffffff', 1, 1);
  }
}

const DRAW = { line: drawLine, marks: drawMarks, fill: drawFill, band: drawBand, poly: drawPoly, arrow: drawArrow, image: drawImagePart };

function drawSeries(ctx, plot, side, s) {
  for (const p of s.d.parts) {
    ctx.save();
    if (p.within) {
      // The part of the series between two limits.
      const { vp } = plot;
      const edge = (v, end) => (v === null ? end : Math.min(Math.max(side.y.px(v), vp.y), vp.y + vp.h));
      const flip = side.y.k > 0;
      const a = edge(p.within[0], flip ? vp.y : vp.y + vp.h), b = edge(p.within[1], flip ? vp.y + vp.h : vp.y);
      ctx.beginPath();
      ctx.rect(vp.x, Math.min(a, b), vp.w, Math.abs(b - a));
      ctx.clip();
    }
    DRAW[p.k](ctx, plot, p, plot.x, side.y);
    ctx.restore();
  }
}

// ── Texts in the plot ──

function box(ctx, pts, fill, edge, w) {
  ctx.beginPath();
  pts.forEach((q, i) => ctx[i ? 'lineTo' : 'moveTo'](q[0], q[1]));
  ctx.closePath();
  ctx.fillStyle = fill;
  ctx.fill();
  if (w > 0) {
    lineStyle(ctx, edge, w);
    ctx.lineJoin = 'miter';
    ctx.stroke();
  }
}
// An arrow from the edge of a box to a point.
function pointer(ctx, b, tx, ty, color) {
  const cx = (b[0] + b[2]) / 2, cy = (b[1] + b[3]) / 2, dx = tx - cx, dy = ty - cy;
  const s = Math.min(Math.abs(dx) > 1e-6 ? ((b[2] - b[0]) / 2 + 4) / Math.abs(dx) : Infinity,
                     Math.abs(dy) > 1e-6 ? ((b[3] - b[1]) / 2 + 4) / Math.abs(dy) : Infinity);
  const len = Math.hypot(dx, dy) * (1 - s);
  if (!(s < 1) || !(len > 1)) return;
  const ux = dx / Math.hypot(dx, dy), uy = dy / Math.hypot(dx, dy), head = Math.min(9, len);
  const bx = tx - ux * head, by = ty - uy * head;
  lineStyle(ctx, color, 1.3);
  ctx.lineCap = 'butt';
  ctx.beginPath();
  ctx.moveTo(cx + dx * s, cy + dy * s);
  ctx.lineTo(bx, by);
  ctx.stroke();
  box(ctx, [[tx, ty], [bx - uy * 3.5, by + ux * 3.5], [bx + uy * 3.5, by - ux * 3.5]], color, color, 0);
}
function drawAnnotation(ctx, t, ax, ay) {
  const x = ax.px(t.x), y = ay.px(t.y);
  if (!near(x, y)) return;
  const w = textWidth(t.t, t.s, t.bold), pad = t.box ? t.box.pad : 0, turn = (t.turn || 0) * Math.PI / 180;
  const x0 = x - w * t.h / 2 - pad, y0 = y - t.s * t.v / 2 - pad, x1 = x0 + w + 2 * pad, y1 = y0 + t.s + 2 * pad;
  const quad = [[x0, y0], [x1, y0], [x1, y1], [x0, y1]].map(([a, b]) => {
    const dx = a - x, dy = b - y;
    return [x + dx * Math.cos(turn) + dy * Math.sin(turn), y - dx * Math.sin(turn) + dy * Math.cos(turn)];
  });
  if (t.box) box(ctx, quad, t.box.fill, t.box.edge, t.box.w);
  if (t.to) {
    const tx = ax.px(t.to[0]), ty = ay.px(t.to[1]), xs = quad.map((q) => q[0]), ys = quad.map((q) => q[1]);
    if (near(tx, ty)) pointer(ctx, [Math.min(...xs), Math.min(...ys), Math.max(...xs), Math.max(...ys)], tx, ty, t.c);
  }
  drawText(ctx, t.t, x, y, t.s, t.c, t.h, t.v, t.turn, t.halo ? { color: t.halo, w: t.hw } : null, t.bold);
}
function drawNote(ctx, plot, n) {
  const side = plot.sides[n.right ? 1 : 0] || plot.sides[0], vp = plot.vp;
  const x = plot.x.px(n.x), y = side.y.px(n.y);
  if (!(x >= vp.x - 1 && x <= vp.x + vp.w + 1 && y >= vp.y - 1 && y <= vp.y + vp.h + 1)) return;
  // Long lines wrap.
  const lines = [], most = Math.min(400, vp.w - 20);
  for (const line of n.lines) {
    let now = '';
    for (const word of line.split(' ')) {
      const next = now ? now + ' ' + word : word;
      if (now && textWidth(next, 14) > most) { lines.push(now); now = word; } else now = next;
    }
    lines.push(now);
  }
  const w = Math.max(...lines.map((l) => textWidth(l, 14))) + 16, h = lines.length * 18 + 10;
  let cx = x + (n.dx || 0), cy = n.dy === undefined ? y - 20 - h / 2 : y + n.dy;
  if (n.dy === undefined && cy - h / 2 < vp.y) cy = y + 20 + h / 2;
  cx = Math.min(Math.max(cx, vp.x + w / 2 + 2), Math.max(vp.x + w / 2 + 2, vp.x + vp.w - w / 2 - 2));
  cy = Math.min(Math.max(cy, vp.y + h / 2 + 2), Math.max(vp.y + h / 2 + 2, vp.y + vp.h - h / 2 - 2));
  const b = [cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2], edge = n.edge || theme.edge;
  pointer(ctx, b, x, y, edge);
  box(ctx, [[b[0], b[1]], [b[2], b[1]], [b[2], b[3]], [b[0], b[3]]], theme.box, edge, 1);
  lines.forEach((l, i) => drawText(ctx, l, b[0] + 8, b[1] + 5 + 18 * i + 9, 14, n.c || theme.text, 0, 1));
  ctx.beginPath();
  ctx.arc(x, y, 3.5, 0, 2 * Math.PI);
  ctx.fillStyle = edge;
  ctx.fill();
}

// ── Frame ──

function strokes(ctx, lines, color, w) {
  if (!lines.length) return;
  lineStyle(ctx, color, w);
  ctx.lineCap = 'butt';
  ctx.beginPath();
  for (const [x0, y0, x1, y1] of lines) { ctx.moveTo(x0, y0); ctx.lineTo(x1, y1); }
  ctx.stroke();
}
// The middle of a device pixel, so that thin lines are sharp.
function crisp(v) { return (Math.floor(v * ratio) + 0.5) / ratio; }
class LabelRow {
  constructor(gap) { this.gap = gap; this.drawn = []; }
  take(at, half) {
    if (this.drawn.some((l) => Math.abs(at - l[0]) < half + l[1] + this.gap)) return false;
    this.drawn.push([at, half]);
    return true;
  }
}
function drawPlot(ctx, plot) {
  const { d, vp, sides } = plot, right = vp.x + vp.w, bottom = vp.y + vp.h;
  const xt = plot.x.ticks(), yt = sides.map((s) => s.y.ticks());
  const xs = xt.at.map((v) => plot.x.px(v)), ys = sides.map((s, i) => yt[i].at.map((v) => s.y.px(v)));
  const inX = (p) => p >= vp.x - 0.5 && p <= right + 0.5, inY = (p) => p >= vp.y - 0.5 && p <= bottom + 0.5;
  const minorX = () => minorTicks(d.x.scale, xt.at, plot.x.min, plot.x.max).map((v) => plot.x.px(v)).filter(inX);
  const minorY = (i) => minorTicks(sides[i].y.d.scale, yt[i].at, sides[i].y.min, sides[i].y.max)
    .map((v) => sides[i].y.px(v)).filter(inY);

  const marked = markedBands(plot);
  for (const { r, x0, x1, starts, ends } of marked) {
    ctx.fillStyle = r.c;
    ctx.fillRect(x0, vp.y, x1 - x0, vp.h);
    const edges = [starts && x0, ends && x1 > x0 && x1].filter((x) => x !== false);
    strokes(ctx, edges.map((x) => [crisp(x), vp.y, crisp(x), bottom]), r.e, 1);
  }
  if (d.grid && !d.hidden) {
    const cross = (a, b) => [...a.map((x) => [crisp(x), vp.y, crisp(x), bottom]), ...b.map((y) => [vp.x, crisp(y), right, crisp(y)])];
    if (d.minorGrid) strokes(ctx, cross(minorX(), minorY(0)), theme.minor, Math.max(1, d.gridW / 2));
    strokes(ctx, cross(xs.filter(inX), ys[0].filter(inY)), d.gridC || theme.grid, d.gridW);
  }
  drawStrips(ctx, plot);

  ctx.save();
  ctx.beginPath();
  ctx.rect(vp.x, vp.y, vp.w, vp.h);
  ctx.clip();
  for (const side of sides) for (const s of side.series) if (!s.hidden) drawSeries(ctx, plot, side, s);
  for (const { r, name } of marked) if (name) {
    drawText(ctx, name.t, name.x, name.y, d.tickPx, theme.text, 0, 0, 0, { color: theme.bg, w: 2 });
    if (name.cut) cut.push({ x: name.x, y: name.y, w: name.w, h: d.tickPx * LINE, t: r.t });
  }
  for (const side of sides) {
    for (const s of side.series) if (!s.hidden && s.d.texts) for (const t of s.d.texts) drawAnnotation(ctx, t, plot.x, side.y);
    for (const t of side.texts) if (!t.free) drawAnnotation(ctx, t, plot.x, side.y);
  }
  for (const n of d.notes || []) drawNote(ctx, plot, n);
  ctx.restore();
  // These may leave the plot.
  for (const side of sides) for (const t of side.texts) if (t.free) drawAnnotation(ctx, t, plot.x, side.y);

  if (!d.hidden) {
    const l = crisp(vp.x), r = crisp(right), t = crisp(vp.y), b = crisp(bottom), lines = [];
    if (d.border) lines.push([l, t, l, b], [l, b, r, b]);
    if (d.border && !d.open) lines.push([l, t, r, t], [r, t, r, b]);
    if (d.open && sides[1]) lines.push([r, t, r, b]);
    const dir = d.inside ? -1 : 1;
    const marks = (at, along, i, len) => at.forEach((p) => {
      const q = crisp(p);
      if (along) lines.push([q, b, q, b + len * dir]);
      else lines.push(i ? [r, q, r + len * dir, q] : [l, q, l - len * dir, q]);
    });
    if (d.tickLen > 0) {
      marks(xs.filter(inX), true, 0, d.tickLen);
      ys.forEach((y, i) => marks(y.filter(inY), false, i, d.tickLen));
      if (d.minorTicks) {
        marks(minorX(), true, 0, d.tickLen * 0.55);
        ys.forEach((y, i) => marks(minorY(i), false, i, d.tickLen * 0.55));
      }
    }
    strokes(ctx, lines, theme.axis, 1);
  }

  const ink = d.tickC || theme.tick, pad = d.tickLen + 5;
  const label = (t, x, y, px, room, color, turn, above, bold) => {
    const f = fit(t, px, Math.min(px, 11), room, bold);
    if (above) y -= f.px;
    drawText(ctx, f.t, x, y, f.px, color, 1, turn ? 1 : 0, turn, null, bold);
    if (f.cut) cut.push({ x: turn ? x - px : x - room / 2, y: turn ? y - room / 2 : y, w: turn ? 2 * px : room, h: turn ? room : px * LINE, t: plain(t) });
  };
  let xOffset = 0, yOffset = 0;
  if (plot.showX()) {
    const row = new LabelRow(6);
    xs.forEach((x, i) => {
      if (inX(x) && row.take(x, textWidth(xt.labels[i], d.tickPx) / 2)) drawText(ctx, xt.labels[i], x, bottom + pad, d.tickPx, ink, 1, 0);
    });
    if (xt.offset) {
      drawText(ctx, xt.offset, right, bottom + pad + d.tickPx + 4, d.tickPx, ink, 2, 0);
      xOffset = textWidth(xt.offset, d.tickPx) + 12;
    }
  }
  sides.forEach((side, i) => {
    let w = 0;
    if (plot.showY(i)) {
      const row = new LabelRow(4);
      for (let k = ys[i].length; k-- > 0;) {
        if (!inY(ys[i][k]) || !row.take(ys[i][k], d.tickPx * LINE / 2)) continue;
        drawText(ctx, yt[i].labels[k], i ? right + pad : vp.x - pad, ys[i][k], d.tickPx, ink, i ? 0 : 2, 1);
        w = Math.max(w, textWidth(yt[i].labels[k], d.tickPx));
      }
      if (yt[i].offset) {
        drawText(ctx, yt[i].offset, i ? right : vp.x, vp.y - 4, d.tickPx, ink, i ? 2 : 0, 2);
        yOffset = Math.max(yOffset, textWidth(yt[i].offset, d.tickPx) + 12);
      }
    }
    if (!d.hidden && side.y.d.label.length) {
      const away = pad + w + 6 + d.labelPx / 2;
      label(side.y.d.label, i ? right + away : vp.x - away, vp.y + vp.h / 2, d.labelPx, vp.h + 30, d.labelC || theme.text2, i ? -90 : 90);
    }
  });
  if (!d.hidden && d.x.label.length)
    label(d.x.label, vp.x + vp.w / 2, bottom + pad + d.tickPx + 4, d.labelPx, Math.max(40, vp.w - 2 * xOffset), d.labelC || theme.text2);
  if (d.title.length)
    label(d.title, vp.x + vp.w / 2, vp.y - 5, d.titlePx, Math.max(40, vp.w - 2 * yOffset), theme.text, 0, true, d.titleBold);

  if (d.bar) drawBar(ctx, plot, right + (sides[1] ? labelRoom(plot, 1, true) : 0) + 14);
}
function drawBar(ctx, plot, x) {
  const { bar, tickPx, labelPx } = plot.d, vp = plot.vp;
  if (!bar.picture) {
    bar.picture = document.createElement('canvas');
    bar.picture.width = 1;
    bar.picture.height = 256;
    const q = bar.picture.getContext('2d');
    q.putImageData(new ImageData(new Uint8ClampedArray(decode(bar.b)), 1, 256), 0, 0);
  }
  ctx.save();
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(bar.picture, x, vp.y, 14, vp.h);
  ctx.restore();
  const l = crisp(x), r = crisp(x + 14), t = crisp(vp.y), b = crisp(vp.y + vp.h);
  const lines = [[l, t, r, t], [r, t, r, b], [r, b, l, b], [l, b, l, t]];
  const row = new LabelRow(2), ink = plot.d.tickC || theme.tick;
  for (const [v, text] of bar.ticks) {
    const f = bar.hi !== bar.lo ? (v - bar.lo) / (bar.hi - bar.lo) : 0.5;
    const y = vp.y + (1 - Math.min(Math.max(f, 0), 1)) * vp.h;
    lines.push([r, crisp(y), r + 4, crisp(y)]);
    if (row.take(y, tickPx / 2)) drawText(ctx, text, x + 22, y, tickPx, ink, 0, 1);
  }
  strokes(ctx, lines, theme.axis, 1);
  if (bar.shared) drawText(ctx, bar.shared, x, vp.y - 4, tickPx, ink, 0, 2);
  if (bar.label) {
    const f = fit(bar.label, labelPx, 9, vp.h);
    drawText(ctx, f.t, x + 78, vp.y + vp.h / 2, f.px, plot.d.labelC || theme.text2, 1, 1, 90);
  }
}

function draw() {
  cut = [];
  g.setTransform(ratio, 0, 0, ratio, 0, 0);
  g.fillStyle = theme.bg;
  g.fillRect(0, 0, width, height);
  if (titleRect) {
    const f = fit(fig.title, 18 * 1.15, 12, titleRect.w);
    drawText(g, f.t, titleRect.x + titleRect.w / 2, titleRect.y, f.px, theme.text, 1, 0);
    if (f.cut) cut.push({ x: titleRect.x, y: titleRect.y, w: titleRect.w, h: 26, t: plain(fig.title) });
  }
  for (const p of plots) if (!p.d.picture) drawPlot(g, p);
}

let queued = false, settleTimer = 0;
// Lays out and draws before the next frame.
function refresh(moved) {
  if (moved) {
    lastMove = performance.now();
    clearTimeout(settleTimer);
    settleTimer = setTimeout(() => refresh(), SETTLE_MS + 20);
  }
  if (queued) return;
  queued = true;
  requestAnimationFrame(() => {
    queued = false;
    layout();
    draw();
    drawOver();
  });
}

// ─── Legends, pictures and the elements for the keyboard ────────────────────

function swatch(row) {
  const W = 22, H = 16, c = document.createElement('canvas'), dpr = Math.max(2, window.devicePixelRatio || 1);
  // Room for the round ends of the line.
  c.width = (W + 6) * dpr;
  c.height = H * dpr;
  c.style.width = W + 6 + 'px';
  c.style.height = H + 'px';
  const q = c.getContext('2d');
  q.setTransform(dpr, 0, 0, dpr, 3 * dpr, H / 2 * dpr);
  let y = 0;
  if (row.k === 'line') {
    lineStyle(q, row.c, row.w, row.dash);
    q.beginPath();
    q.moveTo(0, 0);
    q.lineTo(W, 0);
    q.stroke();
  } else if (row.k === 'fill') {
    q.fillStyle = row.c;
    q.beginPath();
    q.rect(W / 2 - 5, -5, 10, 10);
    q.fill();
  } else if (row.k === 'states') {
    q.globalAlpha = alphaOf(row.c);
    row.cs.forEach((c, i) => {
      q.fillStyle = c;
      q.fillRect(W / 2 - 9 + 18 * i / row.cs.length, -5, 18 / row.cs.length, 10);
    });
  } else if (row.k === 'stem') {
    lineStyle(q, row.c, 2.5);
    q.beginPath();
    q.moveTo(W / 2, 6);
    q.lineTo(W / 2, y = -3);
    q.stroke();
  }
  if (row.mk) {
    q.setLineDash([]);
    q.translate(W / 2, y);
    drawMarker(q, row.mk, row.c);
  }
  return c;
}
function buildLegend(plot) {
  const l = plot.d.legend, el = document.createElement('div');
  el.className = 'legend';
  el.style.font = l.s * fig.em + 'px/1.25 ' + FAMILY;
  el.style.padding = l.pad + 'px';
  el.style.background = l.bg;
  el.style.borderColor = l.edge;
  el.style.color = l.ink;
  for (const row of l.rows) {
    const b = document.createElement('button'), name = document.createElement('span');
    const s = plot.sides[row.side].series[row.i];
    b.type = 'button';
    b.title = plain(row.t);
    name.className = 'name';
    setText(name, row.t);
    b.append(swatch(row), name);
    b.setAttribute('aria-pressed', String(!s.hidden));
    b.addEventListener('click', () => {
      s.hidden = !s.hidden;
      b.setAttribute('aria-pressed', String(!s.hidden));
      plot.collect();
      hideTip();
      refresh();
    });
    b.style.minHeight = l.s + 6 + 'px';
    el.append(b);
  }
  stage.append(el);
  plot.legend = { el, w: 0, h: 0 };
}
// How much of each rectangle [x, y] of w x h the curves of a plot cover, to find the
// free corner.
function covered(plot, corners, w, h) {
  const { vp } = plot, f = 0.25, c = document.createElement('canvas');   // a small drawing does
  c.width = Math.max(1, Math.ceil(vp.w * f));
  c.height = Math.max(1, Math.ceil(vp.h * f));
  const q = c.getContext('2d', { willReadFrequently: true });
  q.setTransform(f, 0, 0, f, -vp.x * f, -vp.y * f);
  drawStrips(q, plot);
  for (const side of plot.sides) for (const s of side.series) if (!s.hidden) drawSeries(q, plot, side, s);
  return corners.map(([x, y]) => {
    const px = q.getImageData((x - vp.x) * f, (y - vp.y) * f, Math.max(1, w * f), Math.max(1, h * f)).data;
    let sum = 0;
    for (let i = 3; i < px.length; i += 4) sum += px[i];
    return sum / (255 * px.length / 4);
  });
}
function placeElements(plot) {
  const vp = plot.vp;
  if (plot.d.picture) {
    const pic = plot.d.picture, [cx, cy, cw, ch] = pic.cell;
    // The cell of the exported figure, as large as it fits here.
    const room = { x: vp.x - 16, y: vp.y - 34, w: vp.w + 32, h: vp.h + 50 };
    const f = Math.min(room.w / cw, room.h / ch);
    const el = plot.el.style, img = plot.img.style;
    el.left = room.x + (room.w - cw * f) / 2 + 'px';
    el.top = room.y + (room.h - ch * f) / 2 + 'px';
    el.width = cw * f + 'px';
    el.height = ch * f + 'px';
    img.left = -cx * f + 'px';
    img.top = -cy * f + 'px';
    img.width = pic.w * f + 'px';
    img.height = pic.h * f + 'px';
    return;
  }
  Object.assign(plot.el.style, { left: vp.x + 'px', top: vp.y + 'px', width: vp.w + 'px', height: vp.h + 'px' });
  const l = plot.d.legend;
  if (!l) return;
  const el = plot.legend.el, out = l.at === 'out', most = out ? Math.max(120, width * 0.35) : vp.w - 24;
  el.style.maxWidth = Math.max(40, most) + 'px';
  el.style.maxHeight = Math.max(30, out ? vp.h : vp.h - 24) + 'px';
  if (!plot.legend.w) {
    plot.legend.w = el.offsetWidth;
    if (out) refresh();   // the plot gives it room
  }
  const w = el.offsetWidth, h = el.offsetHeight;
  // In a plot that it would cover most of, it steps aside until there is room.
  el.style.visibility = !out && (w * h > 0.5 * vp.w * vp.h) ? 'hidden' : 'visible';
  if (out) {
    el.style.left = Math.min(width - w - 2, vp.x + vp.w + 12 + (plot.sides[1] ? labelRoom(plot, 1, true) : 0) + (plot.d.bar ? 82 + (plot.d.bar.label ? 20 : 0) : 0)) + 'px';
    el.style.top = vp.y + 'px';
    return;
  }
  const M = 12, x0 = vp.x + M, x1 = vp.x + vp.w - w - M, y0 = vp.y + M, y1 = vp.y + vp.h - h - M;
  const at = { tr: [x1, y0], tl: [x0, y0], br: [x1, y1], bl: [x0, y1] };
  // The corner is picked again for another size of the window only.
  const size = Math.round(vp.w) + 'x' + Math.round(vp.h);
  if (l.free && plot.legend.size !== size && performance.now() - lastMove > SETTLE_MS) {
    plot.legend.size = size;
    const order = [l.at, 'tr', 'tl', 'bl', 'br'].filter(Boolean);
    const n = covered(plot, order.map((c) => [at[c][0] - 8, at[c][1] - 8]), w + 16, h + 16);
    let best = 0;
    n.forEach((v, i) => { if (v < n[best] - 0.005) best = i; });
    plot.legend.at = order[best];
  }
  const [x, y] = at[plot.legend.at || l.at || 'tr'];
  el.style.left = Math.max(vp.x, x) + 'px';
  el.style.top = Math.max(vp.y, y) + 'px';
}

// ─── Reading values ─────────────────────────────────────────────────────────

const tip = document.createElement('div');
let shown = null;   // what the tip is about: {plot, x, y, color}

function hideTip() {
  shown = null;
  tip.hidden = true;
  drawOver();
}
// Rows of the tip: [name, value].
function showTip(hit, px, py) {
  shown = hit;
  tip.textContent = '';
  if (hit.head) {
    const head = document.createElement('div');
    head.className = 'head';
    if (hit.color) {
      const dot = document.createElement('span');
      dot.className = 'dot';
      dot.style.background = hit.color;
      head.append(dot);
    }
    const name = document.createElement('span');
    setText(name, hit.head);
    head.append(name);
    tip.append(head);
  }
  for (const [name, value] of hit.rows) {
    const row = document.createElement('div'), a = document.createElement('span'), b = document.createElement('span');
    row.className = 'row';
    a.textContent = name;
    setText(b, value);
    row.append(a, b);
    tip.append(row);
  }
  tip.hidden = false;
  const w = tip.offsetWidth, h = tip.offsetHeight, x = hit.x === undefined ? px : hit.x, y = hit.y === undefined ? py : hit.y;
  tip.style.left = Math.max(2, x + 14 + w > width ? x - 14 - w : x + 14) + 'px';
  tip.style.top = Math.min(Math.max(2, y - h - 10 < 2 ? y + 14 : y - h - 10), Math.max(2, height - h - 2)) + 'px';
  drawOver();
}
function names(plot, side) { return [plot.d.x.name || 'X', plot.sides[side].y.d.name || 'Y']; }
// The sample next to the pointer, at most `reach` pixels away.
function nearestPoint(plot, px, py, reach) {
  let best = null, least = reach * reach;
  const test = (s, side, X, Y, i, x, y, extra) => {
    const d = (x - px) * (x - px) + (y - py) * (y - py);
    // Of two at one place the one drawn last.
    if (d <= least) { least = d; best = { s, side, X, Y, i, x, y, extra }; }
  };
  const vp = plot.vp;
  plot.sides.forEach((side, k) => {
    for (const s of side.series) {
      if (s.hidden) continue;
      const lists = s.d.pts ? [[s.d.pts, null]] : s.d.parts.filter((p) => p.k === 'line' && (p.level !== undefined || p.levels)).map((p) => [p, p]);
      for (const [pts, part] of lists) {
        const X = column(pts.x), Y = column(pts.y), fx = plot.x.mapper(X.o), fy = side.y.mapper(Y.o);
        if (pts.only) {
          const v = pts.only === 'x' ? fx(X.v[0]) : fy(Y.v[0]);
          if (pts.only === 'x') test(s, k, X, Y, 0, v, py, { only: 'x' }); else test(s, k, X, Y, 0, px, v, { only: 'y' });
          continue;
        }
        const [begin, end] = inView(X, plot.x);
        for (let i = begin; i < end; ++i) {
          const x = fx(X.v[i]);
          if (!(Math.abs(x - px) <= reach)) continue;
          const y = fy(Y.v[i]);
          if (x < vp.x - 1 || x > vp.x + vp.w + 1 || y < vp.y - 1 || y > vp.y + vp.h + 1) continue;
          test(s, k, X, Y, i, x, y, part ? { part } : pts.v ? { v: pts.v } : null);
        }
      }
    }
  });
  return best;
}
function pointHit(plot, b) {
  const ay = plot.sides[b.side].y, [xn, yn] = names(plot, b.side), e = b.extra || {};
  const x = plot.x.read(b.X.v[b.i] + b.X.o), y = ay.read(b.Y.v[b.i] + b.Y.o);
  const rows = e.only === 'x' ? [[xn, x]] : e.only === 'y' ? [[yn, y]] : [[xn, x], [yn, y]];
  if (e.v) { const V = column(e.v); rows.push(['Value', readout(V.v[b.i] + V.o)]); }
  if (e.part) {
    let level = e.part.level;
    if (e.part.levels) for (const [first, v] of e.part.levels) if (first <= b.i) level = v;
    rows.unshift(['Level', readout(level)]);
  }
  return { plot, x: b.x, y: b.y, dot: true, color: b.s.d.c, head: b.s.d.name, rows };
}
function boxHit(plot, px, py) {
  let hit = null;
  plot.sides.forEach((side, k) => {
    for (const s of side.series) {
      if (s.hidden || !s.d.boxes) continue;
      const b = s.d.boxes, [x0, x1, y0, y1] = [b.x0, b.x1, b.y0, b.y1].map(column);
      const value = (c, i) => c.v[i] + c.o;
      for (let i = 0; i < x0.n; ++i) {
        let l = plot.x.px(value(x0, i)), r = plot.x.px(value(x1, i)), t = side.y.px(value(y1, i)), u = side.y.px(value(y0, i));
        if (r < l) [l, r] = [r, l];
        if (u < t) [t, u] = [u, t];
        // Thin and flat ones can be hit too.
        const wx = Math.max(0, 6 - (r - l)) / 2, wy = Math.max(0, 6 - (u - t)) / 2;
        if (px < l - wx || px > r + wx || py < t - wy || py > u + wy) continue;
        const [xn, yn] = names(plot, k);
        const rows = b.rows.map((row) => {
          const v = value(column(row.v), i);
          if (row.f === 'x') {
            const cat = s.d.catx && s.d.catx.names && s.d.catx.names.find((c) => c[0] === v);
            return [row.n === 'X' ? xn : row.n, cat ? cat[1] : plot.x.read(v)];
          }
          if (row.f === 'y') {
            const cat = s.d.caty && s.d.caty.names && s.d.caty.names.find((c) => c[0] === v);
            return [row.n === 'Y' ? yn : row.n, cat ? cat[1] : side.y.read(v)];
          }
          if (row.f === 'bin') return [row.n, '[' + plot.x.read(value(x0, i)) + ', ' + plot.x.read(value(x1, i)) + ')'];
          return [row.n, readout(v)];
        });
        hit = { plot, color: s.d.c, head: s.d.name, rows };
      }
    }
  });
  return hit;
}
// The band of a strip of states: its state, and from when to when it lasts.
function stripHit(plot, px, py) {
  const row = stripRows(plot).find((r) => py >= r.y && py <= r.y + r.h);
  if (!row) return null;
  const { strip, name } = row.s.d;
  let i = runAt(strip, plot.x.value(px));
  if (i < 0) i = runAt(strip, plot.x.value(px - 1));   // one that is drawn wider than it is
  if (i < 0) return null;
  const at = (ref) => { const c = column(ref); return c.v[i] + c.o; };
  const state = strip.states[at(strip.s)], many = strip.n ? at(strip.n) : 1;
  return { plot, color: state[3], head: name,
           rows: [...(many > 1 ? [['Bands', String(many)], ['Longest', state[0]]] : [['State', state[0]]]),
                  ['From', plot.x.read(at(strip.x))], ['To', plot.x.read(at(strip.e))]] };
}
function areaHit(plot, px, py) {
  let hit = null;
  const x = plot.x.value(px);
  plot.sides.forEach((side, k) => {
    const y = side.y.value(py), [xn, yn] = names(plot, k);
    for (const s of side.series) if (!s.hidden) for (const p of s.d.parts) {
      if (p.k === 'image') {
        const [u, v] = cellAt(p, x, y), c = Math.floor(u), r = Math.floor(v);
        if (!(c >= 0 && c < p.cols && r >= 0 && r < p.rows)) continue;
        const i = r * p.cols + c, at = cellCentre(p, c, r), rows = [];
        const named = (cat, value, axis) => {
          const found = cat && cat.names && cat.names.find((q) => q[0] === value);
          return found ? found[1] : axis.read(value);
        };
        rows.push([xn, named(s.d.catx, at[0], plot.x)], [yn, named(s.d.caty, at[1], side.y)]);
        if (p.rgba) rows.push(['RGB', Array.from(column(p.rgba).v.slice(4 * i, 4 * i + 3)).join(', ')]);
        else { const V = column(p.v); rows.push([p.mean ? 'Mean' : 'Value', Number.isFinite(V.v[i]) ? readout(V.v[i] + V.o) : 'NaN']); }
        if (!p.mean) rows.push(['Cell', 'col ' + c + ', row ' + r]);
        hit = { plot, color: p.rgba ? null : s.d.c, head: s.d.name, rows };
      } else if (p.k === 'band') {
        const X = column(p.x), L = column(p.lo), H = column(p.hi), f = plot.x.mapper(X.o);
        const [begin, end] = inView(X, plot.x);
        let best = -1, least = Infinity;
        for (let i = begin; i < end; ++i) {
          const d = Math.abs(f(X.v[i]) - px);
          if (d < least && Number.isFinite(L.v[i] + H.v[i])) { least = d; best = i; }
        }
        if (best < 0) continue;
        const a = side.y.px(H.v[best] + H.o), b = side.y.px(L.v[best] + L.o);
        if (py < Math.min(a, b) - 2 || py > Math.max(a, b) + 2) continue;
        hit = { plot, color: s.d.c, head: s.d.name,
                rows: [[xn, plot.x.read(X.v[best] + X.o)], ['Upper', side.y.read(H.v[best] + H.o)], ['Lower', side.y.read(L.v[best] + L.o)]] };
      }
    }
  });
  return hit;
}
function probe(px, py, reach) {
  const label = cut.find((c) => px >= c.x && px <= c.x + c.w && py >= c.y && py <= c.y + c.h);
  if (label) return showTip({ head: label.t, rows: [] }, px, py);
  const plot = plots.find((p) => !p.d.picture && inside(p.vp, px, py));
  if (!plot) return hideTip();
  const close = nearestPoint(plot, px, py, 10);
  const hit = close ? pointHit(plot, close) : stripHit(plot, px, py) || boxHit(plot, px, py) || areaHit(plot, px, py);
  if (hit) return showTip(hit, px, py);
  const far = nearestPoint(plot, px, py, reach);
  return far ? showTip(pointHit(plot, far), px, py) : hideTip();
}
const inside = (r, x, y) => x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;

let selection = null;   // zoom box: [plot, x0, y0, x1, y1]
function drawOver() {
  top2d.setTransform(1, 0, 0, 1, 0, 0);
  top2d.clearRect(0, 0, over.width, over.height);
  top2d.setTransform(ratio, 0, 0, ratio, 0, 0);
  if (shown && shown.dot) {
    top2d.beginPath();
    top2d.arc(shown.x, shown.y, 5, 0, 2 * Math.PI);
    top2d.fillStyle = shown.color;
    top2d.fill();
    top2d.lineWidth = 2;
    top2d.strokeStyle = theme.bg;
    top2d.stroke();
  }
  if (selection) {
    const [, x0, y0, x1, y1] = selection;
    top2d.fillStyle = theme.text;
    top2d.globalAlpha = 0.12;
    top2d.fillRect(x0, y0, x1 - x0, y1 - y0);
    top2d.globalAlpha = 0.8;
    top2d.strokeStyle = theme.text;
    top2d.lineWidth = 1;
    top2d.strokeRect(x0, y0, x1 - x0, y1 - y0);
    top2d.globalAlpha = 1;
  }
}

// ─── Moving the view ────────────────────────────────────────────────────────

// Sets the x limits of a plot and of all that move with it.
function setX(plot, lo, hi) {
  if (!plot.x.set(lo, hi)) return;
  for (const p of plots) if (p !== plot && !p.d.picture && p.d.xg === plot.d.xg) p.x.set(lo, hi);
}
function setY(plot, i, lo, hi) {
  if (!plot.sides[i].y.set(lo, hi)) return;
  plot.sides[i].y.auto = false;
  if (i === 0) for (const p of plots) if (p !== plot && !p.d.picture && p.d.yg === plot.d.yg) { p.sides[0].y.set(lo, hi); p.sides[0].y.auto = false; }
}
// What a gesture at a place moves: the plot, or one of its axes.
function targetAt(px, py) {
  let best = null;
  for (const plot of plots) {
    if (plot.d.picture) continue;
    const vp = plot.vp, d = plot.d;
    if (inside(vp, px, py)) return { plot, x: true, y: plot.sides.map(() => true) };
    if (d.hidden) continue;
    const left = d.tickLen + 11 + plot.hold.left + d.labelPx * 1.5, below = d.tickLen + 9 + d.tickPx * 1.25 + d.labelPx * 1.25;
    if (py >= vp.y && py <= vp.y + vp.h) {
      if (px < vp.x && px >= vp.x - left) best = { plot, x: false, y: [true, false] };
      else if (plot.sides[1] && px > vp.x + vp.w && px <= vp.x + vp.w + left) best = { plot, x: false, y: [false, true] };
    } else if (px >= vp.x && px <= vp.x + vp.w && py > vp.y + vp.h && py <= vp.y + vp.h + below) best = { plot, x: true, y: [false, false] };
  }
  return best;
}
// Zooms by fx, fy around a pixel and moves by dx, dy pixels.  A y axis that keeps to
// what x shows moves only with a gesture on y alone, and stays then where it was put.
function change(t, px, py, fx, fy, dx, dy) {
  const plot = t.plot;
  if (t.x && (fx !== 1 || dx)) setX(plot, ...plot.x.zoomed(px, fx, dx));
  plot.sides.forEach((side, i) => {
    if (t.y[i] && (fy !== 1 || dy) && !(t.x && side.y.follows())) setY(plot, i, ...side.y.zoomed(py, fy, dy));
  });
  refresh(true);
}
function reset(t) {
  if (t.x) for (const p of plots) if (!p.d.picture && p.d.xg === t.plot.d.xg) p.x.set(...p.x.home);
  const first = (y) => { y.set(...y.home); y.auto = !!y.d.auto; };
  t.plot.sides.forEach((side, i) => {
    if (!t.y[i]) return;
    first(side.y);
    if (i === 0) for (const p of plots) if (!p.d.picture && p.d.yg === t.plot.d.yg) first(p.sides[0].y);
  });
  moveEnded = true;
  refresh(true);
}

const pointers = new Map();
let drag = null;   // {t, mode, x, y, x0, y0, moved}
let lastTap = { t: -1e9, x: 0, y: 0 };
function at(e) {
  const r = stage.getBoundingClientRect();
  return [e.clientX - r.left, e.clientY - r.top];
}
over.addEventListener('pointerdown', (e) => {
  const [x, y] = at(e);
  over.setPointerCapture(e.pointerId);
  pointers.set(e.pointerId, [x, y]);
  if (pointers.size === 2) {
    const [a, b] = [...pointers.values()];
    drag = { t: targetAt((a[0] + b[0]) / 2, (a[1] + b[1]) / 2), mode: 'pinch', a, b };
    hideTip();
    return;
  }
  if (pointers.size > 2) return;
  const t = targetAt(x, y);
  const mode = e.button === 2 ? 'zoom' : e.button === 0 && (e.ctrlKey || e.metaKey) ? 'box' : 'pan';
  drag = t && { t, mode, x, y, x0: x, y0: y, moved: false };
});
over.addEventListener('pointermove', (e) => {
  const [x, y] = at(e);
  if (pointers.has(e.pointerId)) pointers.set(e.pointerId, [x, y]);
  if (!pointers.size) {
    const t = targetAt(x, y);
    over.style.cursor = !t ? 'default' : t.x && t.y[0] ? 'crosshair' : t.x ? 'ew-resize' : 'ns-resize';
    if (e.pointerType !== 'touch') probe(x, y, 40);
    return;
  }
  if (!drag || !drag.t) return;
  if (drag.mode === 'pinch') {
    if (pointers.size < 2) return;
    const [a, b] = [...pointers.values()], { a: p, b: q, t } = drag;
    const spread = (i) => {
      const before = Math.abs(p[i] - q[i]), now = Math.abs(a[i] - b[i]);
      return before > 30 && now > 10 ? before / now : 1;
    };
    const mid = (u, v, i) => (u[i] + v[i]) / 2;
    const near2 = Math.hypot(p[0] - q[0], p[1] - q[1]) / Math.max(10, Math.hypot(a[0] - b[0], a[1] - b[1]));
    // Fingers side by side zoom x, above each other y, and both when they are apart both ways.
    const dx = Math.abs(p[0] - q[0]), dy = Math.abs(p[1] - q[1]);
    const fx = dx > 2 * dy || dy > 2 * dx ? spread(0) : near2, fy = dx > 2 * dy || dy > 2 * dx ? spread(1) : near2;
    change(t, mid(p, q, 0), mid(p, q, 1), dy > 2 * dx ? 1 : fx, dx > 2 * dy ? 1 : fy, mid(a, b, 0) - mid(p, q, 0), mid(a, b, 1) - mid(p, q, 1));
    drag.a = a;
    drag.b = b;
    return;
  }
  if (!drag.moved && Math.hypot(x - drag.x0, y - drag.y0) < 4) return;
  if (!drag.moved) { drag.moved = true; hideTip(); over.style.cursor = drag.mode === 'pan' ? 'grabbing' : 'crosshair'; }
  if (drag.mode === 'box') {
    const vp = drag.t.plot.vp, cx = (v) => Math.min(Math.max(v, vp.x), vp.x + vp.w), cy = (v) => Math.min(Math.max(v, vp.y), vp.y + vp.h);
    const tall = drag.t.plot.sides[0].y.follows();   // y keeps to what x shows
    selection = [drag.t.plot, cx(drag.x0), tall ? vp.y : cy(drag.y0), cx(x), tall ? vp.y + vp.h : cy(y)];
    drawOver();
  } else if (drag.mode === 'zoom') {
    change(drag.t, drag.x0, drag.y0, Math.exp((drag.x - x) / 150), Math.exp((y - drag.y) / 150), 0, 0);
  } else change(drag.t, 0, 0, 1, 1, x - drag.x, y - drag.y);
  drag.x = x;
  drag.y = y;
});
function release(e) {
  const [x, y] = at(e);
  const known = pointers.delete(e.pointerId), was = drag;
  drag = null;
  if (was && (was.moved || was.mode === 'pinch')) { moveEnded = true; refresh(true); }
  if (!known || e.type === 'pointercancel') { selection = null; drawOver(); return; }
  if (selection) {
    const [plot, x0, y0, x1, y1] = selection;
    selection = null;
    if (Math.abs(x1 - x0) > 4 && Math.abs(y1 - y0) > 4) {
      const span = (axis, a, b) => {
        const u = axis.value(Math.min(a, b)), v = axis.value(Math.max(a, b));
        return axis.k > 0 ? [u, v] : [v, u];
      };
      const ylim = plot.sides[0].y.follows() ? [] : plot.sides.map((s) => span(s.y, y0, y1));
      setX(plot, ...span(plot.x, x0, x1));
      ylim.forEach((l, i) => setY(plot, i, ...l));
      moveEnded = true;
      refresh(true);
    }
    drawOver();
    return;
  }
  if (!was || was.moved || was.mode === 'pinch' || e.button !== 0) return;
  // A second tap or click at the same place shows the first view again.
  const now = performance.now();
  if (now - lastTap.t < 350 && Math.hypot(x - lastTap.x, y - lastTap.y) < 25) {
    lastTap.t = -1e9;
    hideTip();
    reset(was.t);
    return;
  }
  lastTap = { t: now, x, y };
  if (e.pointerType === 'touch') probe(x, y, 60);
}
over.addEventListener('pointerup', release);
over.addEventListener('pointercancel', release);
// A finger that is lifted leaves too: what it read stays.
over.addEventListener('pointerleave', (e) => { if (!pointers.size && e.pointerType !== 'touch') hideTip(); });
over.addEventListener('contextmenu', (e) => e.preventDefault());
over.addEventListener('wheel', (e) => {
  const [x, y] = at(e), t = targetAt(x, y);
  if (!t) return;   // the page scrolls
  e.preventDefault();
  // Some browsers turn the wheel sideways while Shift is held.
  const lines = e.deltaMode === 1 ? 33 : e.deltaMode === 2 ? 300 : 1;
  const turned = Math.min(Math.max((e.deltaY || e.deltaX) * lines, -400), 400);
  const f = Math.exp(turned * 0.0016);
  hideTip();
  const onlyY = e.ctrlKey && t.y.some(Boolean);
  change(onlyY ? { ...t, x: false } : t, x, y, f, e.shiftKey && t.x ? 1 : f, 0, 0);
}, { passive: false });

function onKey(plot, e) {
  plot.el.classList.remove('clicked');
  if (e.ctrlKey || e.metaKey || e.altKey) return;
  const t = { plot, x: true, y: plot.sides.map(() => true) }, vp = plot.vp, cx = vp.x + vp.w / 2, cy = vp.y + vp.h / 2;
  const far = e.shiftKey ? 0.5 : 0.1;
  switch (e.key) {
    case 'ArrowLeft': change(t, cx, cy, 1, 1, vp.w * far, 0); break;
    case 'ArrowRight': change(t, cx, cy, 1, 1, -vp.w * far, 0); break;
    case 'ArrowUp': change(t, cx, cy, 1, 1, 0, vp.h * far); break;
    case 'ArrowDown': change(t, cx, cy, 1, 1, 0, -vp.h * far); break;
    case '+': case '=': change(t, cx, cy, 0.8, 0.8, 0, 0); break;
    case '-': case '_': change(t, cx, cy, 1.25, 1.25, 0, 0); break;
    case '0': case 'Home': reset(t); break;
    case 'Escape': hideTip(); return;
    default: return;
  }
  moveEnded = true;
  hideTip();
  e.preventDefault();
}

// ─── Start ──────────────────────────────────────────────────────────────────

function start() {
  document.body.style.background = theme.bg;
  document.body.style.color = theme.text2;
  const dark = rgbOf(theme.bg).reduce((a, b) => a + b) < 384;
  document.documentElement.style.colorScheme = dark ? 'dark' : 'light';
  for (const c of [canvas, over]) c.setAttribute('aria-hidden', 'true');
  stage.append(canvas);
  for (const plot of plots) {
    const el = plot.el = document.createElement('div');
    if (plot.d.picture) {
      el.className = 'picture';
      plot.img = document.createElement('img');
      plot.img.alt = plot.d.picture.alt || '3D plot';
      plot.img.draggable = false;
      plot.img.src = 'data:image/svg+xml;base64,' + fig.data[plot.d.picture.b];
      el.append(plot.img);
    } else {
      el.className = 'plot';
      el.tabIndex = 0;
      el.setAttribute('role', 'group');
      const list = plot.sides.flatMap((s) => s.series.map((q) => plain(q.d.name))).filter(Boolean).slice(0, 20);
      el.setAttribute('aria-label', (plain(plot.d.title) || 'Plot') + (list.length ? ': ' + list.join(', ') : '')
        + '. Arrow keys move, plus and minus zoom, 0 shows the first view.');
      el.addEventListener('keydown', (e) => onKey(plot, e));
    }
    stage.append(el);
  }
  stage.append(over);
  over.addEventListener('pointerup', (e) => {
    const [x, y] = at(e), plot = plots.find((p) => !p.d.picture && inside(p.vp, x, y));
    if (!plot) return;
    plot.el.classList.add('clicked');   // no ring, until a key is used
    plot.el.focus({ preventScroll: true });
  });
  for (const plot of plots) if (plot.d.legend) buildLegend(plot);
  tip.id = 'tip';
  tip.hidden = true;
  tip.style.background = theme.box;
  tip.style.borderColor = theme.edge;
  tip.style.color = theme.text;
  stage.append(tip);

  for (const text of fig.remarks || []) {
    const p = document.createElement('p');
    p.textContent = text;
    foot.append(p);
  }
  if (plots.some((p) => !p.d.picture)) {
    const hint = document.createElement('p');
    hint.className = 'hint';
    hint.textContent = window.matchMedia('(pointer: coarse)').matches
      ? 'Drag to move, pinch to zoom, tap to read a value, tap twice for the first view. Tap a legend entry to hide its curve.'
      : 'Drag to move, wheel to zoom, Ctrl+drag for a zoom box, double-click for the first view. Click a legend entry to hide its curve.';
    foot.append(hint);
  }
  window.addEventListener('resize', () => { hideTip(); refresh(); });
  // Another screen, or the zoom of the browser.
  const watch = () => {
    const q = window.matchMedia(`(resolution: ${window.devicePixelRatio}dppx)`);
    q.addEventListener('change', () => { refresh(); watch(); }, { once: true });
  };
  watch();
  layout();
  layout();   // with the size of the legends known
  draw();
  document.documentElement.dataset.ready = '1';
}

// For tests, and for a look from the browser's console.
window.spectraViewer = {
  figure: fig,
  plots,
  column,
  ticks: ticksFor,
  minorTicks,
  timeReadout,
  readout,
  zone: (d) => new Zone(d),
  setAutoRanges,
  markedBands,
  stripRows,
  stripBands,
  refresh() { layout(); draw(); drawOver(); },
};

const fonts = [[fig.font, '400'], [fig.fontBold, '700']].filter(([data]) => data !== undefined)
  .map(([data, weight]) => new FontFace('Inter', decode(data).buffer, { weight }));
if (fonts.length) Promise.all(fonts.map((f) => f.load().then(() => { document.fonts.add(f); }, () => {}))).then(start);
else start();
})();
