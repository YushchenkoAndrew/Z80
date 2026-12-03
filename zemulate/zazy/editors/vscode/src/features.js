'use strict';
/**
 * Editor features on top of the indexer. Pure JS: positions are {line, col} (0 based) or offsets,
 * files are plain paths, all file system access goes through `host`.
 *
 * host = {
 *   readFile(path) -> string | null,
 *   exists(path)   -> boolean,
 *   includeDirs    -> string[]            // -I folders
 *   libDirs        -> string[]            // where zazy.zh lives (bundled copy last)
 *   asmFiles()     -> string[]            // every .z80 file of the workspace (labels for go to definition)
 *   listDir(path)  -> string[] | null     // for #include completion
 *   stdlib         -> boolean             // implicit zazy.zh
 * }
 */
const path = require('path');
const { indexSource, indexAsm, BUILTIN_TYPES, QUALIFIERS, KEYWORDS } = require('./indexer');
const data = require('./data');

const GLOBAL_KINDS = new Set(['function', 'variable', 'macro', 'enumConst', 'typedef', 'struct', 'enum']);

function offsetOf(text, line, col) {
  let off = 0;
  for (let l = 0; l < line; l++) { const nl = text.indexOf('\n', off); if (nl < 0) return text.length; off = nl + 1; }
  return Math.min(off + col, text.length);
}
function posOf(text, off) {
  let line = 0, last = -1;
  for (let i = text.indexOf('\n'); i >= 0 && i < off; i = text.indexOf('\n', i + 1)) { line++; last = i; }
  return { line, col: off - (last + 1) };
}

class Workspace {
  constructor(host) {
    this.host = host;
    this.overrides = new Map();
    this.cache = new Map();
    this.asmCache = new Map();
  }

  setText(file, text) { this.overrides.set(file, text); }
  clearText(file) { this.overrides.delete(file); }
  text(file) {
    if (this.overrides.has(file)) return this.overrides.get(file);
    try { return this.host.readFile(file); } catch (e) { return null; }
  }

  // ------------------------------------------------------------------------ includes
  resolveInclude(from, inc) {
    const tryPaths = [];
    if (!inc.angle) tryPaths.push(path.resolve(path.dirname(from), inc.spec));
    for (const d of this.host.includeDirs || []) tryPaths.push(path.resolve(d, inc.spec));
    for (const d of this.host.libDirs || []) tryPaths.push(path.resolve(d, inc.spec));
    if (inc.angle) tryPaths.push(path.resolve(path.dirname(from), inc.spec));
    for (const p of tryPaths) if (this.host.exists(p) || this.overrides.has(p)) return p;
    return null;
  }

  stdlibPath() {
    if (this.host.stdlib === false) return null;
    for (const d of this.host.libDirs || []) {
      const p = path.resolve(d, 'zazy.zh');
      if (this.host.exists(p)) return p;
    }
    return null;
  }

  isAsm(file) { return /\.(z80|asm|inc)$/i.test(file); }

  // ------------------------------------------------------------------------ indexes
  /** FileIndex of a .zz / .zh file; typedefs of the included files are known while parsing it */
  index(file, visiting = new Set()) {
    const text = this.text(file);
    if (text === null) return null;
    if (visiting.has(file)) return this.cache.get(file) ? this.cache.get(file).ix : null;
    visiting.add(file);

    const known = new Set();
    const deps = [];
    const quick = /^\s*#\s*include\s*(?:"([^"]*)"|<([^>]*)>)/gm;
    let m;
    const list = [];
    while ((m = quick.exec(text))) list.push({ spec: m[1] !== undefined ? m[1] : m[2], angle: m[1] === undefined });
    const std = this.stdlibPath();
    if (std && std !== file) list.push({ spec: std, angle: false, abs: true });
    for (const inc of list) {
      const p = inc.abs ? inc.spec : this.resolveInclude(file, inc);
      if (!p || this.isAsm(p) || p === file) continue;
      const sub = this.index(p, visiting);
      deps.push(p);
      if (sub) for (const t of sub.typedefs) known.add(t);
    }
    visiting.delete(file);

    const sig = [...known].sort().join(',');
    const c = this.cache.get(file);
    if (c && c.text === text && c.sig === sig) return c.ix;
    const ix = indexSource(text, known);
    ix.file = file;
    ix.text = text;
    this.cache.set(file, { text, sig, ix });
    return ix;
  }

  asmIndex(file) {
    const text = this.text(file);
    if (text === null) return [];
    const c = this.asmCache.get(file);
    if (c && c.text === text) return c.labels;
    const labels = indexAsm(text);
    this.asmCache.set(file, { text, labels });
    return labels;
  }

  /** the file itself, then everything it includes (transitively), stdlib last */
  closure(file) {
    const out = [];
    const seen = new Set();
    const visit = (f) => {
      if (seen.has(f)) return;
      seen.add(f);
      if (this.isAsm(f)) { out.push(f); return; }
      const ix = this.index(f);
      if (!ix) return;
      out.push(f);
      for (const inc of ix.includes) { const p = this.resolveInclude(f, inc); if (p) visit(p); }
    };
    visit(file);
    const std = this.stdlibPath();
    if (std) visit(std);
    return out;
  }

  /** every global-ish symbol visible from `file` */
  globals(file) {
    const res = [];
    for (const f of this.closure(file)) {
      if (this.isAsm(f)) continue;
      const ix = this.index(f);
      if (!ix) continue;
      for (const s of ix.symbols) if (GLOBAL_KINDS.has(s.kind) && s.global !== false) res.push(Object.assign({ file: f }, s));
    }
    return res;
  }

  allStructs(file) {
    const merged = {}, aliases = {};
    for (const f of this.closure(file)) {
      if (this.isAsm(f)) continue;
      const ix = this.index(f);
      if (!ix) continue;
      for (const k of Object.keys(ix.structs)) merged[k] = Object.assign({ file: f }, ix.structs[k]);
      Object.assign(aliases, ix.aliases);
    }
    return { structs: merged, aliases };
  }

  asmLabelsFor(file) {
    const files = new Set(this.closure(file).filter(f => this.isAsm(f)));
    // #include "x.z80" lines are skipped by the zazy indexer but followed here
    for (const f of this.closure(file)) {
      const ix = this.isAsm(f) ? null : this.index(f);
      if (!ix) continue;
      for (const inc of ix.includes) { const p = this.resolveInclude(f, inc); if (p && this.isAsm(p)) files.add(p); }
    }
    const res = [];
    for (const f of files) for (const l of this.asmIndex(f)) res.push(Object.assign({ file: f }, l));
    return res;
  }

  allAsmLabels(file) {
    const seen = new Set();
    const res = [];
    const add = (f) => { if (seen.has(f)) return; seen.add(f); for (const l of this.asmIndex(f)) res.push(Object.assign({ file: f }, l)); };
    for (const l of this.asmLabelsFor(file)) { seen.add(l.file); res.push(l); }
    for (const f of this.host.asmFiles ? this.host.asmFiles() : []) add(f);
    return res;
  }

  // ------------------------------------------------------------------------ scope
  visible(file, offset) {
    const ix = this.index(file);
    const out = new Map();
    for (const g of this.globals(file)) { if (!out.has(g.name) || (g.kind === 'function' && g.hasBody)) out.set(g.name, g); }
    if (ix) {
      let best = new Map();
      for (const s of ix.symbols) {
        if (s.scopeFrom === undefined || s.kind === 'label') continue;
        if (offset >= s.scopeFrom && offset <= (s.scopeTo === undefined ? Infinity : s.scopeTo)) {
          const prev = best.get(s.name);
          if (!prev || prev.scopeFrom <= s.scopeFrom) best.set(s.name, Object.assign({ file }, s));
        }
      }
      for (const [k, v] of best) out.set(k, v);
    }
    return out;
  }

  lookup(file, offset, name) {
    const v = this.visible(file, offset).get(name);
    return v || null;
  }

  // ------------------------------------------------------------------------ expression types
  structKeyOf(type, ctx) {
    let t = type, guard = 0;
    while (t && guard++ < 10) {
      t = t.replace(/\bconst\b/g, '').replace(/\[[^\]]*\]/g, '').replace(/\*/g, '').trim();
      const m = /^(?:struct\s+)?([A-Za-z_]\w*)$/.exec(t);
      if (!m) return null;
      if (ctx.structs[m[1]]) return m[1];
      t = ctx.aliases[m[1]];
    }
    return null;
  }

  static stripOne(type) {
    const t = type.trim();
    if (t.endsWith(']')) return t.replace(/\[[^\]]*\]\s*$/, '').trim();
    if (t.endsWith('*')) return t.slice(0, -1).trim();
    return t;
  }

  /** type of `a.b[2]->c` (text before the final accessor) or null */
  typeOfExpr(file, offset, expr) {
    const re = /^\s*([A-Za-z_]\w*)((?:\s*(?:\.|->)\s*[A-Za-z_]\w*|\s*\[[^\]]*\]|\s*\([^)]*\))*)\s*$/;
    const m = re.exec(expr);
    if (!m) return null;
    const base = this.lookup(file, offset, m[1]);
    if (!base) return null;
    const ctx = this.allStructs(file);
    let type = base.kind === 'function' ? base.ret : base.type;
    if (base.kind === 'typedef') return null;
    if (!type) return null;
    const steps = m[2].match(/(?:\.|->)\s*[A-Za-z_]\w*|\[[^\]]*\]|\([^)]*\)/g) || [];
    let afterCall = base.kind === 'function';
    for (const st of steps) {
      if (st[0] === '[') type = Workspace.stripOne(type);
      else if (st[0] === '(') { if (!afterCall) { /* calling a function pointer: unknown */ } afterCall = false; }
      else {
        const name = st.replace(/^(?:\.|->)\s*/, '');
        const key = this.structKeyOf(type, ctx);
        if (!key) return null;
        const f = ctx.structs[key].fields.find(x => x.name === name);
        if (!f) return null;
        type = f.type;
      }
    }
    return type;
  }

  fieldsOfType(file, type) {
    const ctx = this.allStructs(file);
    const key = this.structKeyOf(type, ctx);
    return key ? ctx.structs[key].fields.map(f => Object.assign({ file: ctx.structs[key].file }, f)) : null;
  }

  // ------------------------------------------------------------------------ words
  static wordAt(text, off) {
    let s = off, e = off;
    while (s > 0 && /\w/.test(text[s - 1])) s--;
    while (e < text.length && /\w/.test(text[e])) e++;
    if (s === e) return null;
    const prefixAt = s > 0 && text[s - 1] === '@';
    return { word: text.slice(s, e), start: s, end: e, label: prefixAt ? '@' + text.slice(s, e) : null, startLabel: prefixAt ? s - 1 : s };
  }

  /** `a.b->` before `off`: returns {expr, op} or null */
  static accessBefore(text, off) {
    let s = off;
    while (s > 0 && /\w/.test(text[s - 1])) s--;           // the partially typed member
    const before = text.slice(0, s);
    const m = /(\.|->)\s*$/.exec(before);
    if (!m) return null;
    const exprEnd = before.length - m[0].length;
    // walk back over identifier, [..], (..) and accessors
    let i = exprEnd;
    const stack = [];
    while (i > 0) {
      const ch = before[i - 1];
      if (ch === ']' || ch === ')') { stack.push(ch === ']' ? '[' : '('); i--; continue; }
      if (stack.length) { if (ch === stack[stack.length - 1]) stack.pop(); i--; continue; }
      if (/[\w.]/.test(ch) || (ch === '>' && before[i - 2] === '-') || (ch === '-' && before[i] === '>') || ch === ' ') { if (ch === '>') i -= 2; else i--; continue; }
      break;
    }
    return { expr: before.slice(i, exprEnd).trim(), op: m[1], prefix: text.slice(s, off) };
  }

  // ------------------------------------------------------------------------ context
  /** inside `asm { ... }` ? */
  asmBlockAt(ix, off) {
    for (const t of ix.tokens) if (t.t === 'asm' && off >= t.bodyOff && off <= t.end) return t;
    return null;
  }

  inCommentOrString(text, off) {
    const ls = text.lastIndexOf('\n', off - 1) + 1;
    const pre = text.slice(ls, off);
    let inStr = false, inChr = false;
    for (let i = 0; i < pre.length; i++) {
      const c = pre[i];
      if (inStr) { if (c === '\\') i++; else if (c === '"') inStr = false; continue; }
      if (inChr) { if (c === '\\') i++; else if (c === "'") inChr = false; continue; }
      if (c === '/' && pre[i + 1] === '/') return 'comment';
      if (c === '"') inStr = true;
      else if (c === "'") inChr = true;
    }
    if (inStr) return 'string';
    // block comment
    const open = text.lastIndexOf('/*', off - 1), close = text.lastIndexOf('*/', off - 1);
    if (open > close) return 'comment';
    return null;
  }

  // ------------------------------------------------------------------------ definition
  loc(sym) { return { file: sym.file, line: sym.line, col: sym.col, len: sym.len }; }

  definition(file, text, off) {
    this.setTextIfDifferent(file, text);
    const ix = this.index(file);
    if (!ix) return [];

    // #include "file"
    for (const inc of ix.includes) {
      const o = offsetOf(text, inc.line, inc.col);
      if (off >= o && off <= o + inc.len) {
        const p = this.resolveInclude(file, inc);
        return p ? [{ file: p, line: 0, col: 0, len: 0 }] : [];
      }
    }

    const w = Workspace.wordAt(text, off);
    if (!w) return [];

    // member access
    const acc = Workspace.accessBefore(text, w.start);
    if (acc && acc.expr) {
      const type = this.typeOfExpr(file, off, acc.expr);
      let fields = type ? this.fieldsOfType(file, type) : null;
      if (!fields) {                                           // unknown base: any field of that name
        fields = [];
        const ctx = this.allStructs(file);
        for (const k of Object.keys(ctx.structs)) for (const f of ctx.structs[k].fields) fields.push(Object.assign({ file: ctx.structs[k].file }, f));
      }
      const hit = fields.filter(f => f.name === w.word);
      if (hit.length) return dedupe(hit.map(f => this.loc(f)));
    }

    // goto label
    for (const s of ix.symbols) if (s.kind === 'label' && s.name === w.word && off >= s.scopeFrom && off <= s.scopeTo) return [this.loc(Object.assign({ file }, s))];

    // C symbol
    const sym = this.lookup(file, off, w.word);
    const inAsm = this.asmBlockAt(ix, off);
    if (sym && !(w.label && !inAsm)) {
      const all = this.globals(file).filter(g => g.name === sym.name && g.kind === sym.kind);
      if (sym.kind === 'function' && all.length > 1) {                         // definition first, declarations after
        all.sort((a, b) => (b.hasBody ? 1 : 0) - (a.hasBody ? 1 : 0));
        return dedupe(all.map(g => this.loc(g)));
      }
      return [this.loc(sym)];
    }

    // asm label: `CALL @HEX`, asm("@HEX"), _LCD_INIT ...
    const lbls = this.allAsmLabels(file);
    const names = [w.label, w.word, ...(w.start > 0 && /[._]/.test(text[w.start - 1]) ? [text[w.start - 1] + w.word] : [])].filter(Boolean);
    for (const n of names) {
      const hit = lbls.filter(l => l.name === n);
      if (hit.length) return dedupe(hit.map(l => this.loc(l)));
    }
    return [];
  }

  setTextIfDifferent(file, text) { if (text !== undefined && this.text(file) !== text) this.setText(file, text); }

  // ------------------------------------------------------------------------ hover
  hover(file, text, off) {
    this.setTextIfDifferent(file, text);
    const ix = this.index(file);
    if (!ix) return null;
    const w = Workspace.wordAt(text, off);
    if (!w) return null;
    const range = { start: w.start, end: w.end };

    if (this.inCommentOrString(text, off) === 'comment') return null;

    const acc = Workspace.accessBefore(text, w.start);
    let sym = null;
    if (acc && acc.expr) {
      const type = this.typeOfExpr(file, off, acc.expr);
      const fields = type ? this.fieldsOfType(file, type) : null;
      if (fields) sym = fields.find(f => f.name === w.word) || null;
    }
    if (!sym) sym = this.lookup(file, off, w.word);
    if (sym) return { range, markdown: this.describe(file, sym) };

    const kw = data.KEYWORD_DOCS[w.word];
    if (kw) return { range, markdown: '```zazy\n' + w.word + '\n```\n' + kw };

    const lbls = this.allAsmLabels(file);
    const name = w.label || w.word;
    const hit = lbls.find(l => l.name === name) || lbls.find(l => l.name === w.word);
    if (hit) return { range: { start: w.startLabel, end: w.end }, markdown: '```z80\n' + hit.name + (hit.kind === 'equ' ? '  ; ' + hit.detail : ':') + '\n```\n' + (hit.doc ? '```text\n' + hit.doc + '\n```\n' : '') + '*' + path.basename(hit.file) + ':' + (hit.line + 1) + '*' };

    const mn = w.word.toUpperCase();
    if (this.asmBlockAt(ix, off) && data.MNEMONIC_DOCS[mn]) return { range, markdown: '**' + mn + '** - ' + data.MNEMONIC_DOCS[mn] };
    return null;
  }

  describe(file, sym) {
    let md = '```zazy\n' + (sym.detail || sym.name) + '\n```\n';
    if (sym.kind === 'function' && sym.label) {
      md += '\nbound to asm label `' + sym.label + '`\n';
      const l = this.allAsmLabels(file).find(x => x.name === sym.label);
      if (l && l.doc) md += '\n```text\n' + l.doc + '\n```\n';
    }
    if (sym.doc) md += '\n' + sym.doc + '\n';
    if (sym.file) md += '\n*' + path.basename(sym.file) + ':' + (sym.line + 1) + '*';
    return md;
  }

  // ------------------------------------------------------------------------ completion
  complete(file, text, off) {
    this.setTextIfDifferent(file, text);
    const ix = this.index(file);
    const items = [];
    const ls = text.lastIndexOf('\n', off - 1) + 1;
    const pre = text.slice(ls, off);

    // #include "...
    let m = /^\s*#\s*include\s*(["<])([^">]*)$/.exec(pre);
    if (m) return this.includeCompletions(file, m[1] === '<', m[2]);
    // #directive
    m = /^\s*#\s*(\w*)$/.exec(pre);
    if (m) return data.DIRECTIVES.map(d => ({ label: d, kind: 'keyword', detail: 'preprocessor', insert: d.split(' ')[0] === 'include' ? 'include "$0"' : d, snippet: true }));

    const where = this.inCommentOrString(text, off);
    if (where === 'comment') return [];
    if (where === 'string') {
      // asm("@LA|
      if (/\basm\s*\(\s*"[^"]*$/.test(pre)) return this.asmLabelItems(file, '');
      return [];
    }

    // member access
    const acc = Workspace.accessBefore(text, off);
    if (acc && acc.expr) {
      const type = this.typeOfExpr(file, off, acc.expr);
      const fields = type ? this.fieldsOfType(file, type) : null;
      if (fields) return fields.map(f => ({ label: f.name, kind: 'field', detail: f.detail, doc: f.doc }));
      const ctx = this.allStructs(file);
      const seen = new Map();
      for (const k of Object.keys(ctx.structs)) for (const f of ctx.structs[k].fields) if (!seen.has(f.name)) seen.set(f.name, f);
      return [...seen.values()].map(f => ({ label: f.name, kind: 'field', detail: f.detail, doc: f.doc }));
    }

    const block = ix ? this.asmBlockAt(ix, off) : null;
    if (block) return this.asmCompletions(file, off, pre);

    // `{ name }` is only valid inside asm
    // normal code
    const vis = ix ? this.visible(file, off) : new Map();
    for (const s of vis.values()) items.push(this.symbolItem(s));
    for (const k of KEYWORDS) {
      if (BUILTIN_TYPES.has(k)) items.push({ label: k, kind: 'type', detail: data.KEYWORD_DOCS[k] ? data.KEYWORD_DOCS[k].replace(/`/g, '') : 'type', sort: '2' });
      else items.push({ label: k, kind: 'keyword', detail: 'keyword', doc: data.KEYWORD_DOCS[k], sort: '3' });
    }
    return items;
  }

  symbolItem(s) {
    const it = { label: s.name, detail: s.detail, doc: s.doc, sort: '1' };
    switch (s.kind) {
      case 'function': {
        it.kind = 'function';
        const ps = s.params || [];
        it.insert = ps.length ? s.name + '(' + ps.map((p, i) => '${' + (i + 1) + ':' + (p.name || 'arg' + (i + 1)) + '}').join(', ') + ')' : s.name + '()';
        it.snippet = true;
        break;
      }
      case 'macro':
        it.kind = 'macro';
        if (s.params) { it.insert = s.name + '(' + s.params.map((p, i) => '${' + (i + 1) + ':' + p + '}').join(', ') + ')'; it.snippet = true; }
        break;
      case 'variable': case 'local': case 'param': it.kind = 'variable'; it.sort = s.kind === 'variable' ? '1' : '0'; break;
      case 'enumConst': it.kind = 'enumMember'; break;
      case 'typedef': it.kind = 'type'; break;
      case 'struct': it.kind = 'struct'; it.insert = undefined; it.label = s.name; it.detail = s.detail; break;
      case 'enum': it.kind = 'enum'; break;
      default: it.kind = 'variable';
    }
    return it;
  }

  asmLabelItems(file, prefix) {
    return this.allAsmLabels(file).filter(l => l.kind === 'label' && !l.name.startsWith('.')).map(l => ({
      label: l.name, kind: 'label', detail: path.basename(l.file) + ':' + (l.line + 1), doc: l.doc ? '```text\n' + l.doc + '\n```' : '', sort: '1',
    }));
  }

  asmCompletions(file, off, pre) {
    const items = [];
    // inside {  } : C names
    if (/\{\s*\w*$/.test(pre)) {
      const ix = this.index(file);
      for (const s of this.visible(file, off).values()) {
        if (['variable', 'local', 'param', 'function'].includes(s.kind)) items.push({ label: s.name, kind: s.kind === 'function' ? 'function' : 'variable', detail: s.detail, sort: '0', insert: s.name });
      }
      return items;
    }
    const word = /([@\w.]*)$/.exec(pre)[1];
    const firstOnLine = /^\s*[@.\w]*$/.test(pre);
    const afterJump = /\b(?:CALL|JP|JR|DJNZ)\b[^,]*,?\s*[@\w.]*$/i.test(pre);
    if (firstOnLine) {
      for (const mn of data.MNEMONICS) items.push({ label: mn, kind: 'keyword', detail: data.MNEMONIC_DOCS[mn] || 'instruction', sort: '1' });
      for (const d of data.ASM_DIRECTIVES) items.push({ label: d, kind: 'keyword', detail: 'directive', sort: '2' });
    }
    for (const r of data.REGISTERS) items.push({ label: r, kind: 'variable', detail: 'register', sort: afterJump ? '3' : '2' });
    if (afterJump || word.startsWith('@') || word.startsWith('_') || firstOnLine === false) {
      for (const it of this.asmLabelItems(file, word)) { it.sort = afterJump ? '0' : '2'; items.push(it); }
    }
    return items;
  }

  includeCompletions(file, angle, partial) {
    const dirs = [];
    const base = path.dirname(file);
    const sub = partial.includes('/') ? partial.slice(0, partial.lastIndexOf('/') + 1) : '';
    if (!angle) dirs.push(path.resolve(base, sub));
    for (const d of this.host.includeDirs || []) dirs.push(path.resolve(d, sub));
    for (const d of this.host.libDirs || []) dirs.push(path.resolve(d, sub));
    const seen = new Set();
    const items = [];
    for (const d of dirs) {
      const names = this.host.listDir ? this.host.listDir(d) : null;
      if (!names) continue;
      for (const n of names) {
        const isDir = !/\.[A-Za-z0-9]+$/.test(n);
        if (!isDir && !/\.(zz|zh|z80|inc|asm)$/i.test(n)) continue;
        if (seen.has(n)) continue;
        seen.add(n);
        items.push({ label: n, kind: isDir ? 'folder' : 'file', detail: d });
      }
    }
    return items;
  }

  // ------------------------------------------------------------------------ signature help
  signature(file, text, off) {
    this.setTextIfDifferent(file, text);
    // find the unmatched '(' before the cursor
    let depth = 0, i = off - 1, commas = 0;
    for (; i >= 0; i--) {
      const c = text[i];
      if (c === ')' || c === ']') depth++;
      else if (c === '[') depth--;
      else if (c === '(') { if (depth === 0) break; depth--; }
      else if (c === ',' && depth === 0) commas++;
      else if ((c === ';' || c === '{' || c === '}') && depth === 0) return null;
    }
    if (i < 0) return null;
    let e = i;
    while (e > 0 && /\s/.test(text[e - 1])) e--;
    let s = e;
    while (s > 0 && /\w/.test(text[s - 1])) s--;
    const name = text.slice(s, e);
    if (!name || KEYWORDS.has(name)) return null;

    const sym = this.lookup(file, off, name);
    if (!sym) return null;
    if (sym.kind === 'function') {
      const ps = (sym.params || []).map(p => p.text);
      return { label: sym.name + '(' + ps.join(', ') + ')' + (sym.ret && sym.ret !== 'void' ? ' -> ' + sym.ret : ''), params: ps, active: Math.min(commas, Math.max(ps.length - 1, 0)), doc: sym.doc };
    }
    if (sym.kind === 'macro' && sym.params) {
      return { label: sym.name + '(' + sym.params.join(', ') + ')', params: sym.params, active: Math.min(commas, sym.params.length - 1), doc: sym.doc };
    }
    // function pointer variable: type text holds "(*)(params)"
    const fp = sym.type && /\(\*\)\s*\((.*)\)$/.exec(sym.type);
    if (fp) {
      const ps = fp[1].trim() === 'void' || !fp[1].trim() ? [] : fp[1].split(',').map(x => x.trim());
      return { label: sym.name + '(' + ps.join(', ') + ')', params: ps, active: Math.min(commas, Math.max(ps.length - 1, 0)), doc: sym.doc };
    }
    return null;
  }

  // ------------------------------------------------------------------------ outline
  documentSymbols(file) {
    const ix = this.index(file);
    if (!ix) return [];
    const out = [];
    for (const s of ix.symbols) {
      if (s.global === false || s.kind === 'local' || s.kind === 'param' || s.kind === 'label') continue;
      if (s.kind === 'field') continue;
      const item = { name: s.name, kind: s.kind, detail: s.detail, line: s.line, col: s.col, len: s.len, endLine: s.endLine !== undefined ? s.endLine : s.line, children: [] };
      if (s.kind === 'struct') {
        const st = ix.structs[s.name];
        if (st) item.children = st.fields.map(f => ({ name: f.name, kind: 'field', detail: f.detail, line: f.line, col: f.col, len: f.len, endLine: f.line, children: [] }));
      }
      out.push(item);
    }
    return out;
  }
}

function dedupe(locs) {
  const seen = new Set();
  return locs.filter(l => { const k = l.file + ':' + l.line + ':' + l.col; if (seen.has(k)) return false; seen.add(k); return true; });
}

/** `file:line:col: error|warning: text` lines printed by zazy */
function parseDiagnostics(output, baseDir, fallbackFile) {
  const res = [];
  const re = /^(.+?):(\d+):(\d+): (error|warning): (.*)$/;
  for (const line of output.split(/\r?\n/)) {
    const m = re.exec(line);
    if (!m) continue;
    const f = path.isAbsolute(m[1]) ? m[1] : path.resolve(baseDir, m[1]);
    res.push({ file: f || fallbackFile, line: Math.max(0, parseInt(m[2], 10) - 1), col: Math.max(0, parseInt(m[3], 10) - 1), severity: m[4], message: m[5] });
  }
  return res;
}

module.exports = { Workspace, parseDiagnostics, offsetOf, posOf };
