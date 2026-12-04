'use strict';
// A small syntax checker that needs no compiler: it runs on every keystroke and only reports what is certainly wrong
//   * unterminated comment / string / character / asm block
//   * unbalanced or crossed ( ) [ ] { }
//   * a missing ';' at the end of a line (conservative: only where the next line clearly starts a new statement)
//   * a function with more than 3 parameters (they travel in registers: A/HL, E/DE, C/BC)
// The compiler (zazy.diagnostics) still reports everything else (types, undeclared names, ...).

const { tokenize, KEYWORDS, BUILTIN_TYPES, QUALIFIERS } = require('./indexer');

const MAX_PARAMS = 3;
const CONTROL = new Set(['if', 'while', 'for', 'switch']);
const OPEN = { '(': ')', '[': ']', '{': '}' };
const CLOSE = { ')': '(', ']': '[', '}': '{' };

/** @returns {{line:number, col:number, len:number, message:string, severity:'error'|'warning'}[]} 0-based line / col */
function checkSyntax(text) {
  const { toks, problems } = tokenize(text);
  const out = problems.map(p => ({ line: p.line, col: p.col, len: p.len, message: p.message, severity: 'error' }));
  const stack = [];                              // {ch, tok, kind, ctrl}
  const closedControl = new Set();               // indexes of ')' that close an if / while / for / switch header
  let broken = problems.length > 0;              // after a lexical or bracket error the rest would only produce noise (a lost quote hides the brackets after it)

  const innermost = () => stack.length ? stack[stack.length - 1] : null;
  const nearestBrace = () => { for (let k = stack.length - 1; k >= 0; k--) if (stack[k].ch === '{') return stack[k]; return null; };

  for (let i = 0; i < toks.length; i++) {
    const tk = toks[i];

    if (!broken && i > 0 && tk.line > toks[i - 1].line) {                // ---- missing ';' at the end of the previous line
      const top = innermost();
      if ((!top || (top.ch === '{' && top.kind === 'block')) && endsStatement(toks, i - 1, closedControl, tk)) {
        const pv = toks[i - 1];
        out.push({ line: pv.line, col: pv.col, len: Math.max(1, pv.end - pv.off), message: "missing ';' (the next line starts a new statement)", severity: 'error' });
      }
    }

    if (tk.t !== 'op' || problems.length > 0) continue;
    if (OPEN[tk.v]) {
      let kind = null, ctrl = false;
      if (tk.v === '{') {
        const prev = toks[i - 1], prev2 = toks[i - 2];
        const parent = nearestBrace();
        if (prev && prev.t === 'op' && prev.v === '=') kind = 'init';
        else if (parent && (parent.kind === 'init' || parent.kind === 'enum')) kind = 'init';
        else if (prev && ((prev.t === 'id' && prev.v === 'enum') || (prev.t === 'id' && prev2 && prev2.t === 'id' && prev2.v === 'enum'))) kind = 'enum';
        else kind = 'block';
      } else if (tk.v === '(') {
        const prev = toks[i - 1];
        ctrl = !!(prev && prev.t === 'id' && CONTROL.has(prev.v));
      }
      if (tk.v === '(' && stack.length === 0 && problems.length === 0) checkParams(toks, i, out);
      stack.push({ ch: tk.v, tok: tk, kind, ctrl });
    } else if (CLOSE[tk.v]) {
      const top = innermost();
      if (!top) { out.push({ line: tk.line, col: tk.col, len: 1, message: "unexpected '" + tk.v + "': nothing is open", severity: 'error' }); broken = true; continue; }
      if (top.ch !== CLOSE[tk.v]) {
        out.push({ line: tk.line, col: tk.col, len: 1, message: "expected '" + OPEN[top.ch] + "' to close '" + top.ch + "' (opened on line " + (top.tok.line + 1) + "), found '" + tk.v + "'", severity: 'error' });
        broken = true;
        // recover: if the closer matches something deeper, drop everything above it, otherwise ignore this closer
        let k = stack.length - 1;
        while (k >= 0 && stack[k].ch !== CLOSE[tk.v]) k--;
        if (k >= 0) stack.length = k;
        continue;
      }
      if (tk.v === ')' && top.ctrl) closedControl.add(i);
      stack.pop();
    }
  }
  if (problems.length === 0) for (const o of stack) out.push({ line: o.tok.line, col: o.tok.col, len: 1, message: "unclosed '" + o.ch + "': the closing '" + OPEN[o.ch] + "' is missing", severity: 'error' });
  return out.sort((a, b) => a.line - b.line || a.col - b.col);
}


/** `type name ( params ) { | ; | asm`  at top level with more than MAX_PARAMS parameters: flag the name */
function checkParams(toks, open, out) {
  const name = toks[open - 1], before = toks[open - 2];
  if (!name || name.t !== 'id' || KEYWORDS.has(name.v) || !before) return;
  if (!(before.t === 'id' || (before.t === 'op' && before.v === '*'))) return;
  if (before.t === 'id' && (before.v === 'return' || before.v === 'sizeof')) return;
  let depth = 0, commas = 0, close = -1;
  for (let k = open; k < toks.length; k++) {
    const t = toks[k];
    if (t.t !== 'op') continue;
    if (t.v === '(' || t.v === '[' || t.v === '{') depth++;
    else if (t.v === ')' || t.v === ']' || t.v === '}') { depth--; if (depth === 0) { close = k; break; } }
    else if (t.v === ',' && depth === 1) commas++;
  }
  if (close < 0) return;
  const after = toks[close + 1];
  if (!after || !((after.t === 'op' && (after.v === '{' || after.v === ';')) || (after.t === 'id' && (after.v === 'asm' || QUALIFIERS.has(after.v))))) return;   // a definition or a declaration
  const inner = toks.slice(open + 1, close);
  if (inner.length === 0 || (inner.length === 1 && inner[0].v === 'void')) return;
  const n = commas + 1;
  if (n > MAX_PARAMS) {
    out.push({ line: name.line, col: name.col, len: name.v.length, message: "'" + name.v + "' has " + n + " parameters, at most " + MAX_PARAMS + " are passed in registers (pass a pointer to a struct instead)", severity: 'error' });
  }
}

/** does toks[p] end a statement that has no ';'?  `next` starts the following line */
function endsStatement(toks, p, closedControl, next) {
  const pv = toks[p];
  let ender = false, keywordEnder = null;
  if (pv.t === 'num' || pv.t === 'str' || pv.t === 'chr') ender = true;
  else if (pv.t === 'id') {
    if (pv.v === 'break' || pv.v === 'continue' || pv.v === 'return') keywordEnder = pv.v;
    else if (!KEYWORDS.has(pv.v) && !BUILTIN_TYPES.has(pv.v) && !QUALIFIERS.has(pv.v)) ender = true;
  } else if (pv.t === 'op') {
    if (pv.v === ']') ender = true;
    else if (pv.v === ')') ender = !closedControl.has(p);              // `if (x)` / `while (x)` / `for (...)` take a statement on the next line
  }
  if (!ender && !keywordEnder) return false;
  // the next line must clearly start a statement
  if (next.t === 'op') return next.v === '}';
  if (keywordEnder === 'return') return false;                          // `return` + value on the next line is legal
  if (next.t === 'asm') return true;
  if (next.t === 'id') {
    if (next.v === 'asm') { const after = toks[toks.indexOf(next) + 1]; return !(after && after.t === 'op' && after.v === '('); }   // extern f() \n asm("@X")
    return true;
  }
  return false;
}

module.exports = { checkSyntax };
