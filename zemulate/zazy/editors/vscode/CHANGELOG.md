# 0.2.1
* File icon for `.zz` / `.zh` (a blue bolt in a ring, no background; shown by icon themes that have no icon of their own for the language, e.g. the default Seti) and an extension icon.

# 0.2.0
* stdin bindings (`stdin_get stdin_peek stdin_count stdin_flush stdin_listen`).
* `float_16t` / `float_24t` types (highlighting, hover, completion), float literals (`1.5`, `.5`, `2e3`, `1.0e-2`, suffixes `h` / `f`) are one token.
* Math library names (`sin cos tan atan atan2 exp exp2 log log2 log10 pow sqrt hypot fmod fmin fmax ldexp`, `f24_*`, `f16_*`, integer helpers) are highlighted as library functions; the bundled `zazy.zh` has their bindings.
* Asm blocks: `DEFINE UNDEFINE IFDEF IFNDEF ENDIF` are highlighted as directives.
* Snippets `float24`, `float16`.

# 0.1.1
Fixes.

# 0.1.0
First release: highlighting, completion, definition, hover, signature help, outline, diagnostics.
