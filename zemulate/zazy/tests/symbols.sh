#!/bin/sh
# libzazy.a is linked into a program that has names of its own (the emulator: Utils, Token, Lexer, Int2Type, ...). Every external
# symbol the library defines must live in namespace zazy / Zazy (or be a std:: / __gnu_cxx:: template instantiation). Anything else is an
# ODR trap: two different definitions of one name, and the linker silently keeps one of them.
LIB=${1:-libzazy.a}
bad=$(nm -C --defined-only --extern-only "$LIB" | awk 'NF>=3 { $1=""; $2=""; sub(/^ +/, ""); print }' \
  | grep -vE '(^|[ (<,*&:])(zazy|Zazy|std|__gnu_cxx|__cxxabiv1)::|^DW\.ref\.' | sort -u)
if [ -n "$bad" ]; then echo "global symbols in $LIB (must be in namespace zazy / Zazy):"; echo "$bad" | head -20; exit 1; fi
echo "symbols: libzazy.a exports only zazy::, Zazy:: and std:: names"
