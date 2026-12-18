"use strict";

// Inline references in assembled output only. No rendering or I/O.
const punctuation = /[!-/:-@\x5b-\x60{-~]/;
const escaped = (s, i) => s[i] === "\\" && i + 1 < s.length && punctuation.test(s[i + 1]);
const unescape = s => s.replace(/\\([!-/:-@\x5b-\x60{-~])/g, "$1");

function destination(line, start) {
  let i = start;
  const space = () => { while (line[i] === " " || line[i] === "\t") i++; };
  space();
  const angle = line[i] === "<";
  if (angle) i++;
  const from = i;
  let depth = 0;
  while (i < line.length && i - from <= 8192) {
    const c = line[i];
    if (escaped(line, i)) { i += 2; continue; }
    if (angle ? c === ">" : (c === ")" && !depth) || /\s/.test(c)) break;
    if (c === "<" || c === ">") return;
    if (!angle && c === "(" && ++depth > 16) return;
    if (!angle && c === ")") depth--;
    i++;
  }
  if (depth || i === from || i - from > 8192) return;
  const url = unescape(line.slice(from, i));
  if (/[\s\\\x00-\x1f\x7f]/.test(url)) return;
  if (angle && line[i++] !== ">") return;
  const stop = i;
  space();
  if (i > stop && (line[i] === '"' || line[i] === "'" || line[i] === "(")) {
    const close = line[i] === "(" ? ")" : line[i];
    const title = ++i;
    while (i < line.length && line[i] !== close && i - title <= 1024) i += escaped(line, i) ? 2 : 1;
    if (i - title > 1024 || line[i++] !== close) return;
    space();
  }
  if (line[i] === ")") return [url, i + 1];
}

function* markdownLinks(text) {
  let fence = null;
  for (let start = 0; start < text.length;) {
    const end = text.indexOf("\n", start);
    const line = text.slice(start, end < 0 ? text.length : end);
    start = end < 0 ? text.length : end + 1;
    const marker = /^ {0,3}(\x60{3,}|~{3,})/.exec(line);
    if (fence) {
      if (marker && marker[1][0] === fence[0] && marker[1].length >= fence.length &&
          !line.slice(marker[0].length).trim()) fence = null;
      continue;
    }
    if (marker) { fence = marker[1]; continue; }
    if (!line.includes("](")) continue;
    const labels = [];
    for (let i = 0; i < line.length;) {
      if (escaped(line, i)) { i += 2; continue; }
      const c = line[i++];
      if (c === "\x60") {
        const from = i - 1;
        while (line[i] === c) i++;
        const ticks = line.slice(from, i);
        const close = line.indexOf(ticks, i);
        if (close < 0) break;
        i = close + ticks.length;
      } else if (c === "[") {
        if (labels.length === 16) labels.length = 0;
        labels.push(i);
      } else if (c === "]" && labels.length) {
        const from = labels.pop();
        if (line[i] !== "(" || i - from > 1025) continue;
        const result = destination(line, i + 1);
        if (!result) continue;
        yield [unescape(line.slice(from, i - 1)), result[0]];
        i = result[1];
        labels.length = 0;
      }
    }
  }
}

function sandboxName(url) {
  if (!url.startsWith("sandbox:/mnt/data/")) return;
  try {
    const path = decodeURIComponent(url.split(/[?#]/, 1)[0].slice("sandbox:/mnt/data/".length));
    if (!/[\\\x00-\x1f\x7f]/.test(path) && path.split("/").every(s => s && s !== "." && s !== "..")) {
      return path.split("/").at(-1);
    }
  } catch { /* Malformed percent encoding. */ }
}

module.exports = { markdownLinks, sandboxName };
