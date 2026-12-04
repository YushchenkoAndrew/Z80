'use strict';
const vscode = require('vscode');
const fs = require('fs');
const path = require('path');
const cp = require('child_process');
const { Workspace, parseDiagnostics, offsetOf, posOf } = require('./features');

const LANG = 'zazy';
let semanticLegend;
const K = vscode.CompletionItemKind;
const COMPLETION_KIND = {
  function: K.Function, variable: K.Variable, keyword: K.Keyword, type: K.TypeParameter, macro: K.Constant,
  enumMember: K.EnumMember, struct: K.Struct, enum: K.Enum, field: K.Field, label: K.Reference, file: K.File, folder: K.Folder,
};
const SYMBOL_KIND = {
  function: vscode.SymbolKind.Function, variable: vscode.SymbolKind.Variable, macro: vscode.SymbolKind.Constant,
  struct: vscode.SymbolKind.Struct, enum: vscode.SymbolKind.Enum, enumConst: vscode.SymbolKind.EnumMember,
  typedef: vscode.SymbolKind.TypeParameter, field: vscode.SymbolKind.Field,
};

const { checkSyntax } = require('./syntax');
let syntaxCollection;
let ws, output, diagCollection, statusItem;
let asmFileCache = { at: 0, files: [] };
let zazyFileCache = [];

function cfg() { return vscode.workspace.getConfiguration('zazy'); }
function folders() { return (vscode.workspace.workspaceFolders || []).map(f => f.uri.fsPath); }
function expand(p, base) {
  if (!p) return p;
  const root = folders()[0] || base || '';
  return p.replace(/\$\{workspaceFolder\}/g, root);
}

let extPath = '';
/** configured compiler, else the one bundled in <extension>/bin, else `zazy` from PATH */
function compilerExe() {
  const c = expand(cfg().get('compilerPath'));
  if (c && c !== 'zazy') return c;
  for (const n of ['zazy', 'zazy.exe']) {
    const b = path.join(extPath, 'bin', n);
    try { if (fs.statSync(b).isFile()) return b; } catch (e) { /* not bundled */ }
  }
  for (const f of folders()) {                          // `make zazy` puts it into build/, a checkout keeps it next to its sources
    for (const rel of [['build', 'zazy'], ['zazy', 'zazy'], ['zazy', 'build', 'zazy'], ['build', 'zazy.exe']]) {
      const b = path.join(f, ...rel);
      try { if (fs.statSync(b).isFile()) return b; } catch (e) { /* not there */ }
    }
  }
  return c || 'zazy';
}

function makeHost(ctx) {
  return {
    readFile: p => { try { return fs.readFileSync(p, 'utf8'); } catch (e) { return null; } },
    exists: p => { try { return fs.statSync(p).isFile(); } catch (e) { return false; } },
    listDir: p => { try { return fs.readdirSync(p); } catch (e) { return null; } },
    get includeDirs() { return (cfg().get('includePaths') || []).map(p => expand(p)).concat(folders()); },
    get libDirs() {
      const out = [];
      const lp = expand(cfg().get('libPath'));
      if (lp) out.push(lp);
      const cc = compilerExe();
      if (cc && path.isAbsolute(cc)) { out.push(path.join(path.dirname(cc), 'lib'), path.join(path.dirname(cc), '..', 'lib')); }
      for (const f of folders()) { out.push(path.join(f, 'lib')); out.push(path.join(f, 'zazy', 'lib')); }
      out.push(path.join(ctx.extensionPath, 'resources'));
      return out;
    },
    get bundledLib() { return path.join(ctx.extensionPath, 'resources'); },
    get stdlib() { return cfg().get('implicitStdlib') !== false; },
    zazyFiles: () => zazyFileCache,
    asmFiles: () => {
      if (Date.now() - asmFileCache.at > 5000) { asmFileCache.at = Date.now(); refreshAsmFiles(); }   // keep serving the old list, refresh in the background
      return asmFileCache.files;
    },
  };
}

async function refreshAsmFiles() {
  try {
    zazyFileCache = (await vscode.workspace.findFiles('**/*.{zz,zh}', '**/{node_modules,.git}/**', 400)).map(u => u.fsPath);
    const uris = await vscode.workspace.findFiles('**/*.{z80,asm}', '**/{node_modules,.git}/**', 400);
    asmFileCache = { at: Date.now(), files: uris.map(u => u.fsPath) };
  } catch (e) { /* ignore */ }
}

const toPos = (text, off) => { const p = posOf(text, off); return new vscode.Position(p.line, p.col); };
const toLoc = l => new vscode.Location(vscode.Uri.file(l.file), new vscode.Range(l.line, l.col, l.line, l.col + (l.len || 0)));
const md = s => { const m = new vscode.MarkdownString(s); m.isTrusted = false; return m; };

function docFile(doc) { return doc.uri.scheme === 'file' ? doc.uri.fsPath : path.join(folders()[0] || '/', doc.uri.path); }

function activate(context) {
  extPath = context.extensionPath;
  ws = new Workspace(makeHost(context));
  output = vscode.window.createOutputChannel('zazy');
  semanticLegend = new vscode.SemanticTokensLegend(['macro'], []);
  diagCollection = vscode.languages.createDiagnosticCollection('zazy');
  syntaxCollection = vscode.languages.createDiagnosticCollection('zazy-syntax');
  statusItem = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 0);
  statusItem.command = 'zazy.compile';
  statusItem.text = '$(play) zazy';
  statusItem.tooltip = 'Compile the current file with zazy';
  context.subscriptions.push(output, diagCollection, syntaxCollection, statusItem);

  const sel = [{ language: LANG }];
  const R = vscode.languages;
  const sync = doc => { if (doc.languageId === LANG) ws.setText(docFile(doc), doc.getText()); };
  vscode.workspace.textDocuments.forEach(sync);
  vscode.workspace.textDocuments.forEach(scheduleSyntax);
  refreshAsmFiles();

  context.subscriptions.push(
    vscode.workspace.onDidChangeTextDocument(e => { sync(e.document); scheduleSyntax(e.document); scheduleDiagnostics(e.document, true); }),
    vscode.workspace.onDidOpenTextDocument(d => { sync(d); scheduleSyntax(d); scheduleDiagnostics(d, false); }),
    vscode.workspace.onDidSaveTextDocument(d => { if (/\.(z80|asm)$/i.test(d.fileName)) refreshAsmFiles(); scheduleDiagnostics(d, false); }),
    vscode.workspace.onDidCloseTextDocument(d => { if (d.languageId === LANG) { ws.clearText(docFile(d)); syntaxCollection.delete(d.uri); } }),
    vscode.workspace.onDidChangeConfiguration(e => { if (e.affectsConfiguration('zazy')) { ws.cache.clear(); refreshDiagnosticsAll(); vscode.workspace.textDocuments.forEach(scheduleSyntax); vscode.window.visibleTextEditors.forEach(refreshOptDecorations); } }),
    vscode.window.onDidChangeActiveTextEditor(ed => { updateStatus(ed); refreshOptDecorations(ed); }),
    vscode.workspace.onDidChangeTextDocument(e => { const ed = vscode.window.activeTextEditor; if (ed && ed.document === e.document) scheduleOptDecorations(ed); }),
    vscode.window.onDidChangeVisibleTextEditors(eds => eds.forEach(refreshOptDecorations)),
    vscode.workspace.createFileSystemWatcher('**/*.{z80,asm,zz,zh}').onDidChange(() => { ws.asmCache.clear(); }),
    vscode.workspace.createFileSystemWatcher('**/*.{z80,asm,zz,zh}').onDidCreate(() => refreshAsmFiles()),
    vscode.workspace.createFileSystemWatcher('**/*.{z80,asm,zz,zh}').onDidDelete(() => refreshAsmFiles()),

    R.registerDefinitionProvider(sel, {
      provideDefinition(doc, pos) {
        const text = doc.getText();
        return ws.definition(docFile(doc), text, doc.offsetAt(pos)).map(toLoc);
      },
    }),

    R.registerDefinitionProvider({ pattern: '**/*.{z80,asm}' }, {      // asm -> asm jumps stay possible without another extension
      provideDefinition(doc, pos) {
        const r = doc.getWordRangeAtPosition(pos, /[@._]?[A-Za-z_]\w*/);
        if (!r) return [];
        const name = doc.getText(r);
        const out = ws.zazyDefinitions(name).map(toLoc);                // the C source first (generated .z80 -> .zz)
        const files = new Set([docFile(doc), ...(ws.host.asmFiles() || [])]);
        for (const f of files) for (const l of ws.asmIndex(f)) if (l.name === name) out.push(toLoc(Object.assign({ file: f }, l)));
        return out;
      },
    }),

    R.registerDocumentSemanticTokensProvider(sel, {                       // colour the use of a #define like its definition
      provideDocumentSemanticTokens(doc) {
        const b = new vscode.SemanticTokensBuilder(semanticLegend);
        for (const u of ws.macroUses(docFile(doc), doc.getText())) b.push(u.line, u.col, u.len, 0, 0);
        return b.build();
      },
    }, semanticLegend),

    R.registerReferenceProvider(sel, {                                  // Shift+F12
      provideReferences(doc, pos) {
        return ws.references(docFile(doc), doc.getText(), doc.offsetAt(pos)).map(toLoc);
      },
    }),

    R.registerRenameProvider(sel, {                                     // F2
      prepareRename(doc, pos) {
        const text = doc.getText();
        const sym = ws.symbolAt(docFile(doc), text, doc.offsetAt(pos));
        if (!sym) throw new Error('Nothing to rename here');
        if (sym.error) throw new Error(sym.error);
        return { range: new vscode.Range(doc.positionAt(sym.start), doc.positionAt(sym.end)), placeholder: sym.name };
      },
      provideRenameEdits(doc, pos, newName) {
        const r = ws.rename(docFile(doc), doc.getText(), doc.offsetAt(pos), newName);
        if (r.error) throw new Error(r.error);
        const we = new vscode.WorkspaceEdit();
        for (const e of r.edits) we.replace(vscode.Uri.file(e.file), new vscode.Range(e.line, e.col, e.line, e.col + e.len), newName);
        return we;
      },
    }),

    R.registerHoverProvider(sel, {
      provideHover(doc, pos) {
        const text = doc.getText();
        const h = ws.hover(docFile(doc), text, doc.offsetAt(pos));
        return h ? new vscode.Hover(md(h.markdown), new vscode.Range(toPos(text, h.range.start), toPos(text, h.range.end))) : null;
      },
    }),

    R.registerCompletionItemProvider(sel, {
      provideCompletionItems(doc, pos) {
        const text = doc.getText();
        const items = ws.complete(docFile(doc), text, doc.offsetAt(pos));
        return items.map(it => {
          const ci = new vscode.CompletionItem(it.label, COMPLETION_KIND[it.kind] || K.Text);
          ci.detail = it.detail;
          if (it.doc) ci.documentation = md(it.doc);
          if (it.insert) ci.insertText = it.snippet ? new vscode.SnippetString(it.insert) : it.insert;
          ci.sortText = (it.sort || '5') + it.label;
          if (it.label.startsWith('@') || it.label.startsWith('_') || it.label.startsWith('.')) ci.filterText = it.label.replace(/^[@._]/, '') + ' ' + it.label;
          if (it.kind === 'function' && it.snippet) ci.command = { command: 'editor.action.triggerParameterHints', title: 'signature' };
          return ci;
        });
      },
    }, '.', '>', '"', '<', '/', '#', '@', '_'),

    R.registerSignatureHelpProvider(sel, {
      provideSignatureHelp(doc, pos) {
        const s = ws.signature(docFile(doc), doc.getText(), doc.offsetAt(pos));
        if (!s) return null;
        const info = new vscode.SignatureInformation(s.label, s.doc ? md(s.doc) : undefined);
        info.parameters = s.params.map(p => new vscode.ParameterInformation(p));
        const h = new vscode.SignatureHelp();
        h.signatures = [info];
        h.activeSignature = 0;
        h.activeParameter = s.active;
        return h;
      },
    }, '(', ','),

    R.registerDocumentSymbolProvider(sel, {
      provideDocumentSymbols(doc) {
        const mk = s => {
          const range = new vscode.Range(s.line, 0, Math.max(s.endLine, s.line), 1000);
          const sel2 = new vscode.Range(s.line, s.col, s.line, s.col + (s.len || s.name.length));
          const ds = new vscode.DocumentSymbol(s.name, s.detail || '', SYMBOL_KIND[s.kind] || vscode.SymbolKind.Variable, range, sel2);
          ds.children = (s.children || []).map(mk);
          return ds;
        };
        return ws.documentSymbols(docFile(doc)).map(mk);
      },
    }),

    R.registerWorkspaceSymbolProvider({
      async provideWorkspaceSymbols(query) {
        const uris = await vscode.workspace.findFiles('**/*.{zz,zh}', '**/node_modules/**', 300);
        const q = query.toLowerCase();
        const out = [];
        for (const u of uris) {
          for (const s of ws.documentSymbols(u.fsPath)) {
            if (q && !s.name.toLowerCase().includes(q)) continue;
            out.push(new vscode.SymbolInformation(s.name, SYMBOL_KIND[s.kind] || vscode.SymbolKind.Variable, path.basename(u.fsPath), new vscode.Location(u, new vscode.Position(s.line, s.col))));
            if (out.length > 200) return out;
          }
        }
        return out;
      },
    }),

    R.registerDocumentLinkProvider(sel, {
      provideDocumentLinks(doc) {
        const file = docFile(doc);
        const ix = ws.index(file);
        if (!ix) return [];
        const links = [];
        for (const inc of ix.includes) {
          const p = ws.resolveInclude(file, inc);
          if (!p) continue;
          links.push(new vscode.DocumentLink(new vscode.Range(inc.line, inc.col, inc.line, inc.col + inc.len), vscode.Uri.file(p)));
        }
        return links;
      },
    }),

    vscode.commands.registerCommand('zazy.compile', () => compileActive(false)),
    vscode.commands.registerCommand('zazy.compileAndOpen', () => compileActive(true)),
    vscode.commands.registerCommand('zazy.showOutput', () => output.show(true)),
    vscode.commands.registerCommand('zazy.showStdlib', () => {                  // which zazy.zh does go to definition use?
      const ed = vscode.window.activeTextEditor;
      const p = ws.stdlibPath(ed ? docFile(ed.document) : null);
      vscode.window.showInformationMessage(p ? 'zazy.zh in use: ' + p + (p.startsWith(context.extensionPath) ? '  (the copy bundled with the extension, set "zazy.libPath" to your own zazy/lib)' : '') : 'no zazy.zh found (implicit stdlib is off or no lib folder)');
    }),
  );

  updateStatus(vscode.window.activeTextEditor);
  refreshDiagnosticsAll();
}

// ---------------------------------------------------------------------------- compiler
function compilerArgs(file, extra) {
  const c = cfg();
  const args = [];
  const mode = c.get('mode');
  if (mode === 'bare') args.push('--bare');
  const init = expand(c.get('initPath'));
  if (init && mode !== 'bare') args.push('--init', init);
  const math = expand(c.get('mathPath'));
  if (math) args.push('--math', math);
  const lib = expand(c.get('libPath'));
  if (lib) args.push('--lib', lib);
  for (const d of c.get('includePaths') || []) args.push('-I', expand(d));
  for (const d of c.get('defines') || []) args.push('-D', d);
  const opt = c.get('optimize');
  if (opt && opt !== '-O0') args.push(opt);
  const base = c.get('dataBase');
  if (base) args.push('--data-base', base);
  for (const a of c.get('extraArgs') || []) args.push(a);
  return args.concat(extra || [], [file]);
}

function runCompiler(file, extra, cb) {
  const exe = compilerExe();
  const cwd = expand(cfg().get('cwd')) || folders()[0] || path.dirname(file);
  const args = compilerArgs(file, extra);
  cp.execFile(exe, args, { cwd, timeout: 20000, maxBuffer: 8 << 20 }, (err, stdout, stderr) => cb(err, stdout, stderr, { exe, args, cwd }));
}

const timers = new Map();

// ---- built-in syntax check: no compiler needed, runs while typing ----------------------------------------------------
const syntaxTimers = new Map();
function scheduleSyntax(doc) {
  if (doc.languageId !== LANG || doc.uri.scheme !== 'file') return;
  clearTimeout(syntaxTimers.get(doc.uri.fsPath));
  syntaxTimers.set(doc.uri.fsPath, setTimeout(() => publishSyntax(doc), 150));
}

function publishSyntax(doc) {
  if (!cfg().get('syntaxCheck')) { syntaxCollection.delete(doc.uri); return; }
  const text = doc.getText();
  const fromCompiler = new Set((diagCollection.get(doc.uri) || []).map(d => d.range.start.line));      // the compiler already says something on that line
  const list = checkSyntax(text)
    .filter(d => !fromCompiler.has(d.line))
    .map(d => {
      const x = new vscode.Diagnostic(new vscode.Range(d.line, d.col, d.line, d.col + d.len), d.message, d.severity === 'error' ? vscode.DiagnosticSeverity.Error : vscode.DiagnosticSeverity.Warning);
      x.source = 'zazy';
      return x;
    });
  syntaxCollection.set(doc.uri, list);
}

function scheduleDiagnostics(doc, typing) {
  if (doc.languageId !== LANG || doc.uri.scheme !== 'file') return;
  const mode = cfg().get('diagnostics');                // off | onSave | onType
  if (mode === 'off') return;
  if (typing && mode !== 'onType') return;
  if (/\.zh$/i.test(doc.fileName)) return;              // headers alone are not compilable
  clearTimeout(timers.get(doc.uri.fsPath));
  timers.set(doc.uri.fsPath, setTimeout(() => lint(doc), typing ? 700 : 50));
}
function refreshDiagnosticsAll() { vscode.workspace.textDocuments.forEach(d => scheduleDiagnostics(d, false)); }


/** (line, col) of the last non-blank character before (line, col): where a missing ';' would go */
function endOfPreviousToken(text, line, col) {
  const lines = text.split('\n');
  let l = line, c = col - 1;
  for (;;) {
    while (c >= 0 && /\s/.test(lines[l][c])) c--;
    if (c >= 0) break;
    l--; if (l < 0) return null;
    c = lines[l].length - 1;
  }
  const code = lines[l].slice(0, c + 1);
  const cm = code.indexOf('//');
  if (cm >= 0 && !/["']/.test(code.slice(0, cm))) { c = code.slice(0, cm).trimEnd().length - 1; if (c < 0) return endOfPreviousToken(text, l, 0); }
  return { line: l, col: Math.max(0, c) };
}

function lint(doc) {
  // the compiler reads from disk, so lint a temp copy placed next to the file when the buffer is dirty
  const file = doc.uri.fsPath;
  let target = file, tmp = null;
  if (doc.isDirty) {
    tmp = path.join(path.dirname(file), '.zazy-lint-' + process.pid + '-' + path.basename(file));
    try { fs.writeFileSync(tmp, doc.getText()); target = tmp; } catch (e) { target = file; tmp = null; }
  }
  runCompiler(target, ['-o', '-'], (err, stdout, stderr, info) => {
    if (tmp) try { fs.unlinkSync(tmp); } catch (e) { /* ignore */ }
    if (err && err.code === 'ENOENT') { setStatus('missing'); diagCollection.delete(doc.uri); return; }   // the compiler is optional: stay silent
    const msgs = parseDiagnostics(stderr + '\n' + stdout, info.cwd, file);
    const byFile = new Map();
    for (const m of msgs) {
      const f = tmp && path.resolve(m.file) === path.resolve(tmp) ? file : m.file;
      if (!byFile.has(f)) byFile.set(f, []);
      const text = ws.text(f) || '';
      if (/^expected ';'/.test(m.message)) {                       // the compiler points at the NEXT token: show it where the ';' belongs
        const prev = endOfPreviousToken(text, m.line, m.col);
        if (prev) { m.line = prev.line; m.col = prev.col; }
      }
      const lineText = text.split('\n')[m.line] || '';
      let end = m.col;
      const wm = /^[\w@]+/.exec(lineText.slice(m.col));
      end = wm ? m.col + wm[0].length : Math.max(m.col + 1, lineText.length);
      const d = new vscode.Diagnostic(new vscode.Range(m.line, m.col, m.line, end), m.message, m.severity === 'error' ? vscode.DiagnosticSeverity.Error : vscode.DiagnosticSeverity.Warning);
      d.source = 'zazy';
      byFile.get(f).push(d);
    }
    diagCollection.clear();
    for (const [f, ds] of byFile) diagCollection.set(vscode.Uri.file(f), ds);
    if (!byFile.has(file)) diagCollection.set(doc.uri, []);
    publishSyntax(doc);
    setStatus(msgs.some(m => m.severity === 'error') ? 'errors' : 'ok');
  });
}

function notifyMissingOnce(exe) {
  // no popup: only the status bar item and the output channel say that the compiler is missing
  output.appendLine('zazy: compiler "' + exe + '" was not found, diagnostics are off (set "zazy.compilerPath").');
}

function setStatus(s) {
  statusItem.text = s === 'ok' ? '$(check) zazy' : s === 'errors' ? '$(error) zazy' : '$(circle-slash) zazy';
  statusItem.tooltip = s === 'compiler not found' ? 'zazy compiler not found - diagnostics are off (setting zazy.compilerPath)' : 'Compile the current file with zazy';
}
function updateStatus(ed) {
  if (ed && ed.document.languageId === LANG) statusItem.show(); else statusItem.hide();
}

function compileActive(openResult) {
  const ed = vscode.window.activeTextEditor;
  if (!ed || ed.document.languageId !== LANG) { vscode.window.showInformationMessage('Open a .zz file first.'); return; }
  ed.document.save().then(() => {
    const file = ed.document.uri.fsPath;
    const out = file.replace(/\.[^.]+$/, '') + '.z80';
    output.clear();
    output.show(true);
    runCompiler(file, ['-o', out], (err, stdout, stderr, info) => {
      output.appendLine('$ ' + info.exe + ' ' + info.args.join(' '));
      if (stdout) output.appendLine(stdout);
      if (stderr) output.appendLine(stderr);
      if (err && err.code === 'ENOENT') { notifyMissingOnce(info.exe); return; }
      if (err) { vscode.window.showErrorMessage('zazy: compilation failed (see output)'); return; }
      output.appendLine('-> ' + out);
      vscode.window.setStatusBarMessage('zazy: wrote ' + path.basename(out), 4000);
      if (openResult) vscode.workspace.openTextDocument(out).then(d => vscode.window.showTextDocument(d, vscode.ViewColumn.Beside, true));
    });
  });
}

// ---- `#pragma optimize`: an end-of-line note in comment style (like a git blame annotation) on the pragma
// lines and on every function / statement that a pragma gives a level. An optional tint is off by default.
const OPT_COLORS = ['rgba(150,150,150,0.14)', 'rgba(60,160,255,0.13)', 'rgba(60,200,120,0.13)', 'rgba(255,140,40,0.14)'];
let optDecos = null, optNote = null, optTimer = null;
function scheduleOptDecorations(ed) { clearTimeout(optTimer); optTimer = setTimeout(() => refreshOptDecorations(ed), 250); }

function optNotes(doc) {
  const { scopes, functions } = ws.optimizeScopes(docFile(doc), doc.getText());
  const lv = l => l === null ? 'default' : 'O' + l;                        // short on purpose: the line number is in the hover
  const notes = new Map();                                                 // line -> {text, tip}
  const put = (line, text, tip) => { if (!notes.has(line)) notes.set(line, { text: '@optimized: ' + text, tip }); };
  for (const s of scopes) {
    if (s.kind === 'region') {
      put(s.pragmaLine, lv(s.level) + (s.open ? ' until end of file' : ' until off'), '`#pragma optimize ... on`: everything up to the matching `off`' + (s.open ? ' (none: until the end of the file)' : ' (line ' + (s.endLine + 1) + ')') + ' is compiled at ' + lv(s.level));
      if (!s.open) put(s.endLine, 'end', 'closes the `on` on line ' + (s.pragmaLine + 1));
    } else if (s.kind === 'statement') {
      put(s.line, lv(s.level), 'this statement is compiled at ' + lv(s.level) + ' (`#pragma optimize` on line ' + (s.pragmaLine + 1) + ')');
    }
  }
  for (const f of functions)
    put(f.line, lv(f.level), f.name + '() is compiled at ' + lv(f.level) + (f.via === 'region' ? ' (region that starts on line ' : ' (`#pragma optimize` on line ') + (f.pragmaLine + 1) + ')');
  return notes;
}

function refreshOptDecorations(ed) {
  if (!ed || ed.document.languageId !== LANG) return;
  if (!optNote) optNote = vscode.window.createTextEditorDecorationType({});
  if (!optDecos) optDecos = OPT_COLORS.map((c, i) => vscode.window.createTextEditorDecorationType({
    isWholeLine: true, backgroundColor: c, overviewRulerColor: c.replace(/0\.\d+\)/, '0.8)'), overviewRulerLane: vscode.OverviewRulerLane.Left,
  }));
  const notes = [], ranges = [[], [], [], []];
  if (cfg().get('showOptimizeLevels')) {
    for (const [line, n] of optNotes(ed.document)) {
      const end = ed.document.lineAt(line).range.end;
      notes.push({
        range: new vscode.Range(end, end), hoverMessage: new vscode.MarkdownString(n.tip),
        renderOptions: { after: { contentText: '// ' + n.text, color: new vscode.ThemeColor('zazy.optimizeAnnotation'), fontStyle: 'italic', margin: '0 0 0 2.5em' } },
      });
    }
    if (cfg().get('tintOptimizeLevels')) {
      const { scopes } = ws.optimizeScopes(docFile(ed.document), ed.document.getText());
      for (const s of scopes) if (s.level !== null) ranges[s.level].push(new vscode.Range(s.pragmaLine, 0, Math.max(s.pragmaLine, s.endLine), 0));
    }
  }
  ed.setDecorations(optNote, notes);
  optDecos.forEach((d, i) => ed.setDecorations(d, ranges[i]));
}

function deactivate() {}

module.exports = { activate, deactivate };
