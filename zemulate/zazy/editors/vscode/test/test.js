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
console.log('\n' + n + ' passed' + (process.exitCode ? ', some FAILED' : ''));
