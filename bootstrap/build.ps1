# JTS GO Bootstrap Build Script
# Compiles the JTS GO -> C transpiler and builds the runtime.
# The transpiler itself is written in JTS GO (transpile.jts).
#
# Usage:
#   powershell -ExecutionPolicy Bypass -File bootstrap\build.ps1
#
# This script:
#   1. Compiles jts_runtime.c -> jts_runtime.o
#   2. Uses the existing JTS C VM to run transpile.jts (the transpiler)
#   3. The transpiler can compile other JTS GO programs to C
#   4. Links the compiled C against jts_runtime.o to produce native binaries
#
# The bootstrap chain:
#   C VM (jts.exe) -> runs transpile.jts -> produces .c files
#   gcc compiles .c + jts_runtime.c -> native binary

$GCC = "D:\w64devkit\w64devkit\bin\gcc.exe"
$JTS = "D:\jts programing language\bin\win32\jts.exe"
$BOOTSTRAP_DIR = "D:\jts programing language\bootstrap"
$RUNTIME_SRC = "$BOOTSTRAP_DIR\jts_runtime.c"
$RUNTIME_OBJ = "$BOOTSTRAP_DIR\jts_runtime.o"
$TRANSPILER_SRC = "$BOOTSTRAP_DIR\transpile.jts"

Write-Host "=== JTS GO Bootstrap Build ==="
Write-Host ""

# Step 1: Compile runtime
Write-Host "[1/3] Compiling JTS GO runtime (jts_runtime.c -> jts_runtime.o)..."
& $GCC -O2 -std=c11 -I $BOOTSTRAP_DIR -c $RUNTIME_SRC -o $RUNTIME_OBJ
if ($LASTEXITCODE -ne 0) {
    Write-Host "ERROR: Runtime compilation failed!" -ForegroundColor Red
    exit 1
}
Write-Host "  OK: $RUNTIME_OBJ" -ForegroundColor Green

# Step 2: Compile the transpiler itself (using C VM to run it on itself)
Write-Host ""
Write-Host "[2/3] Bootstrapping: running transpile.jts on itself via C VM..."
$TRANSPILER_C = "$BOOTSTRAP_DIR\transpile_boot.c"
& $JTS run $TRANSPILER_SRC $TRANSPILER_SRC $TRANSPILER_C
if ($LASTEXITCODE -ne 0) {
    Write-Host "ERROR: Transpiler self-compilation failed!" -ForegroundColor Red
    exit 1
}
Write-Host "  OK: Generated $TRANSPILER_C" -ForegroundColor Green

# Step 3: Compile the bootstrap transpiler
Write-Host ""
Write-Host "[3/3] Compiling bootstrap transpiler (gcc)..."
$TRANSPILER_EXE = "$BOOTSTRAP_DIR\jts_transpile.exe"
& $GCC -O2 -std=c11 -I $BOOTSTRAP_DIR -o $TRANSPILER_EXE $TRANSPILER_C $RUNTIME_OBJ -lm
if ($LASTEXITCODE -ne 0) {
    Write-Host "ERROR: Bootstrap transpiler compilation failed!" -ForegroundColor Red
    exit 1
}
Write-Host "  OK: $TRANSPILER_EXE" -ForegroundColor Green

Write-Host ""
Write-Host "=== Bootstrap Complete! ===" -ForegroundColor Cyan
Write-Host ""
Write-Host "The bootstrap chain is now:"
Write-Host "  C VM (jts.exe)          -> runs transpile.jts"
Write-Host "  transpile.jts -> .c     -> gcc -> jts_transpile.exe (native!)"
Write-Host ""
Write-Host "Usage:"
Write-Host "  # Using C VM (original):"
Write-Host "  jts run bootstrap\transpile.jts input.jts output.c"
Write-Host ""
Write-Host "  # Using native transpiler (bootstrapped):"
Write-Host "  bootstrap\jts_transpile.exe input.jts output.c"
Write-Host ""
Write-Host "  # Compile output:"
Write-Host "  gcc -I bootstrap -o program output.c bootstrap\jts_runtime.c -lm"
