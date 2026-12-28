#!/usr/bin/env node
"use strict";

const fs = require("fs");
const path = require("path");

const ROOT = path.resolve(__dirname, "..");
const DEFAULT_INPUT = path.join(ROOT, ".artifacts", "bench-v0.7.0", "summary.json");
const DEFAULT_OUT_DIR = path.join(ROOT, "docs", "benchmark", "charts", "io_uring");

// ---------------------------------------------------------------------------
// Visual Design Tokens (Editorial / Tailwind / Datawrapper Light Theme)
// ---------------------------------------------------------------------------
const FONT =
  'Inter, -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, "Helvetica Neue", Arial, sans-serif';

const COLORS = {
  cardBg: "#FFFFFF",
  cardBorder: "#E2E8F0",
  panelBg: "#F8FAFC",
  panelBorder: "#E2E8F0",
  divider: "#F1F5F9",

  title: "#0F172A",
  subtitle: "#475569",
  label: "#334155",
  tick: "#64748B",
  muted: "#94A3B8",

  grid: "#E2E8F0",
  axis: "#CBD5E1",

  bnio: "#2563EB",
  bnioGradTop: "#3B82F6",
  bnioGradBot: "#1D4ED8",

  asio: "#F59E0B",
  asioLine: "#EA580C",
  asioGradTop: "#FBBF24",
  asioGradBot: "#D97706",

  pillWinBg: "#ECFDF5",
  pillWinBorder: "#A7F3D0",
  pillWinText: "#047857",

  pillTieBg: "#F1F5F9",
  pillTieBorder: "#CBD5E1",
  pillTieText: "#334155",

  pillLossBg: "#FFFBEB",
  pillLossBorder: "#FDE68A",
  pillLossText: "#B45309",
};

// ---------------------------------------------------------------------------
// CLI Argument Parsing
// ---------------------------------------------------------------------------
function parseArgs(argv) {
  let input = DEFAULT_INPUT;
  let outDir = DEFAULT_OUT_DIR;

  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === "--input" || arg === "-i") {
      if (i + 1 >= argv.length) {
        throw new Error(`Missing value for ${arg}`);
      }
      input = path.resolve(argv[++i]);
    } else if (arg.startsWith("--input=")) {
      input = path.resolve(arg.slice("--input=".length));
    } else if (arg === "--out-dir" || arg === "-o") {
      if (i + 1 >= argv.length) {
        throw new Error(`Missing value for ${arg}`);
      }
      outDir = path.resolve(argv[++i]);
    } else if (arg.startsWith("--out-dir=")) {
      outDir = path.resolve(arg.slice("--out-dir=".length));
    } else if (arg === "--help" || arg === "-h") {
      console.log(
        "Usage: node scripts/plot_benchmarks_svg.js [--input PATH] [--out-dir DIR]\n" +
          `  --input PATH   Input summary JSON (default: ${DEFAULT_INPUT})\n` +
          `  --out-dir DIR  Output directory for SVGs (default: ${DEFAULT_OUT_DIR})`
      );
      process.exit(0);
    } else {
      throw new Error(`Unknown argument: ${arg}`);
    }
  }
  return { input, outDir };
}

// ---------------------------------------------------------------------------
// Safe Numeric & Formatting Utilities
// ---------------------------------------------------------------------------
function safeNum(value, fallback = 0) {
  const num = Number(value);
  return Number.isFinite(num) ? num : fallback;
}

function safeRatio(bnio, asio) {
  const a = safeNum(bnio, 0);
  const b = safeNum(asio, 0);
  if (b <= 0 || a <= 0) return 1;
  return a / b;
}

function coord(value) {
  const num = safeNum(value, 0);
  return Number(num.toFixed(2));
}

function escapeXml(value) {
  return String(value == null ? "" : value)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&apos;");
}

function fmtCompact(value) {
  const v = safeNum(value, 0);
  const abs = Math.abs(v);
  if (abs === 0) return "0";
  if (abs >= 1e9) {
    return `${(v / 1e9).toFixed(abs >= 1e10 ? 1 : 2)}G`;
  }
  if (abs >= 1e6) {
    if (abs >= 100e6) return `${Math.round(v / 1e6)}M`;
    if (abs >= 10e6) return `${(v / 1e6).toFixed(1)}M`;
    return `${(v / 1e6).toFixed(2)}M`;
  }
  if (abs >= 1e3) {
    if (abs >= 100e3) return `${Math.round(v / 1e3)}k`;
    if (abs >= 10e3) return `${(v / 1e3).toFixed(1)}k`;
    return `${(v / 1e3).toFixed(2)}k`;
  }
  if (abs >= 100) return `${Math.round(v)}`;
  if (abs >= 10) return `${v.toFixed(1).replace(/\.0$/, "")}`;
  return `${v.toFixed(2).replace(/\.?0+$/, "")}`;
}

function fmtAxis(value) {
  const v = safeNum(value, 0);
  const abs = Math.abs(v);
  if (abs === 0) return "0";
  if (abs >= 1e9) {
    return `${(v / 1e9).toFixed(1).replace(/\.0$/, "")}G`;
  }
  if (abs >= 1e6) {
    const m = v / 1e6;
    const dec = abs >= 10e6 ? 0 : 1;
    return `${m.toFixed(dec).replace(/\.0$/, "")}M`;
  }
  if (abs >= 1e3) {
    const k = v / 1e3;
    const dec = abs >= 10e3 ? 0 : 1;
    return `${k.toFixed(dec).replace(/\.0$/, "")}k`;
  }
  if (abs >= 10) return `${Math.round(v)}`;
  return `${v.toFixed(1).replace(/\.0$/, "")}`;
}

function fmtRatio(ratio) {
  const r = safeNum(ratio, 1);
  if (r >= 100) return `${Math.round(r)}×`;
  if (r >= 10) return `${r.toFixed(1)}×`;
  return `${r.toFixed(2)}×`;
}

function fmtBytes(bytes) {
  const b = safeNum(bytes, 0);
  if (b >= 1024 * 1024 && b % (1024 * 1024) === 0) return `${b / (1024 * 1024)} MB`;
  if (b >= 1024 && b % 1024 === 0) return `${b / 1024} KB`;
  return `${b} B`;
}

function fmtCount(n) {
  const v = safeNum(n, 0);
  if (v >= 1024 && v % 1024 === 0 && v >= 1024) {
    return `${v / 1024}k`;
  }
  return v.toLocaleString("en-US");
}

function formatAsioVersion(tag) {
  if (!tag) return "1.30.2";
  const cleaned = String(tag)
    .replace(/^asio[-_]?/i, "")
    .replace(/[-_]/g, ".");
  return cleaned || String(tag);
}

function uniqueSorted(values, fallback) {
  const set = new Set(values.filter((v) => Number.isFinite(Number(v))).map(Number));
  if (set.size === 0) return fallback.slice();
  return Array.from(set).sort((a, b) => a - b);
}

function niceAxisScale(values, { divisions = 4, headroom = 1.15 } = {}) {
  const finite = values.map((v) => safeNum(v, 0)).filter((v) => v > 0);
  const rawMax = finite.length > 0 ? Math.max(...finite) : 1;
  const target = rawMax * headroom;
  const rawStep = target / divisions;
  const exp = Math.floor(Math.log10(rawStep));
  const pow = 10 ** exp;
  const frac = rawStep / pow;

  let niceFrac;
  if (frac <= 1) niceFrac = 1;
  else if (frac <= 1.5) niceFrac = 1.5;
  else if (frac <= 2) niceFrac = 2;
  else if (frac <= 2.5) niceFrac = 2.5;
  else if (frac <= 3) niceFrac = 3;
  else if (frac <= 4) niceFrac = 4;
  else if (frac <= 5) niceFrac = 5;
  else if (frac <= 6) niceFrac = 6;
  else if (frac <= 8) niceFrac = 8;
  else niceFrac = 10;

  const step = niceFrac * pow;
  const tickCount = Math.max(divisions, Math.ceil(target / step));
  const max = step * tickCount;
  const ticks = [];
  for (let i = 0; i <= tickCount; i += 1) {
    ticks.push(step * i);
  }
  return { max, ticks };
}

// ---------------------------------------------------------------------------
// SVG Primitives
// ---------------------------------------------------------------------------
function svgText(x, y, value, opts = {}) {
  const {
    size = 12,
    fill = COLORS.label,
    anchor = "middle",
    weight = 400,
    opacity = 1,
    tabular = false,
    baseline = "middle",
    letterSpacing = "",
  } = opts;
  const styleAttr = tabular ? ' style="font-variant-numeric: tabular-nums"' : "";
  const lsAttr = letterSpacing ? ` letter-spacing="${letterSpacing}"` : "";
  const opAttr = opacity !== 1 ? ` opacity="${coord(opacity)}"` : "";
  return (
    `<text x="${coord(x)}" y="${coord(y)}" text-anchor="${anchor}"` +
    ` dominant-baseline="${baseline}" font-family="${escapeXml(FONT)}"` +
    ` font-size="${coord(size)}" font-weight="${weight}" fill="${fill}"` +
    `${lsAttr}${opAttr}${styleAttr}>${escapeXml(value)}</text>`
  );
}

function svgRect(x, y, w, h, fill, opts = {}) {
  const { rx = 0, stroke = "", strokeWidth = 1, opacity = 1 } = opts;
  const rxAttr = rx > 0 ? ` rx="${coord(rx)}"` : "";
  const strokeAttr = stroke ? ` stroke="${stroke}" stroke-width="${coord(strokeWidth)}"` : "";
  const opAttr = opacity !== 1 ? ` opacity="${coord(opacity)}"` : "";
  return (
    `<rect x="${coord(x)}" y="${coord(y)}" width="${coord(Math.max(0, w))}"` +
    ` height="${coord(Math.max(0, h))}" fill="${fill}"${rxAttr}${strokeAttr}${opAttr}/>`
  );
}

function svgTopRoundedBar(x, y, w, h, fill, radius = 4) {
  const height = Math.max(0, safeNum(h, 0));
  const width = Math.max(0, safeNum(w, 0));
  if (height <= 0 || width <= 0) return "";
  const r = Math.min(radius, width / 2, height);
  const x0 = coord(x);
  const y0 = coord(y);
  const x1 = coord(x + width);
  const y1 = coord(y + height);
  const rC = coord(r);
  const d =
    `M ${x0} ${y1} ` +
    `L ${x0} ${coord(y + r)} ` +
    `Q ${x0} ${y0} ${coord(x + r)} ${y0} ` +
    `L ${coord(x + width - r)} ${y0} ` +
    `Q ${x1} ${y0} ${x1} ${coord(y + r)} ` +
    `L ${x1} ${y1} Z`;
  return `<path d="${d}" fill="${fill}"/>`;
}

function svgLine(x1, y1, x2, y2, opts = {}) {
  const { stroke = COLORS.grid, width = 1, dash = "", opacity = 1 } = opts;
  const dashAttr = dash ? ` stroke-dasharray="${dash}"` : "";
  const opAttr = opacity !== 1 ? ` opacity="${coord(opacity)}"` : "";
  return (
    `<line x1="${coord(x1)}" y1="${coord(y1)}" x2="${coord(x2)}" y2="${coord(y2)}"` +
    ` stroke="${stroke}" stroke-width="${coord(width)}"${dashAttr}${opAttr}/>`
  );
}

function svgCircle(cx, cy, r, fill, stroke = "", strokeWidth = 2.2) {
  const strokeAttr = stroke
    ? ` stroke="${stroke}" stroke-width="${coord(strokeWidth)}"`
    : "";
  return `<circle cx="${coord(cx)}" cy="${coord(cy)}" r="${coord(r)}" fill="${fill}"${strokeAttr}/>`;
}

function ratioPillStyle(ratio) {
  const r = safeNum(ratio, 1);
  if (r >= 1.02) {
    return {
      bg: COLORS.pillWinBg,
      border: COLORS.pillWinBorder,
      text: COLORS.pillWinText,
    };
  }
  if (r < 0.98) {
    return {
      bg: COLORS.pillLossBg,
      border: COLORS.pillLossBorder,
      text: COLORS.pillLossText,
    };
  }
  return {
    bg: COLORS.pillTieBg,
    border: COLORS.pillTieBorder,
    text: COLORS.pillTieText,
  };
}

function svgRatioPill(cx, cy, ratio, opts = {}) {
  const { prefix = "", fontSize = 10.5, height = 20, anchor = "middle" } = opts;
  const label = `${prefix}${fmtRatio(ratio)}`;
  const style = ratioPillStyle(ratio);
  const charW = fontSize * 0.62;
  const w = Math.max(44, Math.ceil(label.length * charW + 14));
  let x = cx - w / 2;
  if (anchor === "end") x = cx - w;
  else if (anchor === "start") x = cx;
  const y = cy - height / 2;
  return (
    svgRect(x, y, w, height, style.bg, {
      rx: height / 2,
      stroke: style.border,
      strokeWidth: 1,
    }) +
    svgText(x + w / 2, cy + 0.4, label, {
      size: fontSize,
      fill: style.text,
      weight: 600,
      tabular: true,
    })
  );
}

function commonDefs(extraDefs = "") {
  return (
    "<defs>" +
    `<linearGradient id="bnio-bar-grad" x1="0" y1="0" x2="0" y2="1">` +
    `<stop offset="0%" stop-color="${COLORS.bnioGradTop}"/>` +
    `<stop offset="100%" stop-color="${COLORS.bnioGradBot}"/>` +
    `</linearGradient>` +
    `<linearGradient id="asio-bar-grad" x1="0" y1="0" x2="0" y2="1">` +
    `<stop offset="0%" stop-color="${COLORS.asioGradTop}"/>` +
    `<stop offset="100%" stop-color="${COLORS.asioGradBot}"/>` +
    `</linearGradient>` +
    `<linearGradient id="bnio-area-grad" x1="0" y1="0" x2="0" y2="1">` +
    `<stop offset="0%" stop-color="${COLORS.bnio}" stop-opacity="0.14"/>` +
    `<stop offset="100%" stop-color="${COLORS.bnio}" stop-opacity="0.01"/>` +
    `</linearGradient>` +
    `<linearGradient id="asio-area-grad" x1="0" y1="0" x2="0" y2="1">` +
    `<stop offset="0%" stop-color="${COLORS.asio}" stop-opacity="0.10"/>` +
    `<stop offset="100%" stop-color="${COLORS.asio}" stop-opacity="0.005"/>` +
    `</linearGradient>` +
    extraDefs +
    "</defs>"
  );
}

function svgCardDocument({
  width,
  height,
  title,
  subtitle,
  legendType = "bar",
  footerLeft = "",
  footerRight = "",
  extraDefs = "",
  body = "",
}) {
  let content = commonDefs(extraDefs);

  // Outer crisp white rounded card
  content += svgRect(0.5, 0.5, width - 1, height - 1, COLORS.cardBg, {
    rx: 12,
    stroke: COLORS.cardBorder,
    strokeWidth: 1,
  });

  // Header block (editorial left-aligned title + subtitle, right-aligned legend)
  content += svgText(32, 32, title, {
    size: 18,
    fill: COLORS.title,
    anchor: "start",
    weight: 700,
    letterSpacing: "-0.01em",
  });
  content += svgText(32, 54, subtitle, {
    size: 12.5,
    fill: COLORS.subtitle,
    anchor: "start",
    weight: 400,
  });

  if (legendType === "bar") {
    content += renderLegendBar(width - 32, 36);
  } else if (legendType === "line") {
    content += renderLegendLine(width - 32, 36);
  }

  // Subtle header divider
  content += svgLine(32, 72, width - 32, 72, { stroke: COLORS.divider, width: 1 });

  // Main chart body
  content += body;

  // Footer
  const footerLineY = height - 34;
  content += svgLine(32, footerLineY, width - 32, footerLineY, {
    stroke: COLORS.divider,
    width: 1,
  });
  if (footerLeft) {
    content += svgText(32, height - 17, footerLeft, {
      size: 10.5,
      fill: COLORS.tick,
      anchor: "start",
      weight: 400,
    });
  }
  if (footerRight) {
    content += svgText(width - 32, height - 17, footerRight, {
      size: 10.5,
      fill: COLORS.muted,
      anchor: "end",
      weight: 400,
      tabular: true,
    });
  }

  return (
    `<?xml version="1.0" encoding="UTF-8"?>\n` +
    `<svg xmlns="http://www.w3.org/2000/svg" width="${width}" height="${height}"` +
    ` viewBox="0 0 ${width} ${height}" role="img" aria-label="${escapeXml(title)}">\n` +
    content +
    `\n</svg>\n`
  );
}

function renderLegendBar(rightX, cy) {
  const pillW = 252;
  const pillH = 28;
  const x = rightX - pillW;
  const y = cy - pillH / 2;
  let out = svgRect(x, y, pillW, pillH, COLORS.panelBg, {
    rx: 8,
    stroke: COLORS.cardBorder,
    strokeWidth: 1,
  });
  // bnio swatch
  out += svgRect(x + 12, cy - 5.5, 14, 11, "url(#bnio-bar-grad)", { rx: 3 });
  out += svgText(x + 32, cy + 0.4, "bnio (io_uring)", {
    size: 11,
    fill: COLORS.title,
    anchor: "start",
    weight: 600,
  });
  // asio swatch
  out += svgRect(x + 148, cy - 5.5, 14, 11, "url(#asio-bar-grad)", { rx: 3 });
  out += svgText(x + 168, cy + 0.4, "asio (epoll)", {
    size: 11,
    fill: COLORS.title,
    anchor: "start",
    weight: 600,
  });
  return out;
}

function renderLegendLine(rightX, cy) {
  const pillW = 266;
  const pillH = 28;
  const x = rightX - pillW;
  const y = cy - pillH / 2;
  let out = svgRect(x, y, pillW, pillH, COLORS.panelBg, {
    rx: 8,
    stroke: COLORS.cardBorder,
    strokeWidth: 1,
  });
  // bnio line + dot
  out += svgLine(x + 12, cy, x + 30, cy, { stroke: COLORS.bnio, width: 2.5 });
  out += svgCircle(x + 21, cy, 3.6, "#FFFFFF", COLORS.bnio, 2.2);
  out += svgText(x + 36, cy + 0.4, "bnio (io_uring)", {
    size: 11,
    fill: COLORS.title,
    anchor: "start",
    weight: 600,
  });
  // asio line + dot
  out += svgLine(x + 156, cy, x + 174, cy, { stroke: COLORS.asioLine, width: 2.5 });
  out += svgCircle(x + 165, cy, 3.6, "#FFFFFF", COLORS.asioLine, 2.2);
  out += svgText(x + 180, cy + 0.4, "asio (epoll)", {
    size: 11,
    fill: COLORS.title,
    anchor: "start",
    weight: 600,
  });
  return out;
}

// ---------------------------------------------------------------------------
// Diverging Heatmap Color Ramp (Centered at 1.00×)
// ---------------------------------------------------------------------------
function lerp(a, b, t) {
  return a + (b - a) * t;
}

function lerpRgb(c1, c2, t) {
  const k = Math.max(0, Math.min(1, t));
  return [
    Math.round(lerp(c1[0], c2[0], k)),
    Math.round(lerp(c1[1], c2[1], k)),
    Math.round(lerp(c1[2], c2[2], k)),
  ];
}

function rgbStr(rgb) {
  return `rgb(${rgb[0]},${rgb[1]},${rgb[2]})`;
}

function relativeLuminance(rgb) {
  const [r, g, b] = rgb.map((c) => {
    const s = c / 255;
    return s <= 0.03928 ? s / 12.92 : ((s + 0.055) / 1.055) ** 2.4;
  });
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

const HEAT_STOPS_POS = [
  [248, 250, 252], // #F8FAFC (1.00x)
  [209, 250, 229], // #D1FAE5
  [52, 211, 153],  // #34D399
  [5, 150, 105],   // #059669
];

const HEAT_STOPS_NEG = [
  [248, 250, 252], // #F8FAFC (1.00x)
  [254, 243, 199], // #FEF3C7
  [253, 186, 116], // #FDBA74
  [234, 88, 12],   // #EA580C
];

function sampleRamp(stops, t) {
  const k = Math.max(0, Math.min(1, t));
  const scaled = k * (stops.length - 1);
  const idx = Math.min(stops.length - 2, Math.floor(scaled));
  const localT = scaled - idx;
  return lerpRgb(stops[idx], stops[idx + 1], localT);
}

function heatTileColors(ratio, maxLogSpan) {
  const r = Math.max(0.1, safeNum(ratio, 1));
  const logVal = Math.log2(r);
  const norm = Math.max(-1, Math.min(1, logVal / maxLogSpan));
  const rgb =
    norm >= 0
      ? sampleRamp(HEAT_STOPS_POS, norm)
      : sampleRamp(HEAT_STOPS_NEG, -norm);
  const lum = relativeLuminance(rgb);
  const isDark = lum < 0.36;
  const borderRgb = lerpRgb(rgb, isDark ? [6, 78, 59] : [148, 163, 184], 0.28);
  return {
    fill: rgbStr(rgb),
    border: rgbStr(borderRgb),
    textMain: isDark ? "#FFFFFF" : COLORS.title,
    textSub: isDark ? "#ECFDF5" : COLORS.subtitle,
  };
}

function heatScaleSpan(ratios) {
  const logs = ratios
    .map((r) => Math.abs(Math.log2(Math.max(0.1, safeNum(r, 1)))))
    .filter(Number.isFinite);
  const peak = logs.length > 0 ? Math.max(...logs) : 0.45;
  return Math.max(0.38, Math.min(1.8, peak * 1.08));
}

function heatGradientDef(id) {
  return (
    `<linearGradient id="${id}" x1="0" y1="0" x2="1" y2="0">` +
    `<stop offset="0%" stop-color="${rgbStr(HEAT_STOPS_NEG[3])}"/>` +
    `<stop offset="17%" stop-color="${rgbStr(HEAT_STOPS_NEG[2])}"/>` +
    `<stop offset="35%" stop-color="${rgbStr(HEAT_STOPS_NEG[1])}"/>` +
    `<stop offset="50%" stop-color="${rgbStr(HEAT_STOPS_POS[0])}"/>` +
    `<stop offset="65%" stop-color="${rgbStr(HEAT_STOPS_POS[1])}"/>` +
    `<stop offset="83%" stop-color="${rgbStr(HEAT_STOPS_POS[2])}"/>` +
    `<stop offset="100%" stop-color="${rgbStr(HEAT_STOPS_POS[3])}"/>` +
    `</linearGradient>`
  );
}

// ---------------------------------------------------------------------------
// Reusable Panel Renderers
// ---------------------------------------------------------------------------

/**
 * Renders a grouped bar panel inside [box.x, box.y, box.w, box.h].
 */
function renderGroupedBarPanel({
  box,
  panelTitle = "",
  panelSubtitle = "",
  yUnit = "req/s",
  xLabel = "",
  categories,
  bnioValues,
  asioValues,
  ratios,
  showCardFrame = false,
  formatVal = fmtCompact,
  axisDivisions = 4,
}) {
  let out = "";
  const padL = 62;
  const padR = 16;
  const headerH = panelTitle ? (panelSubtitle ? 58 : 42) : 24;
  const padB = xLabel ? 50 : 30;

  if (showCardFrame) {
    out += svgRect(box.x, box.y, box.w, box.h, "#FFFFFF", {
      rx: 10,
      stroke: COLORS.panelBorder,
      strokeWidth: 1,
    });
  }

  if (panelTitle) {
    out += svgText(box.x + (showCardFrame ? 16 : 0), box.y + 18, panelTitle, {
      size: 13.5,
      fill: COLORS.title,
      anchor: "start",
      weight: 600,
    });
    if (panelSubtitle) {
      out += svgText(box.x + (showCardFrame ? 16 : 0), box.y + 35, panelSubtitle, {
        size: 11,
        fill: COLORS.tick,
        anchor: "start",
      });
    }
  }

  const x0 = box.x + padL;
  const x1 = box.x + box.w - padR;
  const y0 = box.y + headerH + 20;
  const y1 = box.y + box.h - padB;
  const plotW = Math.max(40, x1 - x0);
  const plotH = Math.max(40, y1 - y0);

  // Unit caption above Y axis
  out += svgText(x0 - 8, y0 - 14, yUnit, {
    size: 10.5,
    fill: COLORS.tick,
    anchor: "end",
    weight: 500,
  });

  const scale = niceAxisScale([...bnioValues, ...asioValues], {
    divisions: axisDivisions,
    headroom: 1.24,
  });

  // Gridlines & Y ticks
  for (let i = 0; i < scale.ticks.length; i += 1) {
    const tick = scale.ticks[i];
    const frac = tick / scale.max;
    const y = y1 - frac * plotH;
    if (i === 0) {
      out += svgLine(x0, y, x1, y, { stroke: COLORS.axis, width: 1.2 });
    } else {
      out += svgLine(x0, y, x1, y, { stroke: COLORS.grid, width: 1, dash: "3,3" });
    }
    out += svgText(x0 - 10, y, fmtAxis(tick), {
      size: 11,
      fill: COLORS.tick,
      anchor: "end",
      tabular: true,
    });
  }

  // Bars
  const nCats = Math.max(1, categories.length);
  const slot = plotW / nCats;
  const barGap = Math.max(5, Math.min(10, slot * 0.08));
  const barW = Math.max(14, Math.min(44, (slot * 0.66 - barGap) / 2));
  const valFontSize = slot < 88 ? 9.2 : 10;

  for (let i = 0; i < categories.length; i += 1) {
    const cx = x0 + slot * (i + 0.5);
    const bVal = safeNum(bnioValues[i], 0);
    const aVal = safeNum(asioValues[i], 0);
    const ratio = ratios ? safeNum(ratios[i], safeRatio(bVal, aVal)) : safeRatio(bVal, aVal);

    const bH = bVal > 0 ? Math.max(3, (bVal / scale.max) * plotH) : 0;
    const aH = aVal > 0 ? Math.max(3, (aVal / scale.max) * plotH) : 0;
    const bY = y1 - bH;
    const aY = y1 - aH;

    const bX = cx - barGap / 2 - barW;
    const aX = cx + barGap / 2;

    out += svgTopRoundedBar(bX, bY, barW, bH, "url(#bnio-bar-grad)", 4);
    out += svgTopRoundedBar(aX, aY, barW, aH, "url(#asio-bar-grad)", 4);

    // Direct value labels above each bar
    const bLabelX = bX + barW / 2 - (slot < 88 ? 2 : 0);
    const aLabelX = aX + barW / 2 + (slot < 88 ? 2 : 0);
    out += svgText(bLabelX, bY - 8, formatVal(bVal), {
      size: valFontSize,
      fill: COLORS.bnioGradBot,
      weight: 600,
      tabular: true,
    });
    out += svgText(aLabelX, aY - 8, formatVal(aVal), {
      size: valFontSize,
      fill: COLORS.asioGradBot,
      weight: 600,
      tabular: true,
    });

    // Ratio pill centered above the taller bar's value label
    const pillY = Math.max(y0 - 4, Math.min(bY, aY) - 29);
    out += svgRatioPill(cx, pillY, ratio, { fontSize: 10, height: 19 });

    // X category label
    out += svgText(cx, y1 + 17, categories[i], {
      size: 11.5,
      fill: COLORS.label,
      weight: 500,
    });
  }

  if (xLabel) {
    out += svgText((x0 + x1) / 2, y1 + 38, xLabel, {
      size: 11.5,
      fill: COLORS.subtitle,
      weight: 500,
    });
  }

  return out;
}

/**
 * Renders a single line-chart facet inside [box.x, box.y, box.w, box.h].
 */
function renderLineFacet({
  box,
  panelTitle,
  badgeRatio = null,
  badgePrefix = "",
  xLabels,
  xLabel = "",
  yUnit = "req/s",
  bnioValues,
  asioValues,
  axisDivisions = 4,
}) {
  let out = "";

  // Subtle card frame per facet
  out += svgRect(box.x, box.y, box.w, box.h, "#FFFFFF", {
    rx: 10,
    stroke: COLORS.panelBorder,
    strokeWidth: 1,
  });
  // Soft header strip
  out += svgRect(box.x + 1, box.y + 1, box.w - 2, 32, COLORS.panelBg, { rx: 9 });
  // Square off bottom of header strip
  out += svgRect(box.x + 1, box.y + 22, box.w - 2, 11, COLORS.panelBg);
  out += svgLine(box.x, box.y + 33, box.x + box.w, box.y + 33, {
    stroke: COLORS.panelBorder,
    width: 1,
  });

  // Panel title & optional summary ratio pill
  out += svgText(box.x + 14, box.y + 17.5, panelTitle, {
    size: 12.5,
    fill: COLORS.title,
    anchor: "start",
    weight: 600,
  });

  if (badgeRatio != null && Number.isFinite(badgeRatio)) {
    out += svgRatioPill(box.x + box.w - 12, box.y + 17, badgeRatio, {
      prefix: badgePrefix,
      fontSize: 9.8,
      height: 19,
      anchor: "end",
    });
  }

  const padL = 56;
  const padR = 20;
  const y0 = box.y + 52;
  const y1 = box.y + box.h - (xLabel ? 44 : 28);
  const x0 = box.x + padL;
  const x1 = box.x + box.w - padR;
  const plotW = Math.max(40, x1 - x0);
  const plotH = Math.max(40, y1 - y0);

  out += svgText(x0 - 8, y0 - 11, yUnit, {
    size: 9.8,
    fill: COLORS.muted,
    anchor: "end",
    weight: 500,
  });

  const scale = niceAxisScale([...bnioValues, ...asioValues], {
    divisions: axisDivisions,
    headroom: 1.12,
  });

  for (let i = 0; i < scale.ticks.length; i += 1) {
    const tick = scale.ticks[i];
    const y = y1 - (tick / scale.max) * plotH;
    if (i === 0) {
      out += svgLine(x0, y, x1, y, { stroke: COLORS.axis, width: 1.2 });
    } else {
      out += svgLine(x0, y, x1, y, { stroke: COLORS.grid, width: 1, dash: "3,3" });
    }
    out += svgText(x0 - 8, y, fmtAxis(tick), {
      size: 10.5,
      fill: COLORS.tick,
      anchor: "end",
      tabular: true,
    });
  }

  // X ticks & subtle vertical guides
  const count = xLabels.length;
  const xPos = (idx) =>
    count <= 1 ? (x0 + x1) / 2 : x0 + (plotW * idx) / (count - 1);

  for (let i = 0; i < count; i += 1) {
    const x = xPos(i);
    out += svgLine(x, y1, x, y1 + 4, { stroke: COLORS.axis, width: 1 });
    out += svgText(x, y1 + 16, xLabels[i], {
      size: 10.8,
      fill: COLORS.label,
      weight: 500,
      tabular: true,
    });
  }

  if (xLabel) {
    out += svgText((x0 + x1) / 2, y1 + 33, xLabel, {
      size: 10.8,
      fill: COLORS.tick,
      weight: 500,
    });
  }

  const buildSeries = (vals) => {
    const pts = vals.map((v, idx) => ({
      x: xPos(idx),
      y: y1 - (safeNum(v, 0) / scale.max) * plotH,
    }));
    const lineD = pts
      .map((p, idx) => `${idx === 0 ? "M" : "L"} ${coord(p.x)} ${coord(p.y)}`)
      .join(" ");
    const areaD =
      pts.length > 0
        ? `${lineD} L ${coord(pts[pts.length - 1].x)} ${coord(y1)} L ${coord(pts[0].x)} ${coord(y1)} Z`
        : "";
    return { pts, lineD, areaD };
  };

  const asioSeries = buildSeries(asioValues);
  const bnioSeries = buildSeries(bnioValues);

  // Soft translucent area fills
  if (asioSeries.areaD) {
    out += `<path d="${asioSeries.areaD}" fill="url(#asio-area-grad)"/>`;
  }
  if (bnioSeries.areaD) {
    out += `<path d="${bnioSeries.areaD}" fill="url(#bnio-area-grad)"/>`;
  }

  // Lines (draw asio first, bnio on top)
  if (asioSeries.lineD) {
    out +=
      `<path d="${asioSeries.lineD}" fill="none" stroke="${COLORS.asioLine}"` +
      ` stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/>`;
  }
  if (bnioSeries.lineD) {
    out +=
      `<path d="${bnioSeries.lineD}" fill="none" stroke="${COLORS.bnio}"` +
      ` stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/>`;
  }

  // White-ringed markers
  for (const pt of asioSeries.pts) {
    out += svgCircle(pt.x, pt.y, 4, "#FFFFFF", COLORS.asioLine, 2.2);
  }
  for (const pt of bnioSeries.pts) {
    out += svgCircle(pt.x, pt.y, 4.2, "#FFFFFF", COLORS.bnio, 2.4);
  }

  return out;
}

/**
 * Renders a ratio heatmap (either standalone or embedded in a 2-panel card).
 */
function renderHeatmapBlock({
  box,
  panelTitle = "",
  panelSubtitle = "",
  rowLabels,
  colLabels,
  xLabel,
  yLabel,
  cells, // 2D array [row][col] => { ratio, subtext? }
  gradientId = "heat-grad",
  showCardFrame = false,
}) {
  let out = "";
  const allRatios = [];
  for (const row of cells) {
    for (const cell of row) {
      allRatios.push(cell.ratio);
    }
  }
  const span = heatScaleSpan(allRatios);

  if (showCardFrame) {
    out += svgRect(box.x, box.y, box.w, box.h, "#FFFFFF", {
      rx: 10,
      stroke: COLORS.panelBorder,
      strokeWidth: 1,
    });
  }

  const headerOffset = panelTitle ? (panelSubtitle ? 54 : 38) : 14;
  if (panelTitle) {
    out += svgText(box.x + (showCardFrame ? 16 : 0), box.y + 18, panelTitle, {
      size: 13.5,
      fill: COLORS.title,
      anchor: "start",
      weight: 600,
    });
    if (panelSubtitle) {
      out += svgText(box.x + (showCardFrame ? 16 : 0), box.y + 35, panelSubtitle, {
        size: 11,
        fill: COLORS.tick,
        anchor: "start",
      });
    }
  }

  const padL = showCardFrame ? 74 : 96;
  const padR = showCardFrame ? 18 : 24;
  const legendH = 54;
  const colHeaderH = 30;
  const x0 = box.x + padL;
  const x1 = box.x + box.w - padR;
  const y0 = box.y + headerOffset + colHeaderH;
  const y1 = box.y + box.h - legendH;

  const nRows = Math.max(1, rowLabels.length);
  const nCols = Math.max(1, colLabels.length);
  const gap = 6;
  const cellW = (x1 - x0 - gap * (nCols - 1)) / nCols;
  const cellH = (y1 - y0 - gap * (nRows - 1)) / nRows;

  // Column axis label & tick headers at top of grid
  out += svgText((x0 + x1) / 2, y0 - 24, xLabel, {
    size: 11,
    fill: COLORS.tick,
    weight: 500,
  });
  for (let c = 0; c < nCols; c += 1) {
    const cx = x0 + c * (cellW + gap) + cellW / 2;
    out += svgText(cx, y0 - 9, colLabels[c], {
      size: 11.5,
      fill: COLORS.label,
      weight: 600,
      tabular: true,
    });
  }

  // Row axis label (rotated vertical on left)
  const yAxisLabelX = box.x + (showCardFrame ? 16 : 22);
  const yAxisLabelY = (y0 + y1) / 2;
  out +=
    `<text x="${coord(yAxisLabelX)}" y="${coord(yAxisLabelY)}"` +
    ` text-anchor="middle" dominant-baseline="middle"` +
    ` transform="rotate(-90 ${coord(yAxisLabelX)} ${coord(yAxisLabelY)})"` +
    ` font-family="${escapeXml(FONT)}" font-size="11" font-weight="500"` +
    ` fill="${COLORS.tick}">${escapeXml(yLabel)}</text>`;

  // Cells
  const showSub = cellH >= 44;
  const mainFontSize = cellW >= 120 ? 15 : cellW >= 85 ? 13.5 : 12;
  const subFontSize = cellW >= 120 ? 10.2 : 9.2;

  for (let r = 0; r < nRows; r += 1) {
    const cy = y0 + r * (cellH + gap) + cellH / 2;
    out += svgText(x0 - 10, cy, rowLabels[r], {
      size: 11.5,
      fill: COLORS.label,
      anchor: "end",
      weight: 600,
      tabular: true,
    });

    for (let c = 0; c < nCols; c += 1) {
      const cell = cells[r][c];
      const tx = x0 + c * (cellW + gap);
      const ty = y0 + r * (cellH + gap);
      const palette = heatTileColors(cell.ratio, span);

      out += svgRect(tx, ty, cellW, cellH, palette.fill, {
        rx: 6,
        stroke: palette.border,
        strokeWidth: 1,
      });

      const hasSub = showSub && cell.subtext;
      out += svgText(
        tx + cellW / 2,
        ty + cellH / 2 + (hasSub ? -8 : 0),
        fmtRatio(cell.ratio),
        {
          size: mainFontSize,
          fill: palette.textMain,
          weight: 700,
          tabular: true,
        }
      );
      if (hasSub) {
        out += svgText(tx + cellW / 2, ty + cellH / 2 + 10, cell.subtext, {
          size: subFontSize,
          fill: palette.textSub,
          weight: 500,
          tabular: true,
        });
      }
    }
  }

  // Horizontal Colorbar Legend at bottom
  const availW = x1 - x0;
  const compactLegend = availW < 420;
  const barW = compactLegend
    ? Math.min(300, Math.max(220, availW * 0.88))
    : Math.min(420, Math.max(320, availW * 0.65));
  const barH = 10;
  const barX = (x0 + x1 - barW) / 2;
  const barY = y1 + 18;
  const lowBound = 2 ** -span;
  const highBound = 2 ** span;

  out += svgRect(barX, barY, barW, barH, `url(#${gradientId})`, {
    rx: 5,
    stroke: COLORS.cardBorder,
    strokeWidth: 0.8,
  });
  // Center 1.00× tick marker
  out += svgLine(barX + barW / 2, barY - 2, barX + barW / 2, barY + barH + 2, {
    stroke: COLORS.label,
    width: 1.2,
  });

  const leftLbl = compactLegend
    ? `${fmtRatio(lowBound)} asio`
    : `${fmtRatio(lowBound)} (asio faster)`;
  const midLbl = compactLegend ? "1.00×" : "1.00× parity";
  const rightLbl = compactLegend
    ? `${fmtRatio(highBound)} bnio`
    : `${fmtRatio(highBound)} (bnio faster)`;

  out += svgText(barX, barY + barH + 14, leftLbl, {
    size: 10,
    fill: COLORS.tick,
    anchor: "start",
    tabular: true,
  });
  out += svgText(barX + barW / 2, barY + barH + 14, midLbl, {
    size: 10,
    fill: COLORS.label,
    anchor: "middle",
    weight: 600,
    tabular: true,
  });
  out += svgText(barX + barW, barY + barH + 14, rightLbl, {
    size: 10,
    fill: COLORS.tick,
    anchor: "end",
    tabular: true,
  });

  return { svg: out, def: heatGradientDef(gradientId) };
}

// ---------------------------------------------------------------------------
// Data Lookup Helpers
// ---------------------------------------------------------------------------
function findRow(rows, predicate) {
  if (!Array.isArray(rows)) return null;
  return rows.find(predicate) || null;
}

function geoMean(values) {
  const pos = values.map((v) => safeNum(v, 0)).filter((v) => v > 0);
  if (pos.length === 0) return 1;
  const sumLog = pos.reduce((acc, v) => acc + Math.log(v), 0);
  return Math.exp(sumLog / pos.length);
}

// ---------------------------------------------------------------------------
// Chart Builders (All 14 SVGs across 6 Benchmark Suites)
// ---------------------------------------------------------------------------
function makeFooter(meta) {
  const bnioVer = (meta && meta.bnio_version) || "v0.7.0";
  const asioVer = formatAsioVersion(meta && meta.asio_tag);
  const iters = (meta && meta.iterations) || 3;
  const datePart = meta && meta.date ? ` · ${meta.date}` : "";
  return {
    footerLeft: `bnio ${bnioVer} (io_uring) vs standalone Asio ${asioVer} (epoll) · Higher is better`,
    footerRight: `${iters}-iteration mean${datePart}`,
  };
}

function writeChart(outDir, filename, svg) {
  const dest = path.join(outDir, filename);
  fs.writeFileSync(dest, svg, "utf8");
  return dest;
}

// --- Part A: TCP Echo (5 charts) -------------------------------------------
function generateTcpEchoCharts(summary, outDir) {
  const suite = summary.tcp_echo;
  if (!suite || !Array.isArray(suite.rows) || suite.rows.length === 0) {
    console.warn("Skipping Part A (tcp_echo): missing data");
    return [];
  }

  const generated = [];
  const footer = makeFooter(summary.metadata);
  const rows = suite.rows;
  const ratios = suite.ratios || [];

  const getRow = (server, workers, connections, messageSize) =>
    findRow(
      rows,
      (r) =>
        r.server === server &&
        r.workers === workers &&
        r.connections === connections &&
        r.message_size === messageSize
    );

  const getRatio = (workers, connections, messageSize) => {
    const entry = findRow(
      ratios,
      (r) =>
        r.workers === workers &&
        r.connections === connections &&
        r.message_size === messageSize
    );
    if (entry && Number.isFinite(Number(entry.ratio))) return Number(entry.ratio);
    const b = getRow("bnio", workers, connections, messageSize);
    const a = getRow("asio", workers, connections, messageSize);
    return safeRatio(b && b.rate, a && a.rate);
  };

  const allSizes = uniqueSorted(
    rows.map((r) => r.message_size),
    [64, 1024, 4096, 65536]
  );
  const allWorkers = uniqueSorted(
    rows.map((r) => r.workers),
    [1, 2, 4, 8]
  );
  const allConns = uniqueSorted(
    rows.map((r) => r.connections),
    [64, 256, 1024]
  );

  const refWorkers = allWorkers.includes(4) ? 4 : allWorkers[allWorkers.length - 1];
  const refConns = allConns.includes(256) ? 256 : allConns[Math.floor(allConns.length / 2)];

  // 1. overview_bars.svg (2-panel split: small/medium payloads vs 64 KB)
  {
    const width = 980;
    const height = 500;
    const smallSizes = allSizes.filter((s) => s < 65536);
    const largeSizes = allSizes.filter((s) => s >= 65536);

    let body = "";
    if (smallSizes.length > 0 && largeSizes.length > 0) {
      const leftBox = { x: 32, y: 88, w: 620, h: 364 };
      const rightBox = { x: 672, y: 88, w: 276, h: 364 };

      body += renderGroupedBarPanel({
        box: leftBox,
        panelTitle: "Small & Medium Payloads (64 B – 4 KB)",
        panelSubtitle: `workers=${refWorkers}, connections=${refConns} · request rate`,
        yUnit: "req/s",
        xLabel: "Message size",
        categories: smallSizes.map(fmtBytes),
        bnioValues: smallSizes.map((s) => safeNum(getRow("bnio", refWorkers, refConns, s)?.rate)),
        asioValues: smallSizes.map((s) => safeNum(getRow("asio", refWorkers, refConns, s)?.rate)),
        ratios: smallSizes.map((s) => getRatio(refWorkers, refConns, s)),
        showCardFrame: true,
      });

      body += renderGroupedBarPanel({
        box: rightBox,
        panelTitle: "Large Payload (64 KB)",
        panelSubtitle: "Independent Y scale",
        yUnit: "req/s",
        xLabel: "Message size",
        categories: largeSizes.map(fmtBytes),
        bnioValues: largeSizes.map((s) => safeNum(getRow("bnio", refWorkers, refConns, s)?.rate)),
        asioValues: largeSizes.map((s) => safeNum(getRow("asio", refWorkers, refConns, s)?.rate)),
        ratios: largeSizes.map((s) => getRatio(refWorkers, refConns, s)),
        showCardFrame: true,
      });
    } else {
      body += renderGroupedBarPanel({
        box: { x: 32, y: 88, w: width - 64, h: 364 },
        yUnit: "req/s",
        xLabel: "Message size",
        categories: allSizes.map(fmtBytes),
        bnioValues: allSizes.map((s) => safeNum(getRow("bnio", refWorkers, refConns, s)?.rate)),
        asioValues: allSizes.map((s) => safeNum(getRow("asio", refWorkers, refConns, s)?.rate)),
        ratios: allSizes.map((s) => getRatio(refWorkers, refConns, s)),
      });
    }

    const svg = svgCardDocument({
      width,
      height,
      title: "Part A · TCP Echo Throughput Overview",
      subtitle: `Loopback ping-pong echo at workers=${refWorkers}, connections=${refConns} · independent scale for 64 KB`,
      legendType: "bar",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "overview_bars.svg", svg));
  }

  // 2. throughput_vs_connections.svg (2x2 faceted line chart, workers=4)
  {
    const width = 980;
    const height = 650;
    const gapX = 22;
    const gapY = 20;
    const panelW = (width - 64 - gapX) / 2;
    const panelH = 250;
    const startY = 88;

    let body = "";
    allSizes.slice(0, 4).forEach((size, idx) => {
      const col = idx % 2;
      const row = Math.floor(idx / 2);
      const box = {
        x: 32 + col * (panelW + gapX),
        y: startY + row * (panelH + gapY),
        w: panelW,
        h: panelH,
      };
      const bVals = allConns.map((c) => safeNum(getRow("bnio", refWorkers, c, size)?.rate));
      const aVals = allConns.map((c) => safeNum(getRow("asio", refWorkers, c, size)?.rate));
      const facetRatios = allConns.map((c) => getRatio(refWorkers, c, size));

      body += renderLineFacet({
        box,
        panelTitle: `Payload ${fmtBytes(size)}`,
        badgeRatio: geoMean(facetRatios),
        badgePrefix: "avg ",
        xLabels: allConns.map((c) => c.toLocaleString("en-US")),
        xLabel: "Concurrent connections",
        yUnit: "req/s",
        bnioValues: bVals,
        asioValues: aVals,
      });
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part A · TCP Echo Scaling vs Concurrent Connections",
      subtitle: `Fixed workers=${refWorkers}, faceted by payload size · badge shows geometric mean bnio/asio ratio`,
      legendType: "line",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "throughput_vs_connections.svg", svg));
  }

  // 3. throughput_vs_workers.svg (2x2 faceted line chart, connections=256)
  {
    const width = 980;
    const height = 650;
    const gapX = 22;
    const gapY = 20;
    const panelW = (width - 64 - gapX) / 2;
    const panelH = 250;
    const startY = 88;

    let body = "";
    allSizes.slice(0, 4).forEach((size, idx) => {
      const col = idx % 2;
      const row = Math.floor(idx / 2);
      const box = {
        x: 32 + col * (panelW + gapX),
        y: startY + row * (panelH + gapY),
        w: panelW,
        h: panelH,
      };
      const bVals = allWorkers.map((w) => safeNum(getRow("bnio", w, refConns, size)?.rate));
      const aVals = allWorkers.map((w) => safeNum(getRow("asio", w, refConns, size)?.rate));
      const refRatio = getRatio(refWorkers, refConns, size);

      body += renderLineFacet({
        box,
        panelTitle: `Payload ${fmtBytes(size)}`,
        badgeRatio: refRatio,
        badgePrefix: `${refWorkers}w: `,
        xLabels: allWorkers.map(String),
        xLabel: "Worker threads",
        yUnit: "req/s",
        bnioValues: bVals,
        asioValues: aVals,
      });
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part A · TCP Echo Scaling vs Worker Threads",
      subtitle: `Fixed connections=${refConns}, faceted by payload size · badge shows ratio at ${refWorkers} workers`,
      legendType: "line",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "throughput_vs_workers.svg", svg));
  }

  // 4. heatmap_ratio.svg (workers=4, message_size x connections)
  {
    const width = 880;
    const height = 510;
    const cells = allSizes.map((size) =>
      allConns.map((c) => {
        const b = getRow("bnio", refWorkers, c, size);
        const a = getRow("asio", refWorkers, c, size);
        const r = getRatio(refWorkers, c, size);
        return {
          ratio: r,
          subtext: b && a ? `${fmtCompact(b.rate)} vs ${fmtCompact(a.rate)}` : "",
        };
      })
    );
    const hm = renderHeatmapBlock({
      box: { x: 32, y: 84, w: width - 64, h: height - 126 },
      rowLabels: allSizes.map(fmtBytes),
      colLabels: allConns.map((c) => c.toLocaleString("en-US")),
      xLabel: "Concurrent connections",
      yLabel: "Message size",
      cells,
      gradientId: "heat-tcp-conn",
    });

    const svg = svgCardDocument({
      width,
      height,
      title: `Part A · TCP Echo Throughput Ratio (workers=${refWorkers})`,
      subtitle: "bnio / asio request rate ratio · cell subtitle shows bnio vs asio req/s",
      legendType: "none",
      extraDefs: hm.def,
      ...footer,
      body: hm.svg,
    });
    generated.push(writeChart(outDir, "heatmap_ratio.svg", svg));
  }

  // 5. worker_scaling_heatmap.svg (connections=256, message_size x workers)
  {
    const width = 880;
    const height = 510;
    const cells = allSizes.map((size) =>
      allWorkers.map((w) => {
        const b = getRow("bnio", w, refConns, size);
        const a = getRow("asio", w, refConns, size);
        const r = getRatio(w, refConns, size);
        return {
          ratio: r,
          subtext: b && a ? `${fmtCompact(b.rate)} vs ${fmtCompact(a.rate)}` : "",
        };
      })
    );
    const hm = renderHeatmapBlock({
      box: { x: 32, y: 84, w: width - 64, h: height - 126 },
      rowLabels: allSizes.map(fmtBytes),
      colLabels: allWorkers.map((w) => `${w}w`),
      xLabel: "Worker threads",
      yLabel: "Message size",
      cells,
      gradientId: "heat-tcp-workers",
    });

    const svg = svgCardDocument({
      width,
      height,
      title: `Part A · TCP Echo Worker-Scaling Ratio (connections=${refConns})`,
      subtitle: "bnio / asio request rate ratio across worker counts · cell subtitle shows bnio vs asio req/s",
      legendType: "none",
      extraDefs: hm.def,
      ...footer,
      body: hm.svg,
    });
    generated.push(writeChart(outDir, "worker_scaling_heatmap.svg", svg));
  }

  return generated;
}

// --- Part B: Timer Churn (3 charts) ----------------------------------------
function generateTimerChurnCharts(summary, outDir) {
  const suite = summary.timer_churn;
  if (!suite || !Array.isArray(suite.rows) || suite.rows.length === 0) {
    console.warn("Skipping Part B (timer_churn): missing data");
    return [];
  }

  const generated = [];
  const footer = makeFooter(summary.metadata);
  const rows = suite.rows;
  const ratios = suite.ratios || [];

  const getRow = (server, timers, rounds) =>
    findRow(rows, (r) => r.server === server && r.timers === timers && r.rounds === rounds);
  const getRatioEntry = (timers, rounds) =>
    findRow(ratios, (r) => r.timers === timers && r.rounds === rounds);

  const allTimers = uniqueSorted(
    rows.map((r) => r.timers),
    [256, 1024, 4096, 16384]
  );
  const allRounds = uniqueSorted(
    rows.map((r) => r.rounds),
    [100, 500, 1000]
  );
  const refRounds = allRounds.includes(500) ? 500 : allRounds[Math.floor(allRounds.length / 2)];

  // 6. timer_lifecycle_overview.svg
  {
    const width = 960;
    const height = 490;
    const bVals = allTimers.map((t) => safeNum(getRow("bnio", t, refRounds)?.lifecycle_rate));
    const aVals = allTimers.map((t) => safeNum(getRow("asio", t, refRounds)?.lifecycle_rate));
    const rVals = allTimers.map((t, i) => {
      const entry = getRatioEntry(t, refRounds);
      return entry && Number.isFinite(Number(entry.lifecycle_ratio))
        ? Number(entry.lifecycle_ratio)
        : safeRatio(bVals[i], aVals[i]);
    });

    const body = renderGroupedBarPanel({
      box: { x: 32, y: 88, w: width - 64, h: 356 },
      yUnit: "ops/s",
      xLabel: "Live concurrent timers",
      categories: allTimers.map((t) => t.toLocaleString("en-US")),
      bnioValues: bVals,
      asioValues: aVals,
      ratios: rVals,
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part B · Timer Churn Lifecycle Throughput Overview",
      subtitle: `Create, reset, cancel & destroy cycle throughput at rounds=${refRounds}`,
      legendType: "bar",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "timer_lifecycle_overview.svg", svg));
  }

  // 7. timer_lifecycle_vs_timers.svg (1x3 faceted line chart by rounds)
  {
    const width = 980;
    const height = 450;
    const facets = allRounds.slice(0, 3);
    const gapX = 18;
    const panelW = (width - 64 - gapX * (facets.length - 1)) / Math.max(1, facets.length);
    const panelH = 310;
    const startY = 88;

    let body = "";
    facets.forEach((round, idx) => {
      const box = {
        x: 32 + idx * (panelW + gapX),
        y: startY,
        w: panelW,
        h: panelH,
      };
      const bVals = allTimers.map((t) => safeNum(getRow("bnio", t, round)?.lifecycle_rate));
      const aVals = allTimers.map((t) => safeNum(getRow("asio", t, round)?.lifecycle_rate));
      const facetRatios = allTimers.map((t, i) => {
        const entry = getRatioEntry(t, round);
        return entry && Number.isFinite(Number(entry.lifecycle_ratio))
          ? Number(entry.lifecycle_ratio)
          : safeRatio(bVals[i], aVals[i]);
      });

      body += renderLineFacet({
        box,
        panelTitle: `rounds = ${round.toLocaleString("en-US")}`,
        badgeRatio: geoMean(facetRatios),
        badgePrefix: "avg ",
        xLabels: allTimers.map(fmtCount),
        xLabel: "Live timers",
        yUnit: "ops/s",
        bnioValues: bVals,
        asioValues: aVals,
      });
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part B · Timer Lifecycle Throughput Scaling",
      subtitle: "Lifecycle operations/sec across live timer counts, faceted by update rounds",
      legendType: "line",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "timer_lifecycle_vs_timers.svg", svg));
  }

  // 8. timer_lifecycle_heatmap.svg (rounds x timers, lifecycle ratio + waits ratio subtitle)
  {
    const width = 880;
    const height = 460;
    const cells = allRounds.map((round) =>
      allTimers.map((t) => {
        const b = getRow("bnio", t, round);
        const a = getRow("asio", t, round);
        const entry = getRatioEntry(t, round);
        const lifeRatio =
          entry && Number.isFinite(Number(entry.lifecycle_ratio))
            ? Number(entry.lifecycle_ratio)
            : safeRatio(b?.lifecycle_rate, a?.lifecycle_rate);
        const waitsRatio =
          entry && Number.isFinite(Number(entry.waits_ratio))
            ? Number(entry.waits_ratio)
            : safeRatio(b?.waits_rate, a?.waits_rate);
        return {
          ratio: lifeRatio,
          subtext: `waits ${fmtRatio(waitsRatio)}`,
        };
      })
    );

    const hm = renderHeatmapBlock({
      box: { x: 32, y: 84, w: width - 64, h: height - 126 },
      rowLabels: allRounds.map((r) => r.toLocaleString("en-US")),
      colLabels: allTimers.map((t) => t.toLocaleString("en-US")),
      xLabel: "Live concurrent timers",
      yLabel: "Update rounds",
      cells,
      gradientId: "heat-timer",
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part B · Timer Churn Ratio Heatmap (bnio / asio)",
      subtitle: "Primary value: lifecycle ops/s ratio · subtitle: active waits/s ratio",
      legendType: "none",
      extraDefs: hm.def,
      ...footer,
      body: hm.svg,
    });
    generated.push(writeChart(outDir, "timer_lifecycle_heatmap.svg", svg));
  }

  return generated;
}

// --- Part C: Single-Connection TCP (1 chart) -------------------------------
function generateSingleConnCharts(summary, outDir) {
  const suite = summary.single_conn;
  if (!suite || !Array.isArray(suite.rows) || suite.rows.length === 0) {
    console.warn("Skipping Part C (single_conn): missing data");
    return [];
  }

  const footer = makeFooter(summary.metadata);
  const rows = suite.rows;
  const ratios = suite.ratios || [];

  const getRow = (server, mode, chunkSize) =>
    findRow(rows, (r) => r.server === server && r.mode === mode && r.chunk_size === chunkSize);
  const getRatioEntry = (mode, chunkSize) =>
    findRow(ratios, (r) => r.mode === mode && r.chunk_size === chunkSize);

  const streamChunks = uniqueSorted(
    rows.filter((r) => r.mode === "stream").map((r) => r.chunk_size),
    [4096, 16384, 65536, 262144]
  );
  const echoChunks = uniqueSorted(
    rows.filter((r) => r.mode === "echo").map((r) => r.chunk_size),
    [64, 1024, 4096, 65536]
  );

  const width = 980;
  const height = 510;
  const gap = 22;
  const panelW = (width - 64 - gap) / 2;
  const panelH = 374;

  const streamBnio = streamChunks.map((s) => safeNum(getRow("bnio", "stream", s)?.throughput_mib_s));
  const streamAsio = streamChunks.map((s) => safeNum(getRow("asio", "stream", s)?.throughput_mib_s));
  const streamRatios = streamChunks.map((s, i) => {
    const e = getRatioEntry("stream", s);
    return e && Number.isFinite(Number(e.mib_ratio))
      ? Number(e.mib_ratio)
      : safeRatio(streamBnio[i], streamAsio[i]);
  });

  const echoBnio = echoChunks.map((s) => safeNum(getRow("bnio", "echo", s)?.rate));
  const echoAsio = echoChunks.map((s) => safeNum(getRow("asio", "echo", s)?.rate));
  const echoRatios = echoChunks.map((s, i) => {
    const e = getRatioEntry("echo", s);
    return e && Number.isFinite(Number(e.rate_ratio))
      ? Number(e.rate_ratio)
      : safeRatio(echoBnio[i], echoAsio[i]);
  });

  let body = "";
  body += renderGroupedBarPanel({
    box: { x: 32, y: 88, w: panelW, h: panelH },
    panelTitle: "Bulk Streaming Bandwidth",
    panelSubtitle: "Unidirectional single-socket TCP stream",
    yUnit: "MiB/s",
    xLabel: "Chunk size",
    categories: streamChunks.map(fmtBytes),
    bnioValues: streamBnio,
    asioValues: streamAsio,
    ratios: streamRatios,
    showCardFrame: true,
  });

  body += renderGroupedBarPanel({
    box: { x: 32 + panelW + gap, y: 88, w: panelW, h: panelH },
    panelTitle: "Single-Connection Ping-Pong Echo",
    panelSubtitle: "Serial request/response round-trip rate",
    yUnit: "req/s",
    xLabel: "Message size",
    categories: echoChunks.map(fmtBytes),
    bnioValues: echoBnio,
    asioValues: echoAsio,
    ratios: echoRatios,
    showCardFrame: true,
  });

  const svg = svgCardDocument({
    width,
    height,
    title: "Part C · Single-Connection TCP Throughput",
    subtitle: "Peak single-socket streaming bandwidth (MiB/s) and ping-pong echo latency throughput (req/s)",
    legendType: "bar",
    ...footer,
    body,
  });

  return [writeChart(outDir, "single_conn_overview.svg", svg)];
}

// --- Part D: AF_UNIX Local Stream Echo (2 charts) --------------------------
function generateLocalStreamCharts(summary, outDir) {
  const suite = summary.local_stream;
  if (!suite || !Array.isArray(suite.rows) || suite.rows.length === 0) {
    console.warn("Skipping Part D (local_stream): missing data");
    return [];
  }

  const generated = [];
  const footer = makeFooter(summary.metadata);
  const rows = suite.rows;
  const ratios = suite.ratios || [];

  const getRow = (server, workers, connections, messageSize) =>
    findRow(
      rows,
      (r) =>
        r.server === server &&
        r.workers === workers &&
        r.connections === connections &&
        r.message_size === messageSize
    );
  const getRatio = (workers, connections, messageSize) => {
    const e = findRow(
      ratios,
      (r) =>
        r.workers === workers &&
        r.connections === connections &&
        r.message_size === messageSize
    );
    if (e && Number.isFinite(Number(e.ratio))) return Number(e.ratio);
    return safeRatio(
      getRow("bnio", workers, connections, messageSize)?.rate,
      getRow("asio", workers, connections, messageSize)?.rate
    );
  };

  const allWorkers = uniqueSorted(rows.map((r) => r.workers), [1, 2, 4]);
  const allConns = uniqueSorted(rows.map((r) => r.connections), [1, 16, 64]);
  const allSizes = uniqueSorted(rows.map((r) => r.message_size), [64, 4096, 65536]);

  const refWorkers = allWorkers.includes(4) ? 4 : allWorkers[allWorkers.length - 1];
  const refConns = allConns.includes(64) ? 64 : allConns[allConns.length - 1];
  const heatSize = allSizes.includes(4096) ? 4096 : allSizes[Math.floor(allSizes.length / 2)];

  // 10. local_stream_overview.svg (2-panel: grouped bars + 4 KB ratio heatmap)
  {
    const width = 980;
    const height = 520;
    const gap = 22;
    const leftW = 452;
    const rightW = width - 64 - gap - leftW;
    const panelH = 384;

    const bVals = allSizes.map((s) => safeNum(getRow("bnio", refWorkers, refConns, s)?.rate));
    const aVals = allSizes.map((s) => safeNum(getRow("asio", refWorkers, refConns, s)?.rate));
    const rVals = allSizes.map((s) => getRatio(refWorkers, refConns, s));

    let body = renderGroupedBarPanel({
      box: { x: 32, y: 88, w: leftW, h: panelH },
      panelTitle: `Throughput by Message Size`,
      panelSubtitle: `workers=${refWorkers}, connections=${refConns}`,
      yUnit: "req/s",
      xLabel: "Message size",
      categories: allSizes.map(fmtBytes),
      bnioValues: bVals,
      asioValues: aVals,
      ratios: rVals,
      showCardFrame: true,
    });

    const cells = allWorkers.map((w) =>
      allConns.map((c) => {
        const b = getRow("bnio", w, c, heatSize);
        return {
          ratio: getRatio(w, c, heatSize),
          subtext: b ? `${fmtCompact(b.rate)} req/s` : "",
        };
      })
    );

    const hm = renderHeatmapBlock({
      box: { x: 32 + leftW + gap, y: 88, w: rightW, h: panelH },
      panelTitle: `Ratio Matrix (${fmtBytes(heatSize)} · bnio / asio)`,
      panelSubtitle: "Cell subtitle shows bnio req/s",
      rowLabels: allWorkers.map((w) => `${w}w`),
      colLabels: allConns.map(String),
      xLabel: "Connections",
      yLabel: "Workers",
      cells,
      gradientId: "heat-local-stream",
      showCardFrame: true,
    });
    body += hm.svg;

    const svg = svgCardDocument({
      width,
      height,
      title: "Part D · AF_UNIX Local Stream Echo Overview",
      subtitle: "Unix domain socket ping-pong throughput and scaling ratio matrix",
      legendType: "bar",
      extraDefs: hm.def,
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "local_stream_overview.svg", svg));
  }

  // 11. local_stream_scaling.svg (1x3 faceted line chart, workers=4)
  {
    const width = 980;
    const height = 450;
    const facets = allSizes.slice(0, 3);
    const gapX = 18;
    const panelW = (width - 64 - gapX * (facets.length - 1)) / Math.max(1, facets.length);
    const panelH = 310;

    let body = "";
    facets.forEach((size, idx) => {
      const box = {
        x: 32 + idx * (panelW + gapX),
        y: 88,
        w: panelW,
        h: panelH,
      };
      const bVals = allConns.map((c) => safeNum(getRow("bnio", refWorkers, c, size)?.rate));
      const aVals = allConns.map((c) => safeNum(getRow("asio", refWorkers, c, size)?.rate));
      const facetRatios = allConns.map((c) => getRatio(refWorkers, c, size));

      body += renderLineFacet({
        box,
        panelTitle: `Payload ${fmtBytes(size)}`,
        badgeRatio: geoMean(facetRatios),
        badgePrefix: "avg ",
        xLabels: allConns.map(String),
        xLabel: "Connections",
        yUnit: "req/s",
        bnioValues: bVals,
        asioValues: aVals,
      });
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part D · AF_UNIX Local Stream Scaling vs Connections",
      subtitle: `Fixed workers=${refWorkers}, faceted by message size · Unix domain stream sockets`,
      legendType: "line",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "local_stream_scaling.svg", svg));
  }

  return generated;
}

// --- Part E: Scheduler Dispatch (1 chart) ----------------------------------
function generateSchedulerDispatchCharts(summary, outDir) {
  const suite = summary.scheduler_dispatch;
  if (!suite || !Array.isArray(suite.rows) || suite.rows.length === 0) {
    console.warn("Skipping Part E (scheduler_dispatch): missing data");
    return [];
  }

  const footer = makeFooter(summary.metadata);
  const rows = suite.rows;
  const ratios = suite.ratios || [];

  const getRow = (server, mode, workers, chains) =>
    findRow(
      rows,
      (r) =>
        r.server === server &&
        r.mode === mode &&
        r.workers === workers &&
        r.chains === chains
    );
  const getRatio = (mode, workers, chains) => {
    const e = findRow(
      ratios,
      (r) => r.mode === mode && r.workers === workers && r.chains === chains
    );
    if (e && Number.isFinite(Number(e.ratio))) return Number(e.ratio);
    return safeRatio(
      getRow("bnio", mode, workers, chains)?.rate,
      getRow("asio", mode, workers, chains)?.rate
    );
  };

  const allWorkers = uniqueSorted(rows.map((r) => r.workers), [1, 2, 4, 8]);
  const allChains = uniqueSorted(rows.map((r) => r.chains), [64, 256, 1024]);
  const refChains = allChains.includes(256) ? 256 : allChains[Math.floor(allChains.length / 2)];

  const width = 980;
  const height = 510;
  const gap = 22;
  const panelW = (width - 64 - gap) / 2;
  const panelH = 374;

  const fmtDispatch = (v) => {
    const val = safeNum(v, 0);
    if (val >= 1e6) {
      if (val >= 100e6) return `${Math.round(val / 1e6)}M`;
      if (val >= 10e6) return `${(val / 1e6).toFixed(1)}M`;
      return `${(val / 1e6).toFixed(2)}M`;
    }
    return fmtCompact(val);
  };

  let body = "";
  const modes = [
    {
      mode: "post",
      title: `post Mode (Fast-Path · chains=${refChains})`,
      subtitle: "Worker-local queue fast path",
    },
    {
      mode: "defer",
      title: `defer Mode (Shared Contention · chains=${refChains})`,
      subtitle: "Cross-worker deferred handoff under contention",
    },
  ];

  modes.forEach((cfg, idx) => {
    const bVals = allWorkers.map((w) => safeNum(getRow("bnio", cfg.mode, w, refChains)?.rate));
    const aVals = allWorkers.map((w) => safeNum(getRow("asio", cfg.mode, w, refChains)?.rate));
    const rVals = allWorkers.map((w) => getRatio(cfg.mode, w, refChains));

    body += renderGroupedBarPanel({
      box: { x: 32 + idx * (panelW + gap), y: 88, w: panelW, h: panelH },
      panelTitle: cfg.title,
      panelSubtitle: cfg.subtitle,
      yUnit: "ops/s",
      xLabel: "Worker threads",
      categories: allWorkers.map((w) => `${w}w`),
      bnioValues: bVals,
      asioValues: aVals,
      ratios: rVals,
      showCardFrame: true,
      formatVal: fmtDispatch,
    });
  });

  const svg = svgCardDocument({
    width,
    height,
    title: "Part E · Scheduler Dispatch Throughput",
    subtitle: `In-memory sender/handler dispatch rate across worker counts at chains=${refChains}`,
    legendType: "bar",
    ...footer,
    body,
  });

  return [writeChart(outDir, "scheduler_dispatch_overview.svg", svg)];
}

// --- Part F: UDP Datagram Echo (2 charts) ----------------------------------
function generateUdpEchoCharts(summary, outDir) {
  const suite = summary.udp_echo;
  if (!suite || !Array.isArray(suite.rows) || suite.rows.length === 0) {
    console.warn("Skipping Part F (udp_echo): missing data");
    return [];
  }

  const generated = [];
  const footer = makeFooter(summary.metadata);
  const rows = suite.rows;
  const ratios = suite.ratios || [];

  const getRow = (server, workers, sockets, payloadSize) =>
    findRow(
      rows,
      (r) =>
        r.server === server &&
        r.workers === workers &&
        r.sockets === sockets &&
        r.payload_size === payloadSize
    );
  const getRatio = (workers, sockets, payloadSize) => {
    const e = findRow(
      ratios,
      (r) =>
        r.workers === workers &&
        r.sockets === sockets &&
        r.payload_size === payloadSize
    );
    if (e && Number.isFinite(Number(e.ratio))) return Number(e.ratio);
    return safeRatio(
      getRow("bnio", workers, sockets, payloadSize)?.rate,
      getRow("asio", workers, sockets, payloadSize)?.rate
    );
  };

  const allWorkers = uniqueSorted(rows.map((r) => r.workers), [1, 2, 4]);
  const allSockets = uniqueSorted(rows.map((r) => r.sockets), [1, 16, 64]);
  const allPayloads = uniqueSorted(rows.map((r) => r.payload_size), [64, 512, 1400]);

  const refWorkers = allWorkers.includes(4) ? 4 : allWorkers[allWorkers.length - 1];
  const refSockets = allSockets.includes(16) ? 16 : allSockets[Math.floor(allSockets.length / 2)];
  const heatPayload = allPayloads.includes(1400)
    ? 1400
    : allPayloads[allPayloads.length - 1];

  // 13. udp_echo_overview.svg (2-panel: grouped bars + 1400 B ratio heatmap)
  {
    const width = 980;
    const height = 520;
    const gap = 22;
    const leftW = 452;
    const rightW = width - 64 - gap - leftW;
    const panelH = 384;

    const bVals = allPayloads.map((p) => safeNum(getRow("bnio", refWorkers, refSockets, p)?.rate));
    const aVals = allPayloads.map((p) => safeNum(getRow("asio", refWorkers, refSockets, p)?.rate));
    const rVals = allPayloads.map((p) => getRatio(refWorkers, refSockets, p));

    let body = renderGroupedBarPanel({
      box: { x: 32, y: 88, w: leftW, h: panelH },
      panelTitle: "Throughput by Payload Size",
      panelSubtitle: `workers=${refWorkers}, sockets=${refSockets}`,
      yUnit: "req/s",
      xLabel: "Datagram payload size",
      categories: allPayloads.map(fmtBytes),
      bnioValues: bVals,
      asioValues: aVals,
      ratios: rVals,
      showCardFrame: true,
    });

    const cells = allWorkers.map((w) =>
      allSockets.map((s) => {
        const b = getRow("bnio", w, s, heatPayload);
        return {
          ratio: getRatio(w, s, heatPayload),
          subtext: b ? `${fmtCompact(b.rate)} req/s` : "",
        };
      })
    );

    const hm = renderHeatmapBlock({
      box: { x: 32 + leftW + gap, y: 88, w: rightW, h: panelH },
      panelTitle: `Ratio Matrix (${fmtBytes(heatPayload)} · bnio / asio)`,
      panelSubtitle: "Cell subtitle shows bnio req/s",
      rowLabels: allWorkers.map((w) => `${w}w`),
      colLabels: allSockets.map(String),
      xLabel: "Sockets",
      yLabel: "Workers",
      cells,
      gradientId: "heat-udp-echo",
      showCardFrame: true,
    });
    body += hm.svg;

    const svg = svgCardDocument({
      width,
      height,
      title: "Part F · UDP Datagram Echo Throughput Overview",
      subtitle: "Loopback UDP datagram echo rate and worker × socket ratio matrix",
      legendType: "bar",
      extraDefs: hm.def,
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "udp_echo_overview.svg", svg));
  }

  // 14. udp_echo_scaling.svg (1x3 faceted line chart, workers=4)
  {
    const width = 980;
    const height = 450;
    const facets = allPayloads.slice(0, 3);
    const gapX = 18;
    const panelW = (width - 64 - gapX * (facets.length - 1)) / Math.max(1, facets.length);
    const panelH = 310;

    let body = "";
    facets.forEach((payload, idx) => {
      const box = {
        x: 32 + idx * (panelW + gapX),
        y: 88,
        w: panelW,
        h: panelH,
      };
      const bVals = allSockets.map((s) => safeNum(getRow("bnio", refWorkers, s, payload)?.rate));
      const aVals = allSockets.map((s) => safeNum(getRow("asio", refWorkers, s, payload)?.rate));
      const facetRatios = allSockets.map((s) => getRatio(refWorkers, s, payload));

      body += renderLineFacet({
        box,
        panelTitle: `Payload ${fmtBytes(payload)}`,
        badgeRatio: geoMean(facetRatios),
        badgePrefix: "avg ",
        xLabels: allSockets.map(String),
        xLabel: "Sockets",
        yUnit: "req/s",
        bnioValues: bVals,
        asioValues: aVals,
      });
    });

    const svg = svgCardDocument({
      width,
      height,
      title: "Part F · UDP Datagram Echo Scaling vs Sockets",
      subtitle: `Fixed workers=${refWorkers}, faceted by payload size · loopback UDP datagrams`,
      legendType: "line",
      ...footer,
      body,
    });
    generated.push(writeChart(outDir, "udp_echo_scaling.svg", svg));
  }

  return generated;
}

// ---------------------------------------------------------------------------
// Entrypoint
// ---------------------------------------------------------------------------
function main() {
  const { input, outDir } = parseArgs(process.argv.slice(2));
  if (!fs.existsSync(input)) {
    throw new Error(`Input summary JSON not found: ${input}`);
  }
  const summary = JSON.parse(fs.readFileSync(input, "utf8"));
  fs.mkdirSync(outDir, { recursive: true });

  const files = [
    ...generateTcpEchoCharts(summary, outDir),
    ...generateTimerChurnCharts(summary, outDir),
    ...generateSingleConnCharts(summary, outDir),
    ...generateLocalStreamCharts(summary, outDir),
    ...generateSchedulerDispatchCharts(summary, outDir),
    ...generateUdpEchoCharts(summary, outDir),
  ];

  console.log(`Generated ${files.length} SVG chart(s) in ${outDir}:`);
  for (const file of files) {
    console.log(`  - ${path.basename(file)}`);
  }
}

if (require.main === module) {
  try {
    main();
  } catch (err) {
    console.error(`Error: ${err.message}`);
    process.exit(1);
  }
}
