# Build JTS GO for the browser (WebAssembly via Emscripten).
# Prerequisites: Emscripten SDK installed and activated (emsdk_env.ps1).
# Output: playground/jts.js + playground/jts.wasm
$ErrorActionPreference = "Stop"
Set-Location (Split-Path $PSScriptRoot -Parent)

$emcc = Get-Command emcc -ErrorAction SilentlyContinue
if (-not $emcc) {
  Write-Error "emcc not found. Install and activate emsdk first: https://emscripten.org/docs/getting_started/downloads.html"
}

$srcs = @(
  "src/main.c",
  "src/compiler/compiler.c",
  "src/compiler/scanner.c",
  "src/core/chunk.c",
  "src/core/memory.c",
  "src/core/object.c",
  "src/core/table.c",
  "src/core/value.c",
  "src/io/fileio.c",
  "src/vm/debug.c",
  "src/vm/native.c",
  "src/vm/vm.c"
)

New-Item -ItemType Directory -Force -Path "playground" | Out-Null

& $emcc.Source `
  -O2 -std=gnu11 -Isrc `
  -D__EMSCRIPTEN__ `
  -s WASM=1 `
  -s ENVIRONMENT=web `
  -s ALLOW_MEMORY_GROWTH=1 `
  -s NO_EXIT_RUNTIME=1 `
  -s ASYNCIFY=1 `
  -s ASYNCIFY_IMPORTS=[jts_read_stdin_js] `
  -s INVOKE_RUN=0 `
  -s MODULARIZE=0 `
  -s EXPORT_NAME=Module `
  -s EXPORTED_FUNCTIONS="['_jts_run_source','_jts_compile_source','_malloc','_free']" `
  -s EXPORTED_RUNTIME_METHODS="['ccall','cwrap','UTF8ToString','stringToUTF8','lengthBytesUTF8','FS']" `
  -s STACK_SIZE=1048576 `
  -o playground/jts.js `
  @srcs

Copy-Item "playground/jts.wasm" "playground/jts.bin" -Force
Write-Host "Built playground/jts.js, playground/jts.wasm, and playground/jts.bin"
Write-Host "Deploy the playground/ directory to Cloudflare Pages (free static hosting)."