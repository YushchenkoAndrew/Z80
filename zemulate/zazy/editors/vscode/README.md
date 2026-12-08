# zazy for VS Code

Language support for **zazy**, the small C-like compiler for the Z80 computer (`.zz` sources, `.zh` headers).

## Features

- **Syntax highlighting**, including `asm { ... }` blocks (mnemonics, registers, conditions, labels, `{var}` placeholders), `asm("@LABEL", in(..), clobber(..))` bindings, `interrupt`, `volatile`, `inline`, `union`, bit-fields, `#pragma used` / `reg` / `optimize`, preprocessor lines.
- **Go to definition** (F12 / Ctrl+click) for functions, variables, locals, parameters, macros, structs and fields (also through `a.b[2]->c` chains and typedefs), `#include` files, goto labels, and **asm labels**: `@LCD_OUT` inside `asm {}` or in `asm("@LCD_OUT")` jumps to the `.z80` file that defines it. The other way round works too: in a `.z80` file `CALL @add`, `JP MAIN` or `_counter` jump to the C function / global. Peek with Alt+F12.
- **Completion** for keywords, types, everything visible in scope (call snippets with parameter placeholders), struct members after `.` / `->`, mnemonics / registers / asm labels inside `asm {}`, C variables inside `{ }` placeholders, `#include` paths and directives.
- **Hover** with the declaration, the doc comment above it, and for asm labels the `;;` doc block above the label in your `.z80`.
- **Signature help** while typing call arguments (functions, macros, function pointers).
- **Outline / breadcrumbs / workspace symbols**, **include links**, **snippets** (`main`, `setup`, `interrupt`, `for`, `struct`, `externasm`, ...).
- **Syntax check while you type** (no compiler needed): missing `;`, unbalanced brackets, more than 3 parameters, unterminated strings / comments / `asm { }`.
- **Diagnostics**: runs the compiler (`zazy -o - file.zz`) and shows its `file:line:col: error|warning:` output as squiggles. Command **zazy: Compile current file** (status bar button) writes `file.z80` next to the source.

Everything except diagnostics/compile works without the compiler installed (diagnostics are then silently off; the status bar shows a crossed circle). `zazy.zh` is bundled as a fallback.

## Settings

| setting | meaning |
|---|---|
| `zazy.compilerPath` | path of the `zazy` executable |
| `zazy.libPath` | folder with `zazy.zh` (default: `<compiler>/lib`, `<workspace>/lib`, bundled copy) |
| `zazy.includePaths` | extra `-I` folders (`${workspaceFolder}` allowed) |
| `zazy.mode` | `init` (your Init.z80) or `bare` |
| `zazy.initPath`, `zazy.mathPath`, `zazy.dataBase`, `zazy.defines`, `zazy.extraArgs`, `zazy.cwd` | forwarded to the compiler |
| `zazy.diagnostics` | `off`, `onSave` or `onType` (default) |
| `zazy.syntaxCheck` | built-in syntax check while typing (default on) |

Asm label lookup scans every `.z80` / `.asm` file of the workspace.

## Install

    code --install-extension zazy-0.1.1.vsix

## Limits

The indexer is a lightweight scanner, not the real parser: macro-generated declarations are not seen, and expression types are only followed through names, `.`/`->`, `[]` and calls.
