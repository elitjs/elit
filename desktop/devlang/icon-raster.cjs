'use strict';

// Dependency-free desktop icon preparation shared by the elit CLI (native
// renderer payload) and the hybrid shell's wag-shim bridge (which requires a
// staged copy beside it).
//
//   normalizeDesktopIcon(iconPath, { entryDir, size }) -> absolute path | null
//
// SVG icons are rasterized to a 256x256 PNG (Windows has no SVG decoder and
// AppKit NSImage cannot read SVG); .ico files are converted to PNG on macOS,
// where NSImage cannot read ICO. PNG and ICO pass through elsewhere.

const crypto = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const zlib = require('node:zlib');

// ---------- PNG encoding ----------

const CRC_TABLE = (() => {
    const table = new Uint32Array(256);
    for (let n = 0; n < 256; n++) {
        let c = n;
        for (let k = 0; k < 8; k++) c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
        table[n] = c >>> 0;
    }
    return table;
})();

function crc32(buf) {
    let c = 0xffffffff;
    for (let i = 0; i < buf.length; i++) c = CRC_TABLE[(c ^ buf[i]) & 0xff] ^ (c >>> 8);
    return (c ^ 0xffffffff) >>> 0;
}

function pngChunk(type, data) {
    const len = Buffer.alloc(4);
    len.writeUInt32BE(data.length, 0);
    const typeBuf = Buffer.from(type, 'ascii');
    const crc = Buffer.alloc(4);
    crc.writeUInt32BE(crc32(Buffer.concat([typeBuf, data])), 0);
    return Buffer.concat([len, typeBuf, data, crc]);
}

function encodePng(width, height, rgba) {
    const stride = width * 4;
    const raw = Buffer.alloc((stride + 1) * height);
    for (let y = 0; y < height; y++) {
        raw[y * (stride + 1)] = 0;
        Buffer.from(rgba.buffer, rgba.byteOffset + y * stride, stride).copy(raw, y * (stride + 1) + 1);
    }
    const ihdr = Buffer.alloc(13);
    ihdr.writeUInt32BE(width, 0);
    ihdr.writeUInt32BE(height, 4);
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // RGBA
    return Buffer.concat([
        Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
        pngChunk('IHDR', ihdr),
        pngChunk('IDAT', zlib.deflateSync(raw, { level: 9 })),
        pngChunk('IEND', Buffer.alloc(0)),
    ]);
}

// ---------- colors ----------

const NAMED_COLORS = {
    transparent: [0, 0, 0, 0], white: [1, 1, 1, 1], black: [0, 0, 0, 1],
    red: [1, 0, 0, 1], green: [0, 0.502, 0, 1], blue: [0, 0, 1, 1],
    yellow: [1, 1, 0, 1], orange: [1, 0.647, 0, 1], purple: [0.502, 0, 0.502, 1],
    gray: [0.502, 0.502, 0.502, 1], grey: [0.502, 0.502, 0.502, 1],
    silver: [0.753, 0.753, 0.753, 1], navy: [0, 0, 0.502, 1], teal: [0, 0.502, 0.502, 1],
    lime: [0, 1, 0, 1], aqua: [0, 1, 1, 1], cyan: [0, 1, 1, 1], maroon: [0.502, 0, 0, 1],
    olive: [0.502, 0.502, 0, 1], fuchsia: [1, 0, 1, 1], magenta: [1, 0, 1, 1],
    pink: [1, 0.753, 0.796, 1], brown: [0.647, 0.165, 0.165, 1], gold: [1, 0.843, 0, 1],
    indigo: [0.294, 0, 0.51, 1], violet: [0.933, 0.51, 0.933, 1], coral: [1, 0.498, 0.314, 1],
    salmon: [0.98, 0.502, 0.447, 1], crimson: [0.863, 0.078, 0.235, 1],
    skyblue: [0.529, 0.808, 0.922, 1], steelblue: [0.275, 0.51, 0.706, 1],
    tomato: [1, 0.388, 0.278, 1], whitesmoke: [0.961, 0.961, 0.961, 1],
    darkgray: [0.663, 0.663, 0.663, 1], lightgray: [0.827, 0.827, 0.827, 1],
    rebeccapurple: [0.4, 0.2, 0.6, 1],
};

function parseColor(value) {
    if (!value) return null;
    const text = String(value).trim().toLowerCase();
    if (!text || text === 'none' || text === 'transparent' || text === 'inherit' || text === 'currentcolor') return null;
    if (NAMED_COLORS[text]) return NAMED_COLORS[text].slice();
    if (text[0] === '#') {
        const hex = text.slice(1);
        const parse = (h) => parseInt(h, 16);
        if (hex.length === 3 || hex.length === 4) {
            return [
                parse(hex[0] + hex[0]) / 255, parse(hex[1] + hex[1]) / 255, parse(hex[2] + hex[2]) / 255,
                hex.length === 4 ? parse(hex[3] + hex[3]) / 255 : 1,
            ];
        }
        if (hex.length === 6 || hex.length === 8) {
            return [
                parse(hex.slice(0, 2)) / 255, parse(hex.slice(2, 4)) / 255, parse(hex.slice(4, 6)) / 255,
                hex.length === 8 ? parse(hex.slice(6, 8)) / 255 : 1,
            ];
        }
        return null;
    }
    const fn = /^rgba?\(([^)]+)\)$/.exec(text);
    if (fn) {
        const parts = fn[1].split(/[\s,/]+/).filter(Boolean).map((part) => parseFloat(part));
        if (parts.length >= 3) {
            return [parts[0] / 255, parts[1] / 255, parts[2] / 255, parts.length > 3 ? parts[3] : 1];
        }
    }
    return null;
}

// ---------- attribute / transform helpers ----------

function parseAttributes(text) {
    const attrs = {};
    const re = /([\w:.-]+)\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'>]+))/g;
    let m;
    while ((m = re.exec(text))) attrs[m[1]] = m[2] !== undefined ? m[2] : (m[3] !== undefined ? m[3] : m[4]);
    return attrs;
}

function styleValue(attrs, name) {
    if (attrs[name] !== undefined) return attrs[name];
    if (attrs.style) {
        const re = new RegExp('(?:^|;)\\s*' + name + '\\s*:\\s*([^;]+)');
        const m = re.exec(attrs.style);
        if (m) return m[1].trim();
    }
    return undefined;
}

function parseNumber(value, fallback) {
    if (value === undefined || value === null) return fallback;
    const n = parseFloat(String(value));
    return Number.isFinite(n) ? n : fallback;
}

function multiplyTransform(m, n) {
    return [
        m[0] * n[0] + m[2] * n[1],
        m[1] * n[0] + m[3] * n[1],
        m[0] * n[2] + m[2] * n[3],
        m[1] * n[2] + m[3] * n[3],
        m[0] * n[4] + m[2] * n[5] + m[4],
        m[1] * n[4] + m[3] * n[5] + m[5],
    ];
}

function parseTransform(text) {
    let matrix = [1, 0, 0, 1, 0, 0];
    if (!text) return matrix;
    const re = /(matrix|translate|scale|rotate|skewX|skewY)\s*\(([^)]*)\)/g;
    let m;
    while ((m = re.exec(text))) {
        const args = m[2].split(/[\s,]+/).filter(Boolean).map(parseFloat);
        let next = [1, 0, 0, 1, 0, 0];
        if (m[1] === 'matrix' && args.length >= 6) next = args.slice(0, 6);
        else if (m[1] === 'translate') next = [1, 0, 0, 1, args[0] || 0, args[1] || 0];
        else if (m[1] === 'scale') next = [args[0] === undefined ? 1 : args[0], 0, 0, args[1] === undefined ? (args[0] === undefined ? 1 : args[0]) : args[1], 0, 0];
        else if (m[1] === 'rotate') {
            const a = (args[0] || 0) * Math.PI / 180;
            const cos = Math.cos(a), sin = Math.sin(a);
            next = [cos, sin, -sin, cos, 0, 0];
            if (args.length >= 3) {
                next = multiplyTransform([1, 0, 0, 1, args[1], args[2]], multiplyTransform(next, [1, 0, 0, 1, -args[1], -args[2]]));
            }
        } else if (m[1] === 'skewX') next = [1, 0, Math.tan((args[0] || 0) * Math.PI / 180), 1, 0, 0];
        else if (m[1] === 'skewY') next = [1, Math.tan((args[0] || 0) * Math.PI / 180), 0, 1, 0, 0];
        matrix = multiplyTransform(matrix, next);
    }
    return matrix;
}

function transformPoints(matrix, points) {
    return points.map(([px, py]) => [
        matrix[0] * px + matrix[2] * py + matrix[4],
        matrix[1] * px + matrix[3] * py + matrix[5],
    ]);
}

// ---------- path data ----------

function parsePathData(data) {
    const subpaths = [];
    let current = null;
    let x = 0, y = 0, startX = 0, startY = 0;
    let lastCubicX = 0, lastCubicY = 0, prevCubic = false;
    let lastQuadX = 0, lastQuadY = 0, prevQuad = false;
    const tokens = String(data || '').match(/[MmZzLlHhVvCcSsQqTtAa]|[-+]?(?:\d*\.\d+|\d+\.?)(?:[eE][-+]?\d+)?/g) || [];
    let index = 0;
    let command = '';
    const read = () => parseFloat(tokens[index++]);
    const isLetter = (token) => /^[A-Za-z]$/.test(token);

    const ensure = () => {
        if (!current) {
            current = { points: [[x, y]], closed: false };
            subpaths.push(current);
            startX = x; startY = y;
        }
    };
    const pushPoint = (px, py) => { ensure(); current.points.push([px, py]); };
    const lineTo = (px, py) => { pushPoint(px, py); x = px; y = py; };
    const cubicTo = (c1x, c1y, c2x, c2y, px, py) => {
        const x0 = x, y0 = y;
        const len = Math.hypot(c1x - x0, c1y - y0) + Math.hypot(c2x - c1x, c2y - c1y) + Math.hypot(px - c2x, py - c2y);
        const steps = Math.max(8, Math.min(48, Math.ceil(len / 3)));
        for (let s = 1; s <= steps; s++) {
            const t = s / steps, u = 1 - t;
            pushPoint(
                u * u * u * x0 + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * px,
                u * u * u * y0 + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * py,
            );
        }
        lastCubicX = c2x; lastCubicY = c2y;
        x = px; y = py;
    };
    const quadTo = (c1x, c1y, px, py) => {
        const x0 = x, y0 = y;
        const len = Math.hypot(c1x - x0, c1y - y0) + Math.hypot(px - c1x, py - c1y);
        const steps = Math.max(6, Math.min(40, Math.ceil(len / 3)));
        for (let s = 1; s <= steps; s++) {
            const t = s / steps, u = 1 - t;
            pushPoint(
                u * u * x0 + 2 * u * t * c1x + t * t * px,
                u * u * y0 + 2 * u * t * c1y + t * t * py,
            );
        }
        lastQuadX = c1x; lastQuadY = c1y;
        x = px; y = py;
    };
    const arcTo = (rxIn, ryIn, rotationDeg, largeArc, sweep, px, py) => {
        let rx = Math.abs(rxIn), ry = Math.abs(ryIn);
        if (rx === 0 || ry === 0) { lineTo(px, py); return; }
        const phi = rotationDeg * Math.PI / 180;
        const cosPhi = Math.cos(phi), sinPhi = Math.sin(phi);
        const dx2 = (x - px) / 2, dy2 = (y - py) / 2;
        const x1p = cosPhi * dx2 + sinPhi * dy2;
        const y1p = -sinPhi * dx2 + cosPhi * dy2;
        const lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
        if (lambda > 1) { const scale = Math.sqrt(lambda); rx *= scale; ry *= scale; }
        const numer = Math.max(0, rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p);
        const denom = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
        let coef = Math.sqrt(denom === 0 ? 0 : numer / denom);
        if (largeArc === sweep) coef = -coef;
        const cxp = coef * (rx * y1p / ry);
        const cyp = coef * -(ry * x1p / rx);
        const cx = cosPhi * cxp - sinPhi * cyp + (x + px) / 2;
        const cy = sinPhi * cxp + cosPhi * cyp + (y + py) / 2;
        const angle = (ux, uy, vx, vy) => {
            const dot = ux * vx + uy * vy;
            const len = Math.hypot(ux, uy) * Math.hypot(vx, vy);
            const sign = (ux * vy - uy * vx) < 0 ? -1 : 1;
            return sign * Math.acos(Math.max(-1, Math.min(1, len === 0 ? 0 : dot / len)));
        };
        const theta1 = angle(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry);
        let delta = angle((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry);
        if (!sweep && delta > 0) delta -= Math.PI * 2;
        if (sweep && delta < 0) delta += Math.PI * 2;
        const steps = Math.max(8, Math.min(64, Math.ceil(Math.abs(delta) * Math.max(rx, ry) / 3)));
        for (let s = 1; s <= steps; s++) {
            const theta = theta1 + delta * s / steps;
            const ex = rx * Math.cos(theta), ey = ry * Math.sin(theta);
            pushPoint(cosPhi * ex - sinPhi * ey + cx, sinPhi * ex + cosPhi * ey + cy);
        }
        x = px; y = py;
    };

    while (index < tokens.length) {
        if (isLetter(tokens[index])) command = tokens[index++];
        if (!command) { index++; continue; }
        const upper = command.toUpperCase();
        const relative = command !== upper;
        if (upper !== 'Z' && (index >= tokens.length || isLetter(tokens[index]))) continue;
        const before = index;
        let nextCubic = false;
        let nextQuad = false;
        switch (upper) {
            case 'M': {
                let nx = read(), ny = read();
                if (relative) { nx += x; ny += y; }
                current = { points: [[nx, ny]], closed: false };
                subpaths.push(current);
                x = nx; y = ny; startX = nx; startY = ny;
                command = relative ? 'l' : 'L';
                break;
            }
            case 'L': {
                let nx = read(), ny = read();
                if (relative) { nx += x; ny += y; }
                lineTo(nx, ny);
                break;
            }
            case 'H': {
                let nx = read();
                if (relative) nx += x;
                lineTo(nx, y);
                break;
            }
            case 'V': {
                let ny = read();
                if (relative) ny += y;
                lineTo(x, ny);
                break;
            }
            case 'C': {
                let c1x = read(), c1y = read(), c2x = read(), c2y = read(), nx = read(), ny = read();
                if (relative) { c1x += x; c1y += y; c2x += x; c2y += y; nx += x; ny += y; }
                cubicTo(c1x, c1y, c2x, c2y, nx, ny);
                nextCubic = true;
                break;
            }
            case 'S': {
                let c2x = read(), c2y = read(), nx = read(), ny = read();
                if (relative) { c2x += x; c2y += y; nx += x; ny += y; }
                let c1x = x, c1y = y;
                if (prevCubic) { c1x = 2 * x - lastCubicX; c1y = 2 * y - lastCubicY; }
                cubicTo(c1x, c1y, c2x, c2y, nx, ny);
                nextCubic = true;
                break;
            }
            case 'Q': {
                let c1x = read(), c1y = read(), nx = read(), ny = read();
                if (relative) { c1x += x; c1y += y; nx += x; ny += y; }
                quadTo(c1x, c1y, nx, ny);
                nextQuad = true;
                break;
            }
            case 'T': {
                let nx = read(), ny = read();
                if (relative) { nx += x; ny += y; }
                let c1x = x, c1y = y;
                if (prevQuad) { c1x = 2 * x - lastQuadX; c1y = 2 * y - lastQuadY; }
                quadTo(c1x, c1y, nx, ny);
                nextQuad = true;
                break;
            }
            case 'A': {
                let rx = read(), ry = read(), rot = read(), large = read(), sweep = read(), nx = read(), ny = read();
                if (relative) { nx += x; ny += y; }
                arcTo(rx, ry, rot, large !== 0, sweep !== 0, nx, ny);
                break;
            }
            case 'Z': {
                if (current) current.closed = true;
                x = startX; y = startY;
                current = null;
                prevCubic = false;
                prevQuad = false;
                if (index < tokens.length && !isLetter(tokens[index])) index = tokens.length;
                continue;
            }
            default:
                break;
        }
        prevCubic = nextCubic;
        prevQuad = nextQuad;
        if (index === before) index++;
    }
    return subpaths;
}

// ---------- shapes ----------

function ellipsePoints(cx, cy, rx, ry) {
    const points = [];
    const steps = 64;
    for (let i = 0; i < steps; i++) {
        const angle = (i / steps) * Math.PI * 2;
        points.push([cx + rx * Math.cos(angle), cy + ry * Math.sin(angle)]);
    }
    return points;
}

function roundedRectPoints(x, y, w, h, rxIn, ryIn) {
    const rx = Math.min(Math.max(rxIn, 0), w / 2);
    const ry = Math.min(Math.max(ryIn, 0), h / 2);
    if (rx === 0 || ry === 0) {
        return [[x, y], [x + w, y], [x + w, y + h], [x, y + h]];
    }
    const points = [];
    const kappa = 0.5522847498;
    const quarter = (cx, cy, start) => {
        const p0 = [cx + rx * Math.cos(start), cy + ry * Math.sin(start)];
        const p3 = [cx + rx * Math.cos(start + Math.PI / 2), cy + ry * Math.sin(start + Math.PI / 2)];
        const p1 = [p0[0] - kappa * rx * Math.sin(start), p0[1] + kappa * ry * Math.cos(start)];
        const p2 = [p3[0] + kappa * rx * Math.sin(start + Math.PI / 2), p3[1] - kappa * ry * Math.cos(start + Math.PI / 2)];
        for (let s = 0; s <= 10; s++) {
            const t = s / 10, u = 1 - t;
            points.push([
                u * u * u * p0[0] + 3 * u * u * t * p1[0] + 3 * u * t * t * p2[0] + t * t * t * p3[0],
                u * u * u * p0[1] + 3 * u * u * t * p1[1] + 3 * u * t * t * p2[1] + t * t * t * p3[1],
            ]);
        }
    };
    points.push([x + rx, y]);
    points.push([x + w - rx, y]);
    quarter(x + w - rx, y + ry, -Math.PI / 2);
    points.push([x + w, y + h - ry]);
    quarter(x + w - rx, y + h - ry, 0);
    points.push([x + rx, y + h]);
    quarter(x + rx, y + h - ry, Math.PI / 2);
    points.push([x, y + ry]);
    quarter(x + rx, y + ry, Math.PI);
    return points;
}

// ---------- rasterizer ----------

const SUBSAMPLES = 4;

function createRaster(size) {
    return { size, pixels: new Float32Array(size * size * 4) };
}

function blendPixel(raster, px, py, r, g, b, alpha) {
    if (px < 0 || py < 0 || px >= raster.size || py >= raster.size || alpha <= 0) return;
    const p = raster.pixels;
    const idx = (py * raster.size + px) * 4;
    const inv = 1 - alpha;
    p[idx] = r * alpha + p[idx] * inv;
    p[idx + 1] = g * alpha + p[idx + 1] * inv;
    p[idx + 2] = b * alpha + p[idx + 2] * inv;
    p[idx + 3] = alpha + p[idx + 3] * inv;
}

function paintAt(paint, px, py, bbox) {
    if (!paint) return null;
    if (paint.type === 'solid') return paint.color;
    const g = paint.gradient;
    if (g.radial) {
        let cx, cy, radius;
        if (g.userSpace) {
            cx = g.x1; cy = g.y1; radius = g.r;
        } else {
            cx = bbox.x + g.x1 * bbox.w;
            cy = bbox.y + g.y1 * bbox.h;
            radius = g.r * Math.max(bbox.w, bbox.h);
        }
        const dist = radius <= 0 ? 0 : Math.min(1, Math.hypot(px - cx, py - cy) / radius);
        return gradientColor(g.stops, dist);
    }
    let x1 = g.x1, y1 = g.y1, x2 = g.x2, y2 = g.y2;
    if (!g.userSpace) {
        x1 = bbox.x + x1 * bbox.w; y1 = bbox.y + y1 * bbox.h;
        x2 = bbox.x + x2 * bbox.w; y2 = bbox.y + y2 * bbox.h;
    }
    const dx = x2 - x1, dy = y2 - y1;
    const denom = dx * dx + dy * dy;
    const t = denom === 0 ? 0 : ((px - x1) * dx + (py - y1) * dy) / denom;
    return gradientColor(g.stops, Math.max(0, Math.min(1, t)));
}

function gradientColor(stops, t) {
    if (!stops || !stops.length) return [0, 0, 0, 0];
    if (t <= stops[0].offset) return stops[0].color;
    for (let i = 1; i < stops.length; i++) {
        if (t <= stops[i].offset) {
            const a = stops[i - 1], b = stops[i];
            const span = b.offset - a.offset;
            const f = span <= 0 ? 0 : (t - a.offset) / span;
            return [
                a.color[0] + (b.color[0] - a.color[0]) * f,
                a.color[1] + (b.color[1] - a.color[1]) * f,
                a.color[2] + (b.color[2] - a.color[2]) * f,
                a.color[3] + (b.color[3] - a.color[3]) * f,
            ];
        }
    }
    return stops[stops.length - 1].color;
}

function addSpan(coverage, x0, x1) {
    if (x1 <= x0) return;
    const size = coverage.length;
    const from = Math.max(0, Math.floor(x0));
    const to = Math.min(size - 1, Math.ceil(x1) - 1);
    for (let px = from; px <= to; px++) {
        const overlap = Math.min(x1, px + 1) - Math.max(x0, px);
        if (overlap > 0) coverage[px] += overlap / SUBSAMPLES;
    }
}

function fillPolygons(raster, polygons, paint, fillRule, alphaMul) {
    let minY = Infinity, maxY = -Infinity, minX = Infinity, maxX = -Infinity;
    const edges = [];
    for (const points of polygons) {
        if (!points || points.length < 2) continue;
        for (let i = 0; i < points.length; i++) {
            const a = points[i], b = points[(i + 1) % points.length];
            if (a[1] === b[1]) continue;
            if (a[1] < b[1]) edges.push({ x0: a[0], y0: a[1], x1: b[0], y1: b[1], dir: 1 });
            else edges.push({ x0: b[0], y0: b[1], x1: a[0], y1: a[1], dir: -1 });
        }
        for (const p of points) {
            if (p[0] < minX) minX = p[0];
            if (p[0] > maxX) maxX = p[0];
            if (p[1] < minY) minY = p[1];
            if (p[1] > maxY) maxY = p[1];
        }
    }
    if (!edges.length) return;
    const size = raster.size;
    const yStart = Math.max(0, Math.floor(minY));
    const yEnd = Math.min(size - 1, Math.ceil(maxY));
    const xStart = Math.max(0, Math.floor(minX));
    const xEnd = Math.min(size - 1, Math.ceil(maxX));
    if (yStart > yEnd || xStart > xEnd) return;
    const bbox = { x: minX, y: minY, w: maxX - minX, h: maxY - minY };
    const coverage = new Float32Array(size);
    const crossings = [];
    for (let py = yStart; py <= yEnd; py++) {
        coverage.fill(0);
        for (let sub = 0; sub < SUBSAMPLES; sub++) {
            const y = py + (sub + 0.5) / SUBSAMPLES;
            crossings.length = 0;
            for (const e of edges) {
                if (e.y0 <= y && y < e.y1) {
                    crossings.push({ x: e.x0 + (y - e.y0) * (e.x1 - e.x0) / (e.y1 - e.y0), dir: e.dir });
                }
            }
            if (!crossings.length) continue;
            crossings.sort((a, b) => a.x - b.x);
            if (fillRule === 'evenodd') {
                for (let i = 0; i + 1 < crossings.length; i += 2) addSpan(coverage, crossings[i].x, crossings[i + 1].x);
            } else {
                let winding = 0;
                let start = 0;
                for (const c of crossings) {
                    const prev = winding;
                    winding += c.dir;
                    if (prev === 0 && winding !== 0) start = c.x;
                    else if (prev !== 0 && winding === 0) addSpan(coverage, start, c.x);
                }
            }
        }
        for (let px = xStart; px <= xEnd; px++) {
            const cov = coverage[px];
            if (cov <= 0.002) continue;
            const color = paintAt(paint, px + 0.5, py + 0.5, bbox);
            if (!color) continue;
            blendPixel(raster, px, py, color[0], color[1], color[2], color[3] * cov * alphaMul);
        }
    }
}

function strokePolygons(raster, polygons, color, width, alphaMul) {
    const half = width / 2;
    if (half <= 0 || !color) return;
    const segments = [];
    let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity;
    for (const points of polygons) {
        if (!points || points.length < 2) continue;
        for (let i = 0; i < points.length - 1; i++) segments.push([points[i], points[i + 1]]);
        for (const p of points) {
            if (p[0] < minX) minX = p[0];
            if (p[0] > maxX) maxX = p[0];
            if (p[1] < minY) minY = p[1];
            if (p[1] > maxY) maxY = p[1];
        }
    }
    if (!segments.length) return;
    const size = raster.size;
    const pad = half + 1;
    const xStart = Math.max(0, Math.floor(minX - pad));
    const xEnd = Math.min(size - 1, Math.ceil(maxX + pad));
    const yStart = Math.max(0, Math.floor(minY - pad));
    const yEnd = Math.min(size - 1, Math.ceil(maxY + pad));
    const halfSq = half * half;
    const samples = 3;
    for (let py = yStart; py <= yEnd; py++) {
        for (let px = xStart; px <= xEnd; px++) {
            let hits = 0;
            for (let sy = 0; sy < samples; sy++) {
                for (let sx = 0; sx < samples; sx++) {
                    const qx = px + (sx + 0.5) / samples;
                    const qy = py + (sy + 0.5) / samples;
                    let inside = false;
                    for (const seg of segments) {
                        const ax = seg[0][0], ay = seg[0][1], bx = seg[1][0], by = seg[1][1];
                        const vx = bx - ax, vy = by - ay;
                        const len = vx * vx + vy * vy;
                        let t = len === 0 ? 0 : ((qx - ax) * vx + (qy - ay) * vy) / len;
                        t = t < 0 ? 0 : (t > 1 ? 1 : t);
                        const dx = qx - (ax + vx * t), dy = qy - (ay + vy * t);
                        if (dx * dx + dy * dy <= halfSq) { inside = true; break; }
                    }
                    if (inside) hits++;
                }
            }
            if (hits > 0) {
                blendPixel(raster, px, py, color[0], color[1], color[2], color[3] * (hits / (samples * samples)) * alphaMul);
            }
        }
    }
}

// ---------- SVG document ----------

function parseViewBox(text) {
    if (!text) return null;
    const parts = String(text).trim().split(/[\s,]+/).map(parseFloat);
    if (parts.length >= 4 && parts.every(Number.isFinite)) return parts.slice(0, 4);
    return null;
}

function parseGradientAttr(value, fallback) {
    if (value === undefined) return fallback;
    const text = String(value).trim();
    if (text.endsWith('%')) return parseFloat(text) / 100;
    return parseFloat(text);
}

function resolvePaint(value, gradients, matrix) {
    if (!value) return null;
    const text = String(value).trim();
    const urlMatch = /^url\(\s*#([^)]+)\s*\)$/i.exec(text);
    if (urlMatch) {
        const gradient = gradients[urlMatch[1]];
        if (!gradient) return null;
        const stops = gradient.stops.length
            ? gradient.stops.slice().sort((a, b) => a.offset - b.offset)
            : [{ offset: 0, color: [0, 0, 0, 1] }];
        if (gradient.kind === 'radial') {
            if (gradient.userSpace) {
                const center = transformPoints(matrix, [[gradient.x1, gradient.y1]])[0];
                const edge = transformPoints(matrix, [[gradient.x1 + gradient.r, gradient.y1]])[0];
                return {
                    type: 'gradient',
                    gradient: {
                        radial: true, userSpace: true, x1: center[0], y1: center[1],
                        r: Math.hypot(edge[0] - center[0], edge[1] - center[1]), stops,
                    },
                };
            }
            return {
                type: 'gradient',
                gradient: { radial: true, userSpace: false, x1: gradient.x1, y1: gradient.y1, r: gradient.r, stops },
            };
        }
        if (gradient.userSpace) {
            const p1 = transformPoints(matrix, [[gradient.x1, gradient.y1]])[0];
            const p2 = transformPoints(matrix, [[gradient.x2, gradient.y2]])[0];
            return {
                type: 'gradient',
                gradient: { radial: false, userSpace: true, x1: p1[0], y1: p1[1], x2: p2[0], y2: p2[1], stops },
            };
        }
        return {
            type: 'gradient',
            gradient: {
                radial: false, userSpace: false,
                x1: gradient.x1, y1: gradient.y1, x2: gradient.x2, y2: gradient.y2, stops,
            },
        };
    }
    const color = parseColor(text);
    return color ? { type: 'solid', color } : null;
}

function renderSvgToPng(svgText, size) {
    size = size || 256;
    const input = String(svgText);
    const gradients = {};
    const rawOps = [];
    let rootWidth = size, rootHeight = size, viewBox = null;
    let transform = [1, 0, 0, 1, 0, 0];
    const transformStack = [];
    let pendingGradient = null;

    /* comment or tag; comments are skipped by the scanner, never rewritten */
    const tagRe = /<!--[\s\S]*?-->|<\s*(\/?)\s*([A-Za-z_][\w:.-]*)([^>]*?)(\/?)>/g;
    let match;
    while ((match = tagRe.exec(input))) {
        if (match[2] === undefined) continue;
        const closing = match[1] === '/';
        const name = match[2];
        const body = match[3] || '';
        const selfClosing = match[4] === '/';
        if (closing) {
            if (name === 'g') transform = transformStack.pop() || [1, 0, 0, 1, 0, 0];
            else if (name === 'linearGradient' || name === 'radialGradient') pendingGradient = null;
            continue;
        }
        if (name === 'svg') {
            const attrs = parseAttributes(body);
            viewBox = parseViewBox(attrs.viewBox);
            rootWidth = parseNumber(attrs.width, size);
            rootHeight = parseNumber(attrs.height, size);
            continue;
        }
        if (name === 'linearGradient' || name === 'radialGradient') {
            const attrs = parseAttributes(body);
            pendingGradient = {
                kind: name === 'radialGradient' ? 'radial' : 'linear',
                id: attrs.id,
                userSpace: attrs.gradientUnits === 'userSpaceOnUse',
                x1: parseGradientAttr(attrs.x1, name === 'radialGradient' ? 0.5 : 0),
                y1: parseGradientAttr(attrs.y1, name === 'radialGradient' ? 0.5 : 0),
                x2: parseGradientAttr(attrs.x2, name === 'radialGradient' ? 0.5 : 1),
                y2: parseGradientAttr(attrs.y2, name === 'radialGradient' ? 0.5 : 0),
                r: parseGradientAttr(attrs.r, 0.5),
                stops: [],
            };
            if (attrs.id) gradients[attrs.id] = pendingGradient;
            if (selfClosing) pendingGradient = null;
            continue;
        }
        if (name === 'stop') {
            if (pendingGradient) {
                const attrs = parseAttributes(body);
                const offsetText = String(styleValue(attrs, 'offset') || '0').trim();
                const offset = offsetText.endsWith('%') ? parseFloat(offsetText) / 100 : parseNumber(offsetText, 0);
                const color = parseColor(styleValue(attrs, 'stop-color') || 'black') || [0, 0, 0, 1];
                const stopOpacity = parseNumber(styleValue(attrs, 'stop-opacity'), 1);
                pendingGradient.stops.push({
                    offset: Math.max(0, Math.min(1, offset)),
                    color: [color[0], color[1], color[2], color[3] * stopOpacity],
                });
            }
            continue;
        }
        if (name === 'g') {
            const attrs = parseAttributes(body);
            transformStack.push(transform);
            transform = multiplyTransform(transform, parseTransform(attrs.transform));
            continue;
        }
        if (name !== 'rect' && name !== 'circle' && name !== 'ellipse' && name !== 'path' && name !== 'polygon') continue;
        const attrs = parseAttributes(body);
        const shapes = [];
        if (name === 'rect') {
            const x = parseNumber(attrs.x, 0), y = parseNumber(attrs.y, 0);
            const w = parseNumber(attrs.width, 0), h = parseNumber(attrs.height, 0);
            if (w > 0 && h > 0) {
                const rx = parseNumber(attrs.rx, 0);
                const ry = parseNumber(attrs.ry, rx);
                shapes.push(roundedRectPoints(x, y, w, h, rx, ry));
            }
        } else if (name === 'circle') {
            const r = parseNumber(attrs.r, 0);
            if (r > 0) shapes.push(ellipsePoints(parseNumber(attrs.cx, 0), parseNumber(attrs.cy, 0), r, r));
        } else if (name === 'ellipse') {
            const rx = parseNumber(attrs.rx, 0), ry = parseNumber(attrs.ry, 0);
            if (rx > 0 && ry > 0) shapes.push(ellipsePoints(parseNumber(attrs.cx, 0), parseNumber(attrs.cy, 0), rx, ry));
        } else if (name === 'polygon') {
            const nums = String(attrs.points || '').trim().split(/[\s,]+/).map(parseFloat).filter(Number.isFinite);
            const points = [];
            for (let i = 0; i + 1 < nums.length; i += 2) points.push([nums[i], nums[i + 1]]);
            if (points.length >= 3) shapes.push(points);
        } else {
            for (const sub of parsePathData(attrs.d || '')) {
                if (sub.points.length >= 2) shapes.push(sub.points);
            }
        }
        if (!shapes.length) continue;
        const localTransform = parseTransform(attrs.transform);
        rawOps.push({
            shapes,
            matrix: multiplyTransform(transform, localTransform),
            fillValue: styleValue(attrs, 'fill') === undefined ? 'black' : styleValue(attrs, 'fill'),
            strokeValue: styleValue(attrs, 'stroke'),
            fillRule: (styleValue(attrs, 'fill-rule') || 'nonzero').trim() === 'evenodd' ? 'evenodd' : 'nonzero',
            opacity: parseNumber(styleValue(attrs, 'opacity'), 1),
            fillOpacity: parseNumber(styleValue(attrs, 'fill-opacity'), 1),
            strokeOpacity: parseNumber(styleValue(attrs, 'stroke-opacity'), 1),
            strokeWidth: parseNumber(styleValue(attrs, 'stroke-width'), 1),
        });
    }

    const vb = viewBox || [0, 0, rootWidth, rootHeight];
    const vbW = vb[2] > 0 ? vb[2] : size;
    const vbH = vb[3] > 0 ? vb[3] : size;
    const scale = Math.min(size / vbW, size / vbH);
    const offsetX = (size - vbW * scale) / 2 - vb[0] * scale;
    const offsetY = (size - vbH * scale) / 2 - vb[1] * scale;
    const base = [scale, 0, 0, scale, offsetX, offsetY];

    const raster = createRaster(size);
    for (const op of rawOps) {
        const pixelMatrix = multiplyTransform(base, op.matrix);
        const polygons = op.shapes.map((points) => transformPoints(pixelMatrix, points));
        const fillPaint = resolvePaint(op.fillValue, gradients, pixelMatrix);
        const strokePaint = resolvePaint(op.strokeValue, gradients, pixelMatrix);
        const matrixScale = Math.sqrt(Math.abs(pixelMatrix[0] * pixelMatrix[3] - pixelMatrix[1] * pixelMatrix[2]));
        if (fillPaint) fillPolygons(raster, polygons, fillPaint, op.fillRule, op.opacity * op.fillOpacity);
        if (strokePaint && strokePaint.type === 'solid') {
            strokePolygons(raster, polygons, strokePaint.color, op.strokeWidth * matrixScale, op.opacity * op.strokeOpacity);
        }
    }

    const rgba = new Uint8Array(size * size * 4);
    const p = raster.pixels;
    for (let i = 0; i < size * size; i++) {
        const a = p[i * 4 + 3];
        if (a <= 0) continue;
        const inv = 1 / a;
        rgba[i * 4] = Math.max(0, Math.min(255, Math.round(p[i * 4] * inv * 255)));
        rgba[i * 4 + 1] = Math.max(0, Math.min(255, Math.round(p[i * 4 + 1] * inv * 255)));
        rgba[i * 4 + 2] = Math.max(0, Math.min(255, Math.round(p[i * 4 + 2] * inv * 255)));
        rgba[i * 4 + 3] = Math.max(0, Math.min(255, Math.round(a * 255)));
    }
    return encodePng(size, size, rgba);
}

// ---------- ICO -> PNG (for macOS, where NSImage cannot read ICO) ----------

function pngFromIco(buffer) {
    if (!buffer || buffer.length < 6) return null;
    if (buffer.readUInt16LE(0) !== 0 || buffer.readUInt16LE(2) !== 1) return null;
    const count = buffer.readUInt16LE(4);
    let best = null;
    for (let i = 0; i < count; i++) {
        const offset = 6 + i * 16;
        if (offset + 16 > buffer.length) break;
        const width = buffer[offset] || 256;
        const height = buffer[offset + 1] || 256;
        const bytes = buffer.readUInt32LE(offset + 8);
        const dataOffset = buffer.readUInt32LE(offset + 12);
        if (bytes === 0 || dataOffset + bytes > buffer.length) continue;
        const score = width * height;
        if (!best || score > best.score) best = { width, height, bytes, dataOffset, score };
    }
    if (!best) return null;
    const data = buffer.subarray(best.dataOffset, best.dataOffset + best.bytes);
    if (data.length >= 8 && data[0] === 0x89 && data[1] === 0x50 && data[2] === 0x4e && data[3] === 0x47) {
        return Buffer.from(data);
    }
    if (data.length < 40) return null;
    const headerSize = data.readUInt32LE(0);
    if (headerSize < 40 || headerSize > data.length) return null;
    const w = data.readInt32LE(4);
    const h = Math.abs(data.readInt32LE(8)) / 2;
    const bitCount = data.readUInt16LE(14);
    const compression = data.readUInt32LE(16);
    if (!Number.isFinite(w) || !Number.isFinite(h) || w <= 0 || h <= 0) return null;
    if ((bitCount !== 32 && bitCount !== 24) || compression !== 0) return null;
    const rowBytes = ((w * bitCount + 31) >> 5) << 2;
    if (headerSize + rowBytes * h > data.length) return null;
    const maskOffset = headerSize + rowBytes * h;
    const maskRowBytes = ((w + 31) >> 5) << 2;
    const rgba = new Uint8Array(w * h * 4);
    let anyAlpha = false;
    for (let y = 0; y < h; y++) {
        const srcRow = headerSize + (h - 1 - y) * rowBytes;
        const maskRow = maskOffset + (h - 1 - y) * maskRowBytes;
        for (let x = 0; x < w; x++) {
            const di = (y * w + x) * 4;
            if (bitCount === 32) {
                const si = srcRow + x * 4;
                rgba[di] = data[si + 2];
                rgba[di + 1] = data[si + 1];
                rgba[di + 2] = data[si];
                rgba[di + 3] = data[si + 3];
                if (data[si + 3] !== 0) anyAlpha = true;
            } else {
                const si = srcRow + x * 3;
                rgba[di] = data[si + 2];
                rgba[di + 1] = data[si + 1];
                rgba[di + 2] = data[si];
                let transparent = false;
                if (maskRow + (x >> 3) < data.length) {
                    transparent = ((data[maskRow + (x >> 3)] >> (7 - (x & 7))) & 1) === 1;
                }
                rgba[di + 3] = transparent ? 0 : 255;
            }
        }
    }
    if (bitCount === 32 && !anyAlpha) {
        for (let i = 3; i < rgba.length; i += 4) rgba[i] = 255;
    }
    return encodePng(w, h, rgba);
}

// ---------- public API ----------

function resolveIconInput(iconPath, entryDir) {
    if (!iconPath || typeof iconPath !== 'string') return null;
    if (path.isAbsolute(iconPath)) return fs.existsSync(iconPath) ? iconPath : null;
    const bases = [process.cwd()];
    if (entryDir) {
        bases.push(entryDir);
        bases.push(path.dirname(entryDir));
    }
    for (const base of bases) {
        const candidate = path.resolve(base, iconPath);
        if (fs.existsSync(candidate)) return candidate;
    }
    return null;
}

function writeIconCache(png, sourcePath) {
    const hash = crypto.createHash('sha1').update(png).digest('hex').slice(0, 16);
    const dir = path.join(os.tmpdir(), 'elit-icon-cache');
    const target = path.join(dir, hash + '.png');
    try {
        if (!fs.existsSync(target)) {
            fs.mkdirSync(dir, { recursive: true });
            const temp = target + '.' + process.pid + '.tmp';
            fs.writeFileSync(temp, png);
            fs.renameSync(temp, target);
        }
        return target;
    } catch {
        try {
            const fallback = path.join(os.tmpdir(), 'elit-icon-' + path.basename(sourcePath, path.extname(sourcePath)) + '-' + hash + '.png');
            fs.writeFileSync(fallback, png);
            return fallback;
        } catch {
            return null;
        }
    }
}

function normalizeDesktopIcon(iconPath, options) {
    const opts = options || {};
    const resolved = resolveIconInput(iconPath, opts.entryDir);
    if (!resolved) return null;
    const ext = path.extname(resolved).toLowerCase();
    try {
        if (ext === '.svg') {
            const text = fs.readFileSync(resolved, 'utf8');
            const png = renderSvgToPng(text, opts.size || 256);
            return writeIconCache(png, resolved) || resolved;
        }
        if (ext === '.ico' && process.platform === 'darwin') {
            const png = pngFromIco(fs.readFileSync(resolved));
            if (png) return writeIconCache(png, resolved) || resolved;
        }
    } catch {
        return resolved;
    }
    return resolved;
}

module.exports = {
    encodePng,
    normalizeDesktopIcon,
    pngFromIco,
    renderSvgToPng,
};
