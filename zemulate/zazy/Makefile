CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wno-unknown-pragmas
SRC       = src/Main.cpp

all: zazy libzazy.a tools/z80run tools/z80bench tools/z80call

zazy: $(SRC) $(wildcard src/*.h src/*/*.h)
	$(CXX) $(CXXFLAGS) $(SRC) -o $@

# the compiler as a library: link libzazy.a and #include "zazy/zazy.h" (api/ on the include path), see "Embedding" in README.md
libzazy.a: src/Api.cpp $(wildcard src/*.h src/*/*.h api/zazy/*.h)
	$(CXX) $(CXXFLAGS) -fPIC -c src/Api.cpp -o src/Api.o
	ar rcs $@ src/Api.o

# a host program that only knows api/zazy/zazy.h (proves that nothing else leaks)
tests/embed: tests/embed.cpp libzazy.a $(wildcard api/zazy/*.h)
	$(CXX) $(CXXFLAGS) -Iapi $< libzazy.a -o $@ -pthread

# headless Z80 used by the tests only
tools/z80run: tools/z80run.cpp
	$(CXX) $(CXXFLAGS) $< -o $@

tools/z80bench: tools/z80bench.cpp tools/z80run.cpp
	$(CXX) $(CXXFLAGS) $< -o $@

tools/z80call: tools/z80call.cpp tools/z80run.cpp
	$(CXX) $(CXXFLAGS) $< -o $@

# ZAZY_ASM=/path/to/your/assembler make test      (called as: ASM in.z80 out.bin out.sym)
test: all tests/embed
	./tests/embed .
	sh tests/symbols.sh libzazy.a
	python3 tests/run.py
	python3 tests/run.py --hand-math
	python3 tests/run.py -O1
	python3 tests/run.py -O2
	python3 tests/run.py -O3
	python3 tests/opt.py
	python3 tests/regions.py > /dev/null
	python3 tests/pragma.py
	python3 tests/mulconst.py
	python3 tests/divconst.py
	ZAZY_OPT=-O1 python3 tests/divconst.py
	ZAZY_OPT=-O1 python3 tests/mulconst.py
	ZAZY_OPT=-O2 python3 tests/divconst.py
	ZAZY_OPT=-O2 python3 tests/mulconst.py
	ZAZY_OPT=-O3 python3 tests/divconst.py
	ZAZY_OPT=-O3 python3 tests/mulconst.py
	python3 tests/divmul16.py
	python3 tests/bench.py > /dev/null
	python3 tests/fuzz.py -n 100
	python3 tests/fuzz.py --w8 -n 100
	python3 tests/fuzz.py -O2 -n 100
	python3 tests/fuzz.py -O3 -n 100
	python3 tests/fuzzflow.py -n 100
	python3 tests/fuzz.py --w8 -O2 -n 100
	python3 tests/fuzz.py --w8 -O3 -n 100
	python3 tests/floaterr.py
	python3 tests/floatlib.py -n 3000
	python3 tests/floatlib.py --split > /dev/null

# VS Code extension (editors/vscode): resources/zazy.zh is a bundled copy of lib/zazy.zh, keep them equal
vscode-sync:
	cp lib/zazy.zh editors/vscode/resources/zazy.zh

vscode: vscode-sync
	cd editors/vscode && npx --yes @vscode/vsce package --no-dependencies --allow-missing-repository --skip-license

# compile YOUR program:  make build      ==  (from the folder that holds zazy/ and assets/)
#                        zazy -O3 --init ../lib/INIT.z80 --lib zazy/lib assets/zazy/main.zz
# every part can be replaced:  make build OPT=-O1   MAIN=assets/zazy/other.zz   INIT=../lib/INIT.z80   ROOT=..   ZFLAGS="-D DEBUG=1"
ROOT ?= ..
MAIN ?= assets/zazy/main.zz
INIT ?= ../lib/INIT.z80
OPT  ?= -O3
build: zazy
	cd $(ROOT) && $(CURDIR)/zazy $(OPT) --init $(INIT) --lib $(CURDIR)/lib $(ZFLAGS) $(MAIN)

clean:
	rm -f zazy tools/z80run tools/z80bench tools/z80call

.PHONY: all test build clean
