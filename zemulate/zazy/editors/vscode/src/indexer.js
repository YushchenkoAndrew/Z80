'use strict';
/**
 * Lightweight indexer for zazy sources: finds functions, variables, parameters, locals, structs,
 * enums, typedefs, macros and #includes together with their positions. It is not a full parser,
 * it only has to be good enough for completion / go to definition / hover.
 * No dependency on VS Code, everything is plain JS.
 */

const BUILTIN_TYPES = new Set(['void', 'uint8_t', 'int8_t', 'uint16_t', 'int16_t', 'float_16t', 'float_24t', 'char', 'short', 'int']);
const QUALIFIERS = new Set(['static', 'extern', 'const', 'typedef', 'auto', 'naked', 'interrupt', 'volatile', 'inline']);
const KEYWORDS = new Set([
  'if', 'else', 'while', 'do', 'for', 'switch', 'case', 'default', 'break', 'continue', 'return', 'goto', 'sizeof',
  'struct', 'union', 'enum', 'asm', '__at', ...BUILTIN_TYPES, ...QUALIFIERS,
]);

// ------------------------------------------------------------------------------------------- tokenizer
/** Splits the text into tokens; preprocessor lines are removed (and returned separately). */
function tokenize(text) {
  const directives = [];
  const toks = [];
  const problems = [];                                   // unterminated comment / string / asm block: {line, col, len, message}
  const n = text.length;
  let i = 0, line = 0, lineStart = 0;
  let atLineStart = true;

  const push = (t, v, start, endOff, l, c) => toks.push({ t, v, off: start, end: endOff, line: l, col: c });

  while (i < n) {
    const ch = text[i];
    if (ch === '\n') { i++; line++; lineStart = i; atLineStart = true; continue; }
    if (ch === ' ' || ch === '\t' || ch === '\r') { i++; continue; }

    // comments
    if (ch === '/' && text[i + 1] === '/') { while (i < n && text[i] !== '\n') i++; continue; }
    if (ch === '/' && text[i + 1] === '*') {
      const cl = line, cc = i - lineStart;
      i += 2;
      while (i < n && !(text[i] === '*' && text[i + 1] === '/')) { if (text[i] === '\n') { line++; lineStart = i + 1; } i++; }
      if (i >= n) problems.push({ line: cl, col: cc, len: 2, message: "unterminated comment: '/*' has no matching '*/'" });
      i += 2; continue;
    }

    // preprocessor line (with backslash continuation)
    if (ch === '#' && atLineStart) {
      const startOff = i, startLine = line, startCol = i - lineStart;
      let body = '';
      while (i < n) {
        if (text[i] === '\n') {
          if (body.endsWith('\\')) { body = body.slice(0, -1) + ' '; i++; line++; lineStart = i; continue; }
          break;
        }
        body += text[i]; i++;
      }
      directives.push({ text: body, line: startLine, col: startCol, off: startOff });
      continue;
    }
    atLineStart = false;

    const l = line, c = i - lineStart, start = i;

    if (/[A-Za-z_]/.test(ch)) {
      while (i < n && /\w/.test(text[i])) i++;
      const word = text.slice(start, i);
      if (word === 'asm') {                                   // asm { ... } raw block
        let j = i;
        while (j < n && /\s/.test(text[j])) j++;
        if (text[j] === '{') {
          let depth = 1; j++;
          const bodyStart = j;
          let bl = line, bls = lineStart;
          for (let k = i; k < j; k++) if (text[k] === '\n') { bl++; bls = k + 1; }
          while (j < n && depth > 0) {
            const d = text[j];
            if (d === ';') { while (j < n && text[j] !== '\n') j++; continue; }
            if (d === '"') { j++; while (j < n && text[j] !== '"' && text[j] !== '\n') j++; j++; continue; }
            if (d === '\n') { bl++; bls = j + 1; }
            if (d === '{') depth++;
            if (d === '}') depth--;
            j++;
          }
          if (depth > 0) problems.push({ line: l, col: c, len: 3, message: "unclosed 'asm {': the closing '}' is missing" });
          const tk = { t: 'asm', v: text.slice(bodyStart, j - 1), off: start, end: j, line: l, col: c, bodyOff: bodyStart };
          toks.push(tk);
          line = bl; lineStart = bls; i = j;
          continue;
        }
      }
      push('id', word, start, i, l, c);
      continue;
    }
    const prevTok = toks[toks.length - 1];
    const leadingDot = ch === '.' && /[0-9]/.test(text[i + 1] || '') && !(prevTok && (prevTok.t === 'id' || prevTok.t === 'num' || (prevTok.t === 'op' && (prevTok.v === ')' || prevTok.v === ']'))));
    if (/[0-9]/.test(ch) || leadingDot) {
      if (leadingDot) i++;
      // 12, 0x1F, 1.5, 1.0e-3, 2.5h, 3f
      const hex = ch === '0' && /[xX]/.test(text[i + 1] || '');
      while (i < n) {
        const c = text[i];
        if (/\w/.test(c)) i++;
        else if (c === '.' && /[0-9]/.test(text[i + 1] || '')) i++;
        else if (!hex && (c === '+' || c === '-') && /[eE]/.test(text[i - 1]) && /[0-9]/.test(text[i + 1] || '')) i++;
        else break;
      }
      push('num', text.slice(start, i), start, i, l, c);
      continue;
    }
    if (ch === '"') {
      i++;
      while (i < n && text[i] !== '"' && text[i] !== '\n') { if (text[i] === '\\') i++; i++; }
      if (text[i] !== '"') problems.push({ line: l, col: c, len: Math.max(1, Math.min(i, n) - start), message: 'unterminated string: the closing " is missing' });
      i++;
      push('str', text.slice(start, i), start, i, l, c);
      continue;
    }
    if (ch === "'") {
      i++;
      while (i < n && text[i] !== "'" && text[i] !== '\n') { if (text[i] === '\\') i++; i++; }
      if (text[i] !== "'") problems.push({ line: l, col: c, len: Math.max(1, Math.min(i, n) - start), message: "unterminated character constant: the closing ' is missing" });
      i++;
      push('chr', text.slice(start, i), start, i, l, c);
      continue;
    }
    i++;
    push('op', ch, start, i, l, c);
  }
  return { toks, directives, problems };
}

// ------------------------------------------------------------------------------------------- helpers
function docAbove(lines, line) {
  const out = [];
  for (let k = line - 1; k >= 0; k--) {
    const t = lines[k].trim();
    if (t.startsWith('//')) out.unshift(t.replace(/^\/\/+\s?/, ''));
    else if (t.endsWith('*/')) {                              // block comment
      const block = [];
      for (; k >= 0; k--) {
        block.unshift(lines[k].replace(/^\s*\/?\*+\/?\s?/, '').replace(/\s*\*\/\s*$/, ''));
        if (lines[k].includes('/*')) break;
      }
      out.unshift(...block);
      break;
    } else break;
  }
  const trailing = /\/\/\s?(.*)$/.exec(lines[line] || '');
  if (!out.length && trailing) out.push(trailing[1]);
  return out.join('\n').trim();
}

function joinType(parts) {
  let s = '';
  for (const p of parts) {
    if (p === '*') s += '*';
    else s += (s && !s.endsWith('*') ? ' ' : '') + p;
  }
  return s;
}

// ------------------------------------------------------------------------------------------- indexer
/**
 * @param {string} text
 * @param {Set<string>} knownTypedefs typedef names coming from included files
 * @returns FileIndex
 */
function indexSource(text, knownTypedefs = new Set()) {
  const lines = text.split('\n');
  const { toks, directives } = tokenize(text);
  const symbols = [];
  const includes = [];
  const typedefs = new Set(knownTypedefs);
  const structs = {};                  // key (tag or typedef name) -> {fields:[symbol]}
  const aliases = {};                  // typedef name -> type text

  // ---- directives
  for (const d of directives) {
    let m = /^#\s*include\s*(?:"([^"]*)"|<([^>]*)>)/.exec(d.text);
    if (m) {
      const spec = m[1] !== undefined ? m[1] : m[2];
      const at = d.text.indexOf(spec);
      includes.push({ spec, angle: m[1] === undefined, line: d.line, col: d.col + at, len: spec.length });
      continue;
    }
    m = /^#\s*define\s+([A-Za-z_]\w*)(\(([^)]*)\))?\s*(.*)$/.exec(d.text);
    if (m) {
      const col = d.col + d.text.indexOf(m[1], d.text.indexOf('define') + 6);
      symbols.push({
        name: m[1], kind: 'macro', line: d.line, col, len: m[1].length,
        detail: '#define ' + m[1] + (m[2] || '') + (m[4] ? ' ' + m[4].trim() : ''),
        params: m[3] ? m[3].split(',').map(s => s.trim()).filter(Boolean) : null,
        doc: docAbove(lines, d.line), global: true,
      });
    }
  }

  // ---- declarations
  let i = 0;
  const N = toks.length;
  const isId = (k, v) => k < N && toks[k].t === 'id' && (v === undefined || toks[k].v === v);
  const isOp = (k, v) => k < N && toks[k].t === 'op' && toks[k].v === v;

  function matching(k, open, close) {                         // index of the token closing the one at k
    let depth = 0;
    for (; k < N; k++) {
      if (isOp(k, open)) depth++;
      else if (isOp(k, close) && --depth === 0) return k;
    }
    return N - 1;
  }

  function isTypeStart(k) {
    if (!isId(k)) return false;
    const v = toks[k].v;
    return BUILTIN_TYPES.has(v) || QUALIFIERS.has(v) || v === 'struct' || v === 'union' || v === 'enum' || (typedefs.has(v) && !(isOp(k + 1, '(') ));
  }

  function mk(kind, tok, extra) {
    return Object.assign({ name: tok.v, kind, line: tok.line, col: tok.col, len: tok.v.length, doc: '' }, extra);
  }

  /** `scope`: {global:boolean, from, to} for locals; `owner` for fields. Returns index after the declaration or -1 */
  function declaration(k, ctx) {
    const start = k;
    const quals = [];
    const typeParts = [];
    let structKey = null;

    while (isId(k) && QUALIFIERS.has(toks[k].v)) { quals.push(toks[k].v); k++; }
    if (!isId(k)) return -1;
    const t = toks[k].v;

    if (t === 'struct' || t === 'union' || t === 'enum') {
      typeParts.push(...quals.filter(q => q === 'const'), t);
      k++;
      let tag = null;
      if (isId(k) && !isOp(k, '{')) { tag = toks[k].v; typeParts.push(tag); const tagTok = toks[k]; k++;
        if (isOp(k, '{') || (!isOp(k, '{') && false)) {}
        ctx._tagTok = tagTok;
      }
      if (isOp(k, '{')) {
        const close = matching(k, '{', '}');
        const key = tag || ('<anon@' + toks[k].line + '>');
        if (t === 'struct' || t === 'union') {
          structs[key] = { fields: [], tag: key };
          const tagTok = ctx._tagTok;
          if (tag && tagTok) symbols.push(mk('struct', tagTok, { detail: t + ' ' + tag, doc: docAbove(lines, tagTok.line), global: ctx.global !== false, endLine: toks[close].line }));
          let m = k + 1;
          while (m < close) {
            const e = declaration(m, { member: true, owner: key, global: false });
            m = e < 0 ? m + 1 : e;
          }
          structKey = key;
        } else {
          if (tag && ctx._tagTok) symbols.push(mk('enum', ctx._tagTok, { detail: 'enum ' + tag, doc: docAbove(lines, ctx._tagTok.line), global: true }));
          let m = k + 1, idx = 0;
          while (m < close) {
            if (isId(m)) {
              const nameTok = toks[m];
              let val = null;
              m++;
              if (isOp(m, '=')) {
                const vs = m + 1;
                while (m < close && !isOp(m, ',')) m++;
                val = text.slice(toks[vs].off, toks[m - 1].end);
              }
              symbols.push(mk('enumConst', nameTok, { detail: nameTok.v + (val ? ' = ' + val : ' = ' + idx), type: 'enum ' + (tag || ''), doc: docAbove(lines, nameTok.line), global: true }));
              idx++;
            }
            m++;
          }
        }
        k = close + 1;
        ctx._tagTok = null;
      }
      if ((t === 'struct' || t === 'union') && tag) structKey = structKey || tag;
    } else if (BUILTIN_TYPES.has(t) || typedefs.has(t)) {
      typeParts.push(...quals.filter(q => q === 'const'), t);
      k++;
      while (isId(k) && (toks[k].v === 'const')) k++;
    } else {
      return -1;
    }

    const isTypedef = quals.includes('typedef');
    const isExtern = quals.includes('extern');
    const isStatic = quals.includes('static');
    const baseType = joinType(typeParts);

    // `struct X;`  `enum { A, B };`  `union { uint8_t lo; uint16_t w; };` (unnamed, inside a struct: its fields are the struct's)
    if (isOp(k, ';')) {
      if (ctx.member && structKey && structKey.startsWith('<anon@') && structs[structKey] && structs[ctx.owner]) structs[ctx.owner].fields.push(...structs[structKey].fields);
      return k + 1;
    }

    // declarators
    for (;;) {
      let stars = 0;
      while (isOp(k, '*') || isId(k, 'const')) { if (isOp(k, '*')) stars++; k++; }
      let nameTok = null;
      let fnPtr = false;
      let fnPtrParams = null;

      if (isOp(k, '(') && isOp(k + 1, '*')) {                    // void (*name)(params)
        let m = k + 2;
        while (isOp(m, '*')) m++;
        if (isId(m)) nameTok = toks[m];
        fnPtr = true;
        const close = matching(k, '(', ')');
        k = close + 1;
        if (isOp(k, '[')) { while (isOp(k, '[')) k = matching(k, '[', ']') + 1; }
        if (isOp(k, '(')) { const pc = matching(k, '(', ')'); fnPtrParams = text.slice(toks[k].off, toks[pc].end); k = pc + 1; }
      } else if (isId(k) && !KEYWORDS.has(toks[k].v)) {
        nameTok = toks[k]; k++;
      } else {
        return k > start ? skipTo(k, ctx) : -1;
      }

      let type = baseType + (stars ? '*'.repeat(stars) : '');
      if (fnPtr) type = baseType + (stars ? '*'.repeat(stars) : '') + ' (*)' + (fnPtrParams || '(…)');

      // function
      if (!fnPtr && isOp(k, '(') && !ctx.member) {
        const open = k, close = matching(k, '(', ')');
        const params = parseParams(open, close, ctx);
        k = close + 1;
        let label = null;
        if (isId(k, 'asm') && isOp(k + 1, '(')) {                  // binding clause
          const bc = matching(k + 1, '(', ')');
          const m = /^\(\s*"([^"]*)"/.exec(text.slice(toks[k + 1].off, toks[bc].end));
          label = m ? m[1] : null;
          k = bc + 1;
        }
        const sig = (quals.length ? quals.filter(q => q !== 'const').join(' ') + ' ' : '') + type + ' ' + nameTok.v + '(' + params.map(p => p.text).join(', ') + ')';
        const fn = mk('function', nameTok, {
          detail: sig, ret: type, params: params, label, global: true, isExtern, isStatic,
          doc: docAbove(lines, nameTok.line), declTok: toks[start].line,
        });
        let bodyOpen = -1, bodyClose = -1;
        if (isOp(k, '{')) { bodyOpen = k; bodyClose = matching(k, '{', '}'); k = bodyClose + 1; }
        else if (isOp(k, ';')) k++;
        fn.hasBody = bodyOpen >= 0;
        symbols.push(fn);
        if (bodyOpen >= 0) {
          fn.bodyFrom = toks[bodyOpen].off; fn.bodyTo = toks[bodyClose].end; fn.endLine = toks[bodyClose].line;
          for (const p of params) if (p.name) symbols.push(Object.assign({}, p.sym, { scopeFrom: toks[bodyOpen].off, scopeTo: toks[bodyClose].end, kind: 'param', fn: nameTok.v }));
          body(bodyOpen, bodyClose, nameTok.v);
        }
        return k;
      }

      // arrays
      let arr = '';
      while (isOp(k, '[')) { const c = matching(k, '[', ']'); arr += text.slice(toks[k].off, toks[c].end).replace(/\s+/g, ''); k = c + 1; }
      const typeNoArr = type;
      type += arr;
      const shown = (name) => (fnPtr ? type.replace(' (*)', ' (*' + name + ')') : typeNoArr + ' ' + name + arr);

      // bit-field width: `uint8_t flag : 3;`
      if (ctx.member && isOp(k, ':')) { k++; while (k < N && !isOp(k, ',') && !isOp(k, ';') && !isOp(k, '}')) k++; }

      // __at(addr)
      let addr = null;
      if (isId(k, '__at') && isOp(k + 1, '(')) { const c = matching(k + 1, '(', ')'); addr = text.slice(toks[k + 1].off + 1, toks[c].off).trim(); k = c + 1; }

      // initializer: skip to , or ; at depth 0
      let hasInit = false;
      if (isOp(k, '=')) {
        hasInit = true;
        let depth = 0;
        while (k < N) {
          if (isOp(k, '{') || isOp(k, '(') || isOp(k, '[')) depth++;
          else if (isOp(k, '}') || isOp(k, ')') || isOp(k, ']')) depth--;
          else if (depth <= 0 && (isOp(k, ',') || isOp(k, ';'))) break;
          if (depth < 0) break;
          k++;
        }
      }

      if (isTypedef) {
        typedefs.add(nameTok.v);
        aliases[nameTok.v] = type;
        if (structKey) structs[nameTok.v] = structs[structKey] || { fields: [] };
        symbols.push(mk('typedef', nameTok, { detail: 'typedef ' + shown(nameTok.v), aliasOf: type, structKey: structKey, global: true, doc: docAbove(lines, nameTok.line) }));
      } else if (ctx.member) {
        const f = mk('field', nameTok, { detail: shown(nameTok.v), type, owner: ctx.owner, doc: docAbove(lines, nameTok.line) });
        symbols.push(f);
        if (structs[ctx.owner]) structs[ctx.owner].fields.push(f);
      } else {
        const sym = mk(ctx.global === false ? 'local' : 'variable', nameTok, {
          detail: (isStatic ? 'static ' : '') + (isExtern ? 'extern ' : '') + (quals.includes('const') && !type.startsWith('const') ? 'const ' : '') + shown(nameTok.v) + (addr ? ' __at(' + addr + ')' : ''),
          type, global: ctx.global !== false, isExtern, isStatic, hasInit, doc: docAbove(lines, nameTok.line),
        });
        if (ctx.global === false) { sym.scopeFrom = toks[start].off; sym.scopeTo = ctx.to; ctx.locals && ctx.locals.push(sym); }
        symbols.push(sym);
      }

      if (isOp(k, ',')) { k++; continue; }
      if (isOp(k, ';')) return k + 1;
      return k;
    }
  }

  function skipTo(k, ctx) { while (k < N && !isOp(k, ';') && !isOp(k, '{')) k++; return k < N && isOp(k, ';') ? k + 1 : k; }

  function parseParams(open, close, ctx) {
    const params = [];
    let k = open + 1;
    while (k < close) {
      let depth = 0, e = k;
      while (e < close && !(depth === 0 && isOp(e, ','))) { if (isOp(e, '(')) depth++; if (isOp(e, ')')) depth--; e++; }
      const part = toks.slice(k, e);
      if (part.length && !(part.length === 1 && part[0].v === 'void')) {
        const textOf = text.slice(part[0].off, part[part.length - 1].end).replace(/\s+/g, ' ');
        let nameTok = null;
        // function pointer parameter: (*name)
        for (let m = 0; m + 2 < part.length; m++) if (part[m].v === '(' && part[m + 1].v === '*' && part[m + 2].t === 'id') { nameTok = part[m + 2]; break; }
        if (!nameTok) {
          const ids = part.filter(t => t.t === 'id');
          const last = ids[ids.length - 1];
          const nonQual = ids.filter(t => !QUALIFIERS.has(t.v));
          const lastIsType = last && (BUILTIN_TYPES.has(last.v) || typedefs.has(last.v) || (part.findIndex(t => t === last) > 0 && /^(struct|enum)$/.test(part[part.findIndex(t => t === last) - 1].v)));
          if (last && !(lastIsType && nonQual.length <= 1) && !(nonQual.length === 2 && /^(struct|enum)$/.test(nonQual[0].v))) nameTok = last;
        }
        const type = nameTok ? textOf.replace(new RegExp('\\s*\\b' + nameTok.v + '\\b'), '').trim() : textOf;
        params.push({
          name: nameTok ? nameTok.v : '', text: textOf, type,
          sym: nameTok ? { name: nameTok.v, kind: 'param', line: nameTok.line, col: nameTok.col, len: nameTok.v.length, type, detail: type + ' ' + nameTok.v, doc: '' } : null,
        });
      }
      k = e + 1;
    }
    return params;
  }

  /** index of the last token of the statement starting at k (a braced block, an if / else chain, a loop, or up to ';') */
  function stmtEnd(k) {
    if (k >= N) return N - 1;
    if (isOp(k, '{')) return matching(k, '{', '}');
    if ((isId(k, 'if') || isId(k, 'while') || isId(k, 'for') || isId(k, 'switch')) && isOp(k + 1, '(')) {
      const e = stmtEnd(matching(k + 1, '(', ')') + 1);
      if (isId(k, 'if') && isId(e + 1, 'else')) return stmtEnd(e + 2);
      return e;
    }
    while (k < N - 1 && !isOp(k, ';')) { if (isOp(k, '(') || isOp(k, '[') || isOp(k, '{')) k = matching(k, toks[k].v, { '(': ')', '[': ']', '{': '}' }[toks[k].v]); k++; }
    return k;
  }

  /** statements of a function body: look for local declarations */
  function body(open, close, fnName) {
    const blocks = [];                                         // stack of {locals}
    const push = () => blocks.push({ locals: [] });
    const pop = (endOff) => { const b = blocks.pop(); for (const l of b.locals) l.scopeTo = endOff; };
    push();
    blocks[0].locals = [];
    let k = open + 1;
    let stmtStart = true;
    while (k < close) {
      if (isOp(k, '{')) { push(); k++; stmtStart = true; continue; }
      if (isOp(k, '}')) { if (blocks.length > 1) pop(toks[k].off); k++; stmtStart = true; continue; }
      if (isOp(k, ';')) { k++; stmtStart = true; continue; }
      if (isId(k, 'for') && isOp(k + 1, '(')) {                 // for (uint8_t i = 0; ...)
        const fc = matching(k + 1, '(', ')');
        let end = fc + 1;
        if (isOp(end, '{')) end = matching(end, '{', '}'); else { while (end < close && !isOp(end, ';')) end++; }
        const ctx = { global: false, to: toks[Math.min(end, N - 1)].end, locals: [] };
        const e = declaration(k + 2, ctx);
        k = k + 2 < fc && e > 0 ? Math.min(e, fc + 1) : k + 1;
        k = k <= fc ? fc + 1 : k;
        stmtStart = true;
        continue;
      }
      if (isId(k, 'if') && isOp(k + 1, '(') && isTypeStart(k + 2)) {   // if (const uint16_t x = f()) ...  x lives in the if and its else
        const fc = matching(k + 1, '(', ')');
        const end = stmtEnd(k);
        const ctx = { global: false, to: toks[Math.min(end, N - 1)].end, locals: [] };
        declaration(k + 2, ctx);
        k = fc + 1;
        stmtStart = true;
        continue;
      }
      if (stmtStart && isTypeStart(k)) {
        const cur = blocks[blocks.length - 1];
        const ctx = { global: false, to: toks[close].off, locals: cur.locals };
        const e = declaration(k, ctx);
        if (e > 0) { k = e; stmtStart = true; continue; }
      }
      if (isId(k, 'else') || isId(k, 'do')) { k++; stmtStart = true; continue; }
      if (isId(k) && isOp(k + 1, ':') && !isOp(k + 2, ':') && !['default'].includes(toks[k].v)) {      // goto label
        symbols.push(mk('label', toks[k], { detail: 'label ' + toks[k].v, scopeFrom: toks[open].off, scopeTo: toks[close].end, fn: fnName, doc: '' }));
        k += 2; stmtStart = true; continue;
      }
      stmtStart = false;
      if (isOp(k, ')') ) { k++; continue; }
      k++;
      // after `case X:` and `default:` a new statement starts
      if (isOp(k - 1, ':') ) stmtStart = true;
    }
    while (blocks.length) pop(toks[close].off);
  }

  while (i < N) {
    const e = declaration(i, { global: true });
    if (e > i) { i = e; continue; }
    if (toks[i].t === 'asm') { i++; continue; }
    // not a declaration (stray token, asm("...") at file level): skip it
    i++;
  }

  registerVars();
  const opt = optimizeScopes();
  return { symbols, includes, structs, aliases, typedefs, tokens: toks, directives, lineCount: lines.length, optScopes: opt.scopes, optFunctions: opt.functions };

  /** `#pragma reg IY` in front of a global variable: the variable lives in that register (no RAM) */
  function registerVars() {
    for (const d of directives) {
      const m = /^#\s*pragma\s+reg\s+(\w+)/i.exec(d.text);
      if (!m) continue;
      const v = symbols.filter(x => x.kind === 'variable' && x.global && x.line >= d.line).sort((a, b) => a.line - b.line || a.col - b.col)[0];
      if (!v) continue;
      v.reg = m[1].toUpperCase(); v.regLine = d.line;
      v.detail = '#pragma reg ' + v.reg + '\n' + v.detail;
    }
  }

  /**
   * `#pragma optimize O2` in front of a function (or, inside a body, in front of a statement) is for that one function / statement,
   * `optimize O2 on` ... `optimize O2 off` for everything in between (the older `N`, `push N`, `pop` spelling is understood too). Same rules as the compiler (src/Parser/Parser.h).
   * scopes: {kind: 'function' | 'statement' | 'region', level, pragmaLine, line, endLine, from, to, name?}
   * functions: every function with a body that has a level of its own: {name, level, via: 'pragma' | 'region', pragmaLine, line}
   */
  function optimizeScopes() {
    const scopes = [], functions = [];
    const fns = symbols.filter(s => s.kind === 'function' && s.hasBody).sort((a, b) => a.bodyFrom - b.bodyFrom);
    const dirs = directives.filter(d => /^#\s*pragma\s+optimize\b/.test(d.text)).sort((a, b) => a.off - b.off);
    const stack = [];
    const levelOf = w => w === 'default' ? null : /^O?[0-3]$/.test(w || '') ? +w.slice(-1) : undefined;   // undefined = not a level
    for (const d of dirs) {
      const w = d.text.replace(/^#\s*pragma\s+optimize\s*/, '').trim().split(/\s+/);
      const lv0 = levelOf(w[0]);
      if (w[0] === 'push' && levelOf(w[1]) !== undefined || lv0 !== undefined && w[1] === 'on' && w.length === 2) {     // `optimize O2 on` (or the old `push 2`)
        stack.push({ level: w[0] === 'push' ? levelOf(w[1]) : lv0, line: d.line, off: d.off });
      } else if (w[0] === 'pop' || lv0 !== undefined && w[1] === 'off' && w.length === 2) {                            // `optimize O2 off` (or the old `pop`)
        const r = stack.pop();
        if (r) scopes.push({ kind: 'region', level: r.level, pragmaLine: r.line, line: r.line, endLine: d.line, from: r.off, to: d.off });
      } else if (lv0 !== undefined && lv0 !== null && w.length === 1) {                                                  // `optimize O2`: the next function / statement
        let ti = toks.findIndex(t => t.off > d.off);
        if (ti < 0 || isOp(ti, '}')) continue;
        const t = toks[ti];
        const inFn = fns.find(f => f.bodyFrom <= t.off && t.off < f.bodyTo);
        if (inFn) {
          const e = Math.min(stmtEnd(ti), N - 1);
          scopes.push({ kind: 'statement', level: lv0, pragmaLine: d.line, line: t.line, endLine: toks[e].line, from: t.off, to: toks[e].end, fn: inFn.name });
        } else {
          const f = fns.find(x => x.declTok > d.line);
          if (f) scopes.push({ kind: 'function', level: lv0, pragmaLine: d.line, line: f.declTok, endLine: f.endLine, from: d.off, to: f.bodyTo, name: f.name });
        }
      }
    }
    for (const r of stack) scopes.push({ kind: 'region', level: r.level, pragmaLine: r.line, line: r.line, endLine: lines.length - 1, from: r.off, to: text.length, open: true });
    scopes.sort((a, b) => a.from - b.from);
    for (const f of fns) {
      const own = scopes.find(s => s.kind === 'function' && s.name === f.name && s.line === f.declTok);
      const inner = scopes.filter(s => s.kind === 'region' && s.level !== null && s.from < f.bodyFrom && f.bodyFrom < s.to).pop();
      const hit = own || inner;
      if (hit) {
        const rec = { name: f.name, level: hit.level, via: own ? 'pragma' : 'region', pragmaLine: hit.pragmaLine, line: f.declTok, endLine: f.endLine };
        functions.push(rec);
        f.optLevel = rec.level; f.optVia = rec.via; f.optLine = rec.pragmaLine;
      }
    }
    return { scopes, functions };
  }
}

// ------------------------------------------------------------------------------------------- asm files
/** Labels of a .z80 file: `@NAME:` `_NAME:` `.local:` plus the `;;` comment block above them */
function indexAsm(text) {
  const lines = text.split('\n');
  const labels = [];
  const re = /^\s*([@_.A-Za-z][\w@.]*)\s*:(?!:)/;
  for (let ln = 0; ln < lines.length; ln++) {
    const m = re.exec(lines[ln]);
    if (!m) continue;
    const doc = [];
    for (let k = ln - 1; k >= 0 && /^\s*;/.test(lines[k]); k--) doc.unshift(lines[k].replace(/^\s*;+\s?/, ''));
    const col = lines[ln].indexOf(m[1]);
    labels.push({ name: m[1], line: ln, col, len: m[1].length, doc: doc.join('\n').trim(), kind: 'label' });
  }
  const equ = /^\s*([A-Za-z_]\w*)\s+EQU\s+(.*?)\s*(?:;.*)?$/i;
  for (let ln = 0; ln < lines.length; ln++) {
    const m = equ.exec(lines[ln]);
    if (m) labels.push({ name: m[1], line: ln, col: lines[ln].indexOf(m[1]), len: m[1].length, doc: '', kind: 'equ', detail: m[1] + ' EQU ' + m[2] });
  }
  return labels;
}

module.exports = { tokenize, indexSource, indexAsm, BUILTIN_TYPES, QUALIFIERS, KEYWORDS };
