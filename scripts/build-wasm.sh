#!/usr/bin/env sh
# Build JTS GO for the browser (WebAssembly via Emscripten).
# Prerequisites: Emscripten SDK installed and activated (source emsdk_env.sh).
# Output: playground/jts.js + playground/jts.wasm
set -eu
cd "$(dirname "$0")/.."

if ! command -v emcc >/dev/null 2>&1; then
  echo "emcc not found. Install and activate emsdk first: https://emscripten.org/docs/getting_started/downloads.html" >&2
  exit 1
fi

mkdir -p playground

emcc -O2 -std=gnu11 -Isrc \
  -D__EMSCRIPTEN__ \
  -s WASM=1 \
  -s ENVIRONMENT=web \
  -s ALLOW_MEMORY_GROWTH=1 \
  -s NO_EXIT_RUNTIME=1 \
  -s ASYNCIFY=1 \
  -s ASYNCIFY_IMPORTS=[jts_read_stdin_js] \
  -s INVOKE_RUN=0 \
  -s MODULARIZE=0 \
  -s EXPORT_NAME=Module \
  -s EXPORTED_FUNCTIONS="['_jts_run_source','_jts_compile_source','_malloc','_free']" \
  -s EXPORTED_RUNTIME_METHODS="['ccall','cwrap','UTF8ToString','stringToUTF8','lengthBytesUTF8','FS']" \
  -s STACK_SIZE=1048576 \
  -o playground/jts.js \
  src/main.c \
  src/compiler/compiler.c \
  src/compiler/scanner.c \
  src/core/chunk.c \
  src/core/memory.c \
  src/core/object.c \
  src/core/table.c \
  src/core/value.c \
  src/io/fileio.c \
  src/vm/debug.c \
  src/vm/native.c \
  src/vm/vm.c

cp playground/jts.wasm playground/jts.bin
echo "Built playground/jts.js, playground/jts.wasm, and playground/jts.bin"
echo "Deploy the playground/ directory to Cloudflare Pages (free static hosting)."