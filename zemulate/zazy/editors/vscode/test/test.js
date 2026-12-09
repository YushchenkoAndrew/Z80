'use strict';
const fs = require('fs');
const path = require('path');
const assert = require('assert');
const { Workspace, parseDiagnostics, offsetOf } = require('../src/features');

const fx = path.join(__dirname, 'fixtures', 'proj');
const res = path.join(__dirname, '..', 'resources');
const host = {
  readFile: p => { try { return fs.readFileSync(p, 'utf8'); } catch (e) { return null; } },
  exists: p => { try { return fs.statSync(p).isFile(); } catch (e) { return false; } },
  listDir: p => { try { return fs.readdirSync(p); } catch (e) { return null; } },
  includeDirs: [], libDirs: [res], stdlib: true,
  asmFiles: () => [path.join(fx, 'Lcd.z80')],
  zazyFiles: () => [path.join(fx, 'main.zz'), path.join(fx, 'util.zh')],
};
const ws = new Workspace(host);
const main = path.join(fx, 'main.zz');
const src = fs.readFileSync(main, 'utf8');
const at = (needle, nth = 0, delta = 1) => { let i = -1; for (let k = 0; k <= nth; k++) i = src.indexOf(needle, i + 1); assert(i >= 0, needle); return i + delta; };

let n = 0;
const t = (name, fn) => { try { fn(); n++; console.log('ok   ' + name); } catch (e) { console.log('FAIL ' + name + '\n     ' + (e.stack || e).split('\n').slice(0, 4).join('\n     ')); process.exitCode = 1; } };
const base = f => path.basename(f);

t('definition: function call -> definition first, then prototype', () => {
  const d = ws.definition(main, src, at('add(1', 0, 1));
  assert(d.length >= 1);
  assert.strictEqual(base(d[0].file), 'main.zz');
});
t('definition: local variable', () => {
  const d = ws.definition(main, src, at('origin.x = local', 0, 'origin.x = '.length + 1));
  assert.strictEqual(d.length, 1); assert.strictEqual(base(d[0].file), 'main.zz');
  assert.strictEqual(src.split('\n')[d[0].line].includes('uint8_t local'), true);
});
t('definition: global typed with typedef from include', () => {
  const d = ws.definition(main, src, at('origin.x', 0, 1));
  assert.strictEqual(src.split('\n')[d[0].line].includes('point_t origin'), true);
});
t('definition: struct member via typedef alias', () => {
  const d = ws.definition(main, src, at('origin.x', 0, 'origin.'.length));
  assert.strictEqual(base(d[0].file), 'util.zh');
  assert(fs.readFileSync(path.join(fx, 'util.zh'), 'utf8').split('\n')[d[0].line].includes('x;'));
});
t('definition: member through array element', () => {
  const d = ws.definition(main, src, at('pts[1].y', 0, 'pts[1].'.length));
  assert.strictEqual(base(d[0].file), 'util.zh');
});
t('definition: #include line', () => {
  const d = ws.definition(main, src, 12);
  assert.strictEqual(base(d[0].file), 'util.zh');
});
t('definition: library function from zazy.zh', () => {
  const d = ws.definition(main, src, at('lcd_putc2(r)', 0, 2));
  assert.strictEqual(base(d[0].file), 'util.zh');
});
t('definition: asm label inside asm block', () => {
  const d = ws.definition(main, src, at('@LCD_OUT', 0, 3));
  assert.strictEqual(base(d[0].file), 'Lcd.z80'); assert.strictEqual(d[0].line, 2);
});
t('definition: asm("@LABEL") string jumps into the .z80', () => {
  const u = path.join(fx, 'util.zh'); const us = fs.readFileSync(u, 'utf8');
  const d = ws.definition(u, us, us.indexOf('@LCD_OUT') + 3);
  assert.strictEqual(base(d[0].file), 'Lcd.z80');
});
t('reverse jump: asm label @add -> the C function', () => {
  const d = ws.zazyDefinitions('@add');
  assert(d.length >= 1); assert.strictEqual(base(d[0].file), 'main.zz');       // definition first, prototypes after
  assert(src.split('\n')[d[0].line].includes('uint16_t add(uint16_t a, uint16_t b) {'));
});
t('reverse jump: MAIN -> main(), _origin -> the global', () => {
  assert.strictEqual(src.split('\n')[ws.zazyDefinitions('MAIN')[0].line].includes('void main()'), true);
  assert.strictEqual(src.split('\n')[ws.zazyDefinitions('_origin')[0].line].includes('point_t origin'), true);
  assert.deepStrictEqual(ws.zazyDefinitions('@nothing_here'), []);
});
t('definition: stdlib binding resolves into the bundled header', () => {
  const d = ws.definition(main, src + '\nvoid z(){ puts("x"); }', src.length + 'void z(){ '.length + 3);
  assert(d.length && /zazy\.zh$/.test(d[0].file));
});

t('hover: function shows signature and doc', () => {
  const h = ws.hover(main, src, at('add(1', 0, 1));
  assert(h && /uint16_t add\(uint16_t a, uint16_t b\)/.test(h.markdown), h && h.markdown);
});
t('hover: asm label shows the ;; doc block', () => {
  const h = ws.hover(main, src, at('@LCD_OUT', 0, 3));
  assert(h && /Print the character in A/.test(h.markdown), h && h.markdown);
});
t('hover: keyword', () => {
  const h = ws.hover(main, src, at('uint8_t local', 0, 2));
  assert(h);
});

t('completion: member after dot', () => {
  const s2 = src.replace('origin.x = local;', 'origin.;');
  const off = s2.indexOf('origin.') + 7;
  const items = ws.complete(main, s2, off);
  assert.deepStrictEqual(items.map(i => i.label).sort(), ['x', 'y']);
});
t('completion: member after array element', () => {
  const s2 = src.replace('pts[1].y = 2;', 'pts[1].;');
  const items = ws.complete(main, s2, s2.indexOf('pts[1].') + 7);
  assert.deepStrictEqual(items.map(i => i.label).sort(), ['x', 'y']);
});
t('completion: identifiers, locals first, with call snippet', () => {
  const s2 = src.replace('lcd_putc2(r);', 'lc;');
  const items = ws.complete(main, s2, s2.indexOf('lc;') + 2);
  const f = items.find(i => i.label === 'lcd_putc2');
  assert(f && f.snippet && /lcd_putc2\(\$\{1:c\}\)/.test(f.insert), JSON.stringify(f));
  assert(items.find(i => i.label === 'local'));
  assert(items.find(i => i.label === 'while'));
  assert(items.find(i => i.label === 'uint8_t'));
});
t('completion: asm block offers mnemonics, registers and labels', () => {
  const s2 = src.replace('asm {\n    LD A,({local})\n    CALL @LCD_OUT\n  }', 'asm { \n  \n}');
  const items = ws.complete(main, s2, s2.indexOf('asm { \n') + 7 + 2);
  const l = items.map(i => i.label);
  assert(l.includes('LD') && l.includes('HL'), l.slice(0, 10).join());
});
t('completion: asm labels after CALL', () => {
  const s2 = src.replace('CALL @LCD_OUT', 'CALL @');
  const items = ws.complete(main, s2, s2.indexOf('CALL @') + 6);
  assert(items.find(i => i.label === '@LCD_OUT'), items.slice(0, 5).map(i => i.label).join());
});
t('completion: {var} placeholders list C variables', () => {
  const s2 = src.replace('({local})', '({lo})');
  const items = ws.complete(main, s2, s2.indexOf('({lo') + 4);
  assert(items.find(i => i.label === 'local'));
});
t('completion: #include paths', () => {
  const s2 = '#include "u';
  const items = ws.complete(main, s2, s2.length);
  assert(items.find(i => i.label === 'util.zh'));
});
t('completion: #pragma define is offered after #', () => {
  const s2 = '#pr';
  const items = ws.complete(main, s2, s2.length);
  assert(items.find(i => i.label === 'pragma define'));
});
t('completion: nothing inside comments', () => {
  const s2 = src + '\n// hel';
  assert.deepStrictEqual(ws.complete(main, s2, s2.length), []);
});

t('signature help: active parameter follows commas', () => {
  const s = ws.signature(main, src, at('add(1, 2)', 0, 'add(1, '.length));
  assert(s && s.params.length === 2 && s.active === 1 && /add\(uint16_t a, uint16_t b\)/.test(s.label), JSON.stringify(s));
  const s0 = ws.signature(main, src, at('add(1, 2)', 0, 'add('.length));
  assert.strictEqual(s0.active, 0);
});

t('outline: functions, struct with fields, typedef', () => {
  const o = ws.documentSymbols(path.join(fx, 'util.zh'));
  const names = o.map(x => x.name);
  assert(names.includes('Point') && names.includes('add') && names.includes('point_t'), names.join());
  assert.deepStrictEqual(o.find(x => x.name === 'Point').children.map(c => c.name), ['x', 'y']);
});

t('diagnostics parser', () => {
  const d = parseDiagnostics('foo.zz:3:7: error: undeclared identifier `x`\nnoise\n/abs/a.zh:1:1: warning: unused', '/w', 'foo.zz');
  assert.strictEqual(d.length, 2);
  assert.deepStrictEqual([d[0].line, d[0].col, d[0].severity], [2, 6, 'error']);
  assert.strictEqual(d[1].file, '/abs/a.zh');
});

// every real zazy source must index without exceptions and yield its functions
// the extension lives in editors/vscode of the zazy repository; the old layout had it next to the zazy folder
const casesDir = [path.join(__dirname, '..', '..', '..', 'tests', 'cases'), path.join(__dirname, '..', '..', 'zazy', 'tests', 'cases')].find(d => fs.existsSync(d)) || '';
if (fs.existsSync(casesDir)) {
  t('indexer survives the compiler test-suite', () => {
    let files = 0;
    for (const f of fs.readdirSync(casesDir).filter(x => /\.(zz|zh)$/.test(x))) {
      const p = path.join(casesDir, f);
      const ix = ws.index(p);
      assert(ix, f);
      if (/\.zz$/.test(f)) assert(ix.symbols.some(s => s.kind === 'function' && s.name === 'main'), f + ': no main');
      ws.documentSymbols(p);
      files++;
    }
    assert(files >= 22);
  });
}
t('float literals are single tokens, float types are builtin', () => {
  const { tokenize, BUILTIN_TYPES } = require('../src/indexer');
  const nums = tokenize('float_24t f = 1.0e-2h + 2.5 * x.y - 0x1E - .5;').toks.filter(k => k.t === 'num').map(k => k.v);

  assert.deepStrictEqual(nums, ['1.0e-2h', '2.5', '0x1E', '.5']);
  assert(BUILTIN_TYPES.has('float_24t') && BUILTIN_TYPES.has('float_16t'));
});
t('stdlib bindings of the math functions are indexed', () => {
  const ix = ws.index(path.join(res, 'zazy.zh'));
  const names = new Set(ix.symbols.map(s => s.name));
  for (const f of ['sin', 'pow', 'f24_atan2', 'f16_exp', 'ldexp', 'fmod', 'gcd16', 'stdin_get', 'stdin_listen']) assert(names.has(f), f);
});
t('stdlib in zazy/lib of a parent folder is found when only the bundled copy is configured (go to definition of a struct from zazy.zh)', () => {
  const root = path.join(__dirname, 'fixtures', 'proj2');
  const f = path.join(root, 'assets', 'zazy', 'main.zz');
  const text = fs.readFileSync(f, 'utf8');
  const ws2 = new Workspace(Object.assign({}, host, { libDirs: [res], bundledLib: res, includeDirs: [], zazyFiles: () => [] }));
  assert.strictEqual(ws2.stdlibPath(f), path.join(root, 'zazy', 'lib', 'zazy.zh'));
  const d = ws2.definition(f, text, text.indexOf('Stamp') + 2);
  assert.strictEqual(d.length, 1);
  assert.strictEqual(path.relative(root, d[0].file), path.join('zazy', 'lib', 'zazy.zh'));
  const d2 = ws2.definition(f, text, text.indexOf('time.hour') + 'time.'.length + 1);        // member of the struct from zazy.zh
  assert.strictEqual(path.relative(root, d2[0].file), path.join('zazy', 'lib', 'zazy.zh'));
});
t('rename / references: scopes, struct fields, prototypes, asm placeholders, stdlib names refused', () => {
  const root = path.join(__dirname, 'fixtures', 'proj3');
  const f = path.join(root, 'main.zz');
  const text = fs.readFileSync(f, 'utf8');
  const w3 = new Workspace(Object.assign({}, host, { libDirs: [path.join(root, 'zazy', 'lib')], bundledLib: '/nonexistent', includeDirs: [root], zazyFiles: () => [f, path.join(root, 'util.zh')] }));
  const refs = (needle, delta) => w3.references(f, text, text.indexOf(needle) + delta).map(r => path.basename(r.file) + ':' + (r.line + 1) + ':' + r.col);
  assert.deepStrictEqual(refs('counter2', 1), ['main.zz:5:10', 'main.zz:6:13', 'main.zz:8:16']);          // local, one use is an asm {counter2} placeholder
  assert.deepStrictEqual(refs('(uint8_t counter)', '(uint8_t '.length + 1), ['main.zz:3:21', 'main.zz:3:39']);  // the parameter is not the global
  assert.deepStrictEqual(refs('counter = bump', 1), ['main.zz:7:2', 'main.zz:7:17', 'util.zh:3:8']);          // the global, not the prototype parameter
  assert.deepStrictEqual(refs('origin.x', 'origin.'.length), ['main.zz:6:9', 'main.zz:9:14', 'util.zh:2:23']); // field, its declaration included
  const r = w3.rename(f, text, text.indexOf('counter2') + 1, 'seconds');
  assert.strictEqual(r.edits.length, 3);
  assert(w3.rename(f, text, text.indexOf('putc') + 1, 'x').error);                                           // declared in zazy.zh
  assert(w3.rename(f, text, text.indexOf('counter2') + 1, 'while').error);
  assert(w3.rename(f, text, text.indexOf('counter2') + 1, 'bump').error);                                    // already a global
});
t('built-in syntax check: certain mistakes only, no false positives on valid code', () => {
  const { checkSyntax } = require('../src/syntax');
  const msgs = src => checkSyntax(src).map(d => (d.line + 1) + ':' + d.col + ' ' + d.message.split(' ')[0] + ' ' + d.message.split(' ')[1]);
  const valid = 'struct P { uint8_t x; };\nuint8_t a[] = {\n 1,\n 2\n};\nenum { A, B\n};\nextern void g()\n  asm("@G");\nvoid f(uint8_t x)\n{\n  if (x)\n    x = 1;\n  else\n    x = 2;\n  for (;;)\n    x++;\n  while (x)\n    x--;\n  return\n    x;\n}\nvoid h() {\n  asm { LD A, 1 ; comment with ) and \n  }\n  uint8_t s[] = "a)b";\n  x = a\n    + b;\n}\n';
  assert.deepStrictEqual(checkSyntax(valid), []);
  assert.deepStrictEqual(msgs('void f() {\n  uint8_t x = 1\n  uint8_t y = 2;\n}\n'), ['2:14 missing \';\'']);
  assert.deepStrictEqual(msgs('void f() {\n  foo(1)\n  bar();\n}\n'), ['2:7 missing \';\'']);
  assert.deepStrictEqual(msgs('void f() {\n  x = 1\n}\n'), ['2:6 missing \';\'']);
  assert.deepStrictEqual(msgs('void f() {\n  while (1) {\n    break\n  }\n}\n'), ['3:4 missing \';\'']);
  assert.deepStrictEqual(msgs('void f() {\n  x = (1;\n'), ["1:9 unclosed '{':", "2:6 unclosed '(':"]);
  assert.strictEqual(checkSyntax('void f() {\n  if (x {\n  }\n}\n')[0].message.startsWith("expected ')'"), true);
  assert.strictEqual(checkSyntax('void f() { x = 1; }\n}\n')[0].message.startsWith("unexpected '}'"), true);
  assert.deepStrictEqual(msgs('void f() {\n  puts("abc);\n}\n'), ['2:7 unterminated string:']);   // nothing else: a lost quote hides the brackets after it
  assert.deepStrictEqual(msgs('/* never ends\nvoid f() {}\n'), ['1:0 unterminated comment:']);
  assert.deepStrictEqual(msgs('void f() {\n  asm { LD A, 1\n'), ["2:2 unclosed 'asm"]);
});
t('macroUses: #define names are found where they are used (also in #ifdef), not inside asm or comments', () => {
  const dir = path.join(__dirname, 'fixtures', 'proj3');
  const f = path.join(dir, 'macros.zz');
  const text = '#define FS_SIZE 0x10\n#define FS_SUPER ((uint8_t*)0xC000)\n#ifdef FS_SIZE\n#endif\nuint8_t buf[FS_SIZE];   // FS_SIZE in a comment\nuint8_t f() { asm { LD A, FS_SIZE }\n  return FS_SUPER[0] + FS_SIZE; }\n';
  const w4 = new Workspace(Object.assign({}, host, { includeDirs: [dir], zazyFiles: () => [] }));
  w4.setTextIfDifferent(f, text);
  const uses = w4.macroUses(f, text).map(u => (u.line + 1) + ':' + u.col + ':' + u.len);
  assert.deepStrictEqual(uses, ['3:7:7', '5:12:7', '7:9:8', '7:23:7']);
});
t('macroUses: a #define inside the braces of an asm block is a use, the rest of the asm is not', () => {
  const dir = path.join(__dirname, 'fixtures', 'proj3');
  const f = path.join(dir, 'macros2.zz');
  const text = '#define BASE 0x8000\nvoid f() {\n  asm { LD ({BASE}), HL ; {BASE} in a comment\n  LD HL, BASE\n  LD A, {BASE >> 8} }\n}\n';
  const w5 = new Workspace(Object.assign({}, host, { includeDirs: [dir], zazyFiles: () => [] }));
  w5.setTextIfDifferent(f, text);
  const uses = w5.macroUses(f, text).map(u => (u.line + 1) + ':' + u.col + ':' + u.len);
  assert.deepStrictEqual(uses, ['3:13:4', '5:9:4']);
});
t('built-in syntax check: more than 3 parameters', () => {
  const { checkSyntax } = require('../src/syntax');
  const m = src => checkSyntax(src).map(d => (d.line + 1) + ':' + d.col + ' ' + d.message.slice(0, 20));
  assert.deepStrictEqual(m('uint8_t f(uint8_t a, uint8_t b, uint8_t c, uint8_t d) { return a; }\n'), ["1:8 'f' has 4 parameters"]);
  assert.deepStrictEqual(m('uint8_t f(uint8_t a, uint8_t b, uint8_t c);\nvoid g(void);\nvoid h();\nstruct P* k(struct P* p, uint16_t b, uint8_t c) { return p; }\n'), []);
  assert.deepStrictEqual(m('extern void e(uint8_t a, uint8_t b, uint8_t c, uint8_t d) asm("@E", in(A, DE, BC));\n'), ["1:12 'e' has 4 parameters"]);
  assert.deepStrictEqual(m('void f(void (*cb)(uint8_t a, uint8_t b), uint8_t x) { }\ntypedef void (*task_t)(uint8_t a, uint8_t b, uint8_t c, uint8_t d);\nvoid main() { f(a, b, c, d); g(1, 2, 3, 4); }\n'), []);
});
t('declaration in an if condition: definition, references and scope (if + else, not after)', () => {
  const f = path.join(fx, 'cond.zz');
  const text = 'uint16_t find(uint16_t d);\nuint16_t exists = 7;\nuint16_t g(uint16_t d) {\n  if (const uint16_t exists = find(d)) return exists;\n  else return exists + 1;\n}\nuint16_t h() { return exists; }\n';
  const w = new Workspace(Object.assign({}, host, { zazyFiles: () => [f] }));
  const off = (needle, nth = 0) => { let i = -1; for (let k = 0; k <= nth; k++) i = text.indexOf(needle, i + 1); return i; };
  const d = w.definition(f, text, off('return exists;') + 'return '.length + 1);
  assert.strictEqual(d[0].line + 1, 4);                                                   // the local declared in the if
  assert.strictEqual(d[0].col, 21);
  const d2 = w.definition(f, text, off('exists + 1') + 1);                                // still in scope in the else
  assert.strictEqual(d2[0].line + 1, 4);
  const d3 = w.definition(f, text, off('return exists; }') + 'return '.length + 1);       // after the if: the global
  assert.strictEqual(d3[0].line + 1, 2);
  const refs = w.references(f, text, off('exists = find') + 1).map(r => (r.line + 1) + ':' + r.col);
  assert.deepStrictEqual(refs, ['4:21', '4:46', '5:14']);
});
t('#pragma optimize: one function, one statement, an on / off region; levels on the function symbols; hover', () => {
  const f = path.join(fx, 'opt.zz');
  const text = [
    'void a() {}',                              // 0
    '#pragma optimize O1',                       // 1
    'void b() { uint8_t x = 3;',                // 2
    '  #pragma optimize O3',                     // 3
    '  while (x) { x--; }',                     // 4
    '  x = 1; }',                               // 5
    '#pragma optimize O2 on',                  // 6
    'void c() {}',                              // 7
    'void d() {}',                              // 8
    '#pragma optimize O2 off',                     // 9
    'void e() {}',                              // 10
    '#pragma optimize O0',                       // 11
    'uint8_t proto(uint8_t a);',                // 12
    'uint8_t proto(uint8_t a) { return a; }',   // 13
  ].join('\n') + '\n';
  const w = new Workspace(Object.assign({}, host, { zazyFiles: () => [f] }));
  const o = w.optimizeScopes(f, text);
  assert.deepStrictEqual(o.scopes.map(s => [s.kind, s.level, s.pragmaLine, s.line, s.endLine]), [
    ['function', 1, 1, 2, 5], ['statement', 3, 3, 4, 4], ['region', 2, 6, 6, 9], ['function', 0, 11, 13, 13]]);      // the prototype does not use the pragma up
  assert.deepStrictEqual(o.functions.map(x => [x.name, x.level, x.via]), [['b', 1, 'pragma'], ['c', 2, 'region'], ['d', 2, 'region'], ['proto', 0, 'pragma']]);
  const off = needle => text.indexOf(needle);
  const hc = w.hover(f, text, off('void c') + 6);
  assert(/Optimisation: -O2/.test(hc.markdown) && /line 7/.test(hc.markdown), hc.markdown);
  assert(!/Optimisation/.test(w.hover(f, text, off('void a') + 6).markdown));                                          // no pragma: nothing to say
  assert(!/Optimisation/.test(w.hover(f, text, off('void e') + 6).markdown));
  assert(/next statement only/.test(w.hover(f, text, off('optimize O3') + 2).markdown));
  assert(/Region up to the `off` on line 10/.test(w.hover(f, text, off('optimize O2 on') + 2).markdown));
  assert(/function `b` only/.test(w.hover(f, text, off('optimize O1') + 2).markdown));
  // the older spelling (`optimize 1`, `push 2`, `pop`) gives the same scopes
  const old = text.replace('optimize O2 on', 'optimize push 2').replace('optimize O2 off', 'optimize pop').replace(/optimize O(\d)/g, 'optimize $1');
  assert.deepStrictEqual(w.optimizeScopes(f, old).scopes.map(s => [s.kind, s.level, s.pragmaLine, s.line, s.endLine]), o.scopes.map(s => [s.kind, s.level, s.pragmaLine, s.line, s.endLine]));
});
t('grammar: #pragma optimize O2 / O2 on / O2 off are highlighted', () => {
  const g = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'syntaxes', 'zazy.tmLanguage.json'), 'utf8'));
  const rule = g.repository.preprocessor.patterns.find(r => r.match && /\(optimize\)/.test(r.match));
  assert(rule, 'rule exists');
  const re = new RegExp(rule.match);
  const scopes = line => { const m = re.exec(line); if (!m) return null; const o = []; for (const k of Object.keys(rule.captures)) if (m[k]) o.push(m[k] + ':' + rule.captures[k].name.split('.').slice(-2)[0] === undefined ? '' : m[k] + ':' + rule.captures[k].name.replace(/\.zazy$/, '').split('.').pop()); return o; };
  assert.deepStrictEqual(scopes('#pragma optimize O2'), ['#:directive', 'pragma:directive', 'optimize:optimize', 'O2:optlevel']);
  assert.deepStrictEqual(scopes('  #pragma optimize O3 on // hot'), ['#:directive', 'pragma:directive', 'optimize:optimize', 'O3:optlevel', 'on:optstate']);
  assert.deepStrictEqual(scopes('#pragma optimize default off').slice(3), ['default:optlevel', 'off:optstate']);
  assert.deepStrictEqual(scopes('#pragma optimize push 2').slice(3), ['push:optimize', '2:optlevel']);
  assert.deepStrictEqual(scopes('#pragma optimize pop').slice(3), ['pop:optimize']);
  assert.strictEqual(scopes('#pragma optimized O2'), null);
});
t('#pragma reg: the variable below it, hover on both, grammar', () => {
  const f = path.join(fx, 'reg.zz');
  const text = ['struct B { uint16_t n; };', '#pragma reg IY', 'struct B* blk;', 'uint8_t other;', '#pragma reg IYL', '', 'uint8_t ticks;', 'void main() { blk->n = 1; }'].join('\n') + '\n';
  const w = new Workspace(Object.assign({}, host, { zazyFiles: () => [f] }));
  w.setTextIfDifferent(f, text);
  const syms = w.index(f) ? w.index(f).symbols : [];
  const reg = syms.filter(x => x.reg).map(x => [x.name, x.reg]);
  assert.deepStrictEqual(reg, [['blk', 'IY'], ['ticks', 'IYL']]);                                          // the next variable only
  const hv = w.hover(f, text, text.indexOf('blk;') + 1);
  assert(/Lives in register \*\*IY\*\*/.test(hv.markdown), hv.markdown);
  const hp = w.hover(f, text, text.indexOf('pragma reg IY') + 3);
  assert(/Applies to `blk` \(IY\)/.test(hp.markdown), hp.markdown);
  assert(!/Lives in register/.test(w.hover(f, text, text.indexOf('other;') + 1).markdown));
  const g = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'syntaxes', 'zazy.tmLanguage.json'), 'utf8'));
  const rule = g.repository.preprocessor.patterns.find(r => r.match && /\(reg\)/.test(r.match));
  assert(rule, 'grammar rule');
  const m = new RegExp(rule.match).exec('#pragma reg IYL');
  assert.deepStrictEqual([m[3], m[4]], ['reg', 'IYL']);
  assert.strictEqual(new RegExp(rule.match).exec('#pragma regs IY'), null);
});
t('union, unnamed union members, bit-fields: indexer + completion after `.`', () => {
  const f = path.join(fx, 'un.zz');
  const text = ['union W { uint8_t b[2]; uint16_t w; };', 'struct R { uint8_t kind : 3; uint8_t flag : 1; union { uint8_t lo; uint16_t all; }; };', 'struct R r;', 'union W u;', 'void main() { r.; }'].join('\n') + '\n';
  const w = new Workspace(Object.assign({}, host, { zazyFiles: () => [f] }));
  w.setTextIfDifferent(f, text);
  const syms = w.index(f).symbols.map(x => x.name);
  assert(syms.includes('W') && syms.includes('R') && syms.includes('r') && syms.includes('u'), syms.join());
  const items = w.complete(f, text, text.indexOf('r.;') + 2).map(i => i.label);
  for (const m of ['kind', 'flag', 'lo', 'all']) assert(items.includes(m), m + ' in ' + items.join());   // unnamed union members complete on the struct
});
t('grammar: volatile / inline / union / #pragma used / shadow #pragma reg', () => {
  const g = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'syntaxes', 'zazy.tmLanguage.json'), 'utf8'));
  const all = JSON.stringify(g);
  for (const w of ['volatile', 'inline', 'union']) assert(new RegExp('\\b' + w + '\\b').test(all), w);
  const used = g.repository.preprocessor.patterns.find(r => r.match && /\(used\)/.test(r.match));
  assert(used, 'used rule');
  assert(new RegExp(used.match).test('#pragma used') && !new RegExp(used.match).test('#pragma usedx'));
  const rule = g.repository.preprocessor.patterns.find(r => r.match && /\(reg\)/.test(r.match));
  const m = new RegExp(rule.match).exec("#pragma reg BC'");
  assert.deepStrictEqual([m[3], m[4]], ['reg', "BC'"]);
  const sn = JSON.parse(fs.readFileSync(path.join(__dirname, '..', 'snippets', 'zazy.json'), 'utf8'));
  assert(sn['pragma used'] && sn.union && sn.bitfields && !sn.used);
});
console.log('\n' + n + ' passed' + (process.exitCode ? ', some FAILED' : ''));

// ---- static: private to the declaring file
{
  const files = {
    '/v/a.zz': '#include "b.zh"\nstatic uint8_t hidden;\nstatic void priv() { }\nuint8_t shared;\nvoid main() { hidden = 1; shared = 2; priv(); }\n',
    '/v/b.zh': 'static uint8_t hh;\nstatic void bp() { }\nuint8_t pub;\n',
    '/v/c.zz': '#include "a.zz"\nvoid f() { }\n',
  };
  const vh = {
    readFile: p => files[p] === undefined ? null : files[p],
    exists: p => files[p] !== undefined,
    listDir: () => null, includeDirs: [], libDirs: [], stdlib: false,
    asmFiles: () => [], zazyFiles: () => Object.keys(files),
  };
  const w = new Workspace(vh);
  const names = f => w.globals(f).map(g => g.name);
  t('static: visible in its own file', () => {
    const n = names('/v/a.zz');
    assert(n.includes('hidden') && n.includes('priv') && n.includes('shared') && n.includes('pub'));
  });
  t('static: not offered from a file that includes the declaring file', () => {
    const n = names('/v/c.zz');
    assert(!n.includes('hidden') && !n.includes('priv') && !n.includes('hh') && !n.includes('bp'));
    assert(n.includes('shared') && n.includes('pub'));
  });
  t('static: a header static is private to the header', () => {
    assert(!names('/v/a.zz').includes('hh') && !names('/v/a.zz').includes('bp'));
  });
}
