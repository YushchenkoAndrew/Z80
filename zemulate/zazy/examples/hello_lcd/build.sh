#!/bin/sh
# Build the example against your own libraries.
#   put this folder in assets/test/hello/ (so that ../../lib/INIT.z80 and ../../src/lib/Math.z80 exist)
#   and copy zazy/lib/MATH.z80 next to it as ../../src/lib/FloatMath.z80 (only needed when the program uses float_16t / float_24t)
#   ZAZY=path/to/zazy ./build.sh
set -e
ZAZY=${ZAZY:-../../zazy/zazy}          # zazy finds its lib/zazy.zh next to the executable
$ZAZY --init ../../lib/INIT.z80 --math ../../src/lib/Math.z80 --float-lib ../../src/lib/FloatMath.z80 \
      -o hello.z80 hello.zz
echo "hello.z80 written, assemble it with your assembler"
