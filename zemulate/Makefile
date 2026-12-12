GCC=g++
EM_CC=em++

SOURCE=src
LIB=-I./ $(ZAZY_INC)
INCLUDE=include/*.cpp lib/*.cpp $(ZAZY_SRC)
LUA_SOURCE=$(SOURCE)/lua

# zazy lives in lib/zazy (copy or submodule). Its own includes are relative, so the only thing it needs
# from the outside is the folder with zazy/zazy.h. Do NOT add -I./lib/zazy, that would put its src/ and include/ in front of yours.
ZAZY_DIR=zazy
ZAZY_SRC=$(ZAZY_DIR)/src/Api.cpp
ZAZY_INC=-I./$(ZAZY_DIR)/api

# zazy compile settings (paths exactly as you type them on the command line)
ZZ_MAIN=assets/zazy/main.zz
ZZ_INIT=../lib/INIT.z80
ZZ_FLAGS=-O3

DIRS=Bus Editor Window
TARGET=$(SOURCE)/*.cpp $(foreach dir, $(DIRS), $(addprefix $(SOURCE)/, $(dir))/*.cpp)
COMPILED_TARGET=lua54/emsc/lua54.o

OUTPUT_GCC=build
OUT_NAME_GCC=zemulate

OUTPUT_EM=web
OUT_NAME_EM=index

# LUA_FLAG=-llua54
LUA_FLAG=-llua
CFLAGS_GCC=-lX11 -lGL -lpthread -lpng -lstdc++fs -lasound -std=c++17
LDFALGS_GCC=

EM_PRELOAD=
# EM_PRELOAD=--preload-file assets/
# the browser build compiles .zz files too: zazy.zh has to be in the virtual file system
CFLAGS_EM=-std=c++17 -O3 --preload-file assets/ --preload-file $(LUA_SOURCE)/ --preload-file $(ZAZY_DIR)/lib/
LDFALGS_EM=-s ALLOW_MEMORY_GROWTH=1 -s MAX_WEBGL_VERSION=2 -s MIN_WEBGL_VERSION=2 -s USE_LIBPNG=1 -s ASSERTIONS -s USE_PTHREADS -s PROXY_TO_PTHREAD -s PTHREAD_POOL_SIZE=5 -s SHARED_MEMORY

all:
	if [ ! -d "./web" ]; then mkdir $(OUTPUT_EM); fi
	if [ ! -d "./build" ]; then mkdir $(OUTPUT_GCC); fi
	# $(GCC) $(TARGET) $(INCLUDE) $(LIB) $(CFLAGS_GCC) $(LUA_FLAG) -O3 $(EM_LDFALGS_GCC) -o $(OUTPUT_GCC)/$(OUT_NAME_GCC)
	$(EM_CC) $(TARGET) $(COMPILED_TARGET) $(INCLUDE) $(LIB) $(CFLAGS_EM) $(LDFALGS_EM) -o $(OUTPUT_EM)/$(OUT_NAME_EM).js

init:
	if [ ! -d "./assets" ]; then mkdir ./assets; fi
	if [ ! -d "./web" ]; then mkdir $(OUTPUT_EM); fi
	if [ ! -d "./build" ]; then mkdir $(OUTPUT_GCC); fi
	if [ ! -d "./src" ]; then mkdir ./src; fi
	if [ ! -d "./lib" ]; then mkdir ./lib; fi
	if [ ! -d "./include" ]; then mkdir ./include; fi

debug:
	if [ ! -d "./build" ]; then mkdir $(OUTPUT_GCC); fi
	$(GCC) $(TARGET) $(INCLUDE) $(LIB) $(CFLAGS_GCC) $(LUA_FLAG) -march=x86-64 -O2 -ggdb $(EM_LDFALGS_GCC) -o $(OUTPUT_GCC)/$(OUT_NAME_GCC)

dev:
	if [ ! -d "./web" ]; then mkdir $(OUTPUT_EM); fi
	$(EM_CC) $(TARGET) $(COMPILED_TARGET) $(INCLUDE) $(LIB) $(CFLAGS_EM) $(LDFALGS_EM) -o $(OUTPUT_EM)/$(OUT_NAME_EM).html

run:
	LD_LIBRARY_PATH='$(shell pwd)' ./$(OUTPUT_GCC)/$(OUT_NAME_GCC)

# the zazy command line compiler on its own (build/zazy), it does not depend on the emulator at all
zazy:
	if [ ! -d "./build" ]; then mkdir $(OUTPUT_GCC); fi
	$(GCC) -std=c++17 -O2 $(ZAZY_DIR)/src/Main.cpp -o $(OUTPUT_GCC)/zazy

# make zz                        # -O2
# make zz ZZ_FLAGS=-O0           # unoptimised
# make zz ZZ_MAIN=assets/zazy/other.zz
zz:
	zazy $(ZZ_FLAGS) --init $(ZZ_INIT) --lib $(ZAZY_DIR)/lib --map - $(ZZ_MAIN)

.PHONY: all init debug dev run zazy zz
