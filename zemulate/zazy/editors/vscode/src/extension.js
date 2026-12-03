'use strict';
const vscode = require('vscode');
const fs = require('fs');
const path = require('path');
const cp = require('child_process');
const { Workspace, parseDiagnostics, offsetOf, posOf } = require('./features');

const LANG = 'zazy';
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

let ws, output, diagCollection, statusItem;
let asmFileCache = { at: 0, files: [] };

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
    get stdlib() { return cfg().get('implicitStdlib') !== false; },
    asmFiles: () => {
      const now = Date.now();
      if (now - asmFileCache.at < 5000) return asmFileCache.files;
      asmFileCache = { at: now, files: [] };
      return asmFileCache.files;               // refreshed asynchronously by refreshAsmFiles()
    },
  };
}

async function refreshAsmFiles() {
  try {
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
  diagCollection = vscode.languages.createDiagnosticCollection('zazy');
  statusItem = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 0);
  statusItem.command = 'zazy.compile';
  statusItem.text = '$(play) zazy';
  statusItem.tooltip = 'Compile the current file with zazy';
  context.subscriptions.push(output, diagCollection, statusItem);

  const sel = [{ language: LANG }];
  const R = vscode.languages;
  const sync = doc => { if (doc.languageId === LANG) ws.setText(docFile(doc), doc.getText()); };
  vscode.workspace.textDocuments.forEach(sync);
  refreshAsmFiles();

  context.subscriptions.push(
    vscode.workspace.onDidChangeTextDocument(e => { sync(e.document); scheduleDiagnostics(e.document, true); }),
    vscode.workspace.onDidOpenTextDocument(d => { sync(d); scheduleDiagnostics(d, false); }),
    vscode.workspace.onDidSaveTextDocument(d => { if (/\.(z80|asm)$/i.test(d.fileName)) refreshAsmFiles(); scheduleDiagnostics(d, false); }),
    vscode.workspace.onDidCloseTextDocument(d => { if (d.languageId === LANG) ws.clearText(docFile(d)); }),
    vscode.workspace.onDidChangeConfiguration(e => { if (e.affectsConfiguration('zazy')) { ws.cache.clear(); refreshDiagnosticsAll(); } }),
    vscode.window.onDidChangeActiveTextEditor(ed => updateStatus(ed)),
    vscode.workspace.createFileSystemWatcher('**/*.{z80,asm,zz,zh}').onDidChange(() => { ws.asmCache.clear(); }),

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
        const out = [];
        const files = new Set([docFile(doc), ...(ws.host.asmFiles() || [])]);
        for (const f of files) for (const l of ws.asmIndex(f)) if (l.name === name) out.push(toLoc(Object.assign({ file: f }, l)));
        return out;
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

function deactivate() {}

module.exports = { activate, deactivate };
