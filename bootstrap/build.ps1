# JTS GO Bootstrap Build
#
# Demonstrates the full self-hosting pipeline:
#
#   stage 0  jts.exe (C VM)  --runs-->  transpile.jts
#   stage 1  transpile.jts    --emits--> stage1.c     --gcc-->  jts_transpile.exe
#   stage 2  jts_transpile.exe --emits--> stage2.c     --gcc-->  jts_transpile2.exe
#   stage 3  jts_transpile2.exe --emits--> stage3.c   (must equal stage2.c)
#
# The fixed point (stage2.c == stage3.c) is what "bootstrapped" means: the
# compiler written in JTS GO reproduces itself, so the native binary needs no
# C VM to compile further JTS GO programs.
#
# Usage:  powershell -ExecutionPolicy Bypass -File bootstrap\build.ps1

$ErrorActionPreference = "Stop"
$root    = Split-Path -Parent $PSScriptRoot
$gccDir  = "D:\w64devkit\w64devkit\bin"
$env:PATH = "$gccDir;" + $env:PATH
$gcc     = Join-Path $gccDir "gcc.exe"
$jts     = Join-Path $root "bin\win32\jts.exe"
$boot    = $PSScriptRoot
$work    = Join-Path $boot "build"

if (-not (Test-Path $work)) { New-Item -ItemType Directory -Path $work | Out-Null }

Write-Host "=== JTS GO Bootstrap ===" -ForegroundColor Cyan
Write-Host ""

# ---- runtime -----------------------------------------------------------------
Write-Host "[1/5] Building runtime (jts_runtime.c)"
& $gcc -O2 -std=c11 -I $boot -c (Join-Path $boot "jts_runtime.c") -o (Join-Path $work "jts_runtime.o")
if ($LASTEXITCODE -ne 0) { throw "runtime build failed" }
Write-Host "      ok" -ForegroundColor Green

# ---- stage 1: C VM runs the transpiler on itself -----------------------------
Write-Host "[2/5] stage1: jts.exe runs transpile.jts on itself"
& $jts run (Join-Path $boot "transpile.jts") (Join-Path $boot "transpile.jts") (Join-Path $work "stage1.c")
if ($LASTEXITCODE -ne 0) { throw "stage1 transpile failed" }
$stage1Lines = (Get-Content (Join-Path $work "stage1.c")).Count
Write-Host "      ok ($stage1Lines lines)" -ForegroundColor Green

# ---- stage 1 binary ----------------------------------------------------------
Write-Host "[3/5] Building native transpiler from stage1.c"
& $gcc -O2 -std=c11 -I $boot -o (Join-Path $work "jts_transpile.exe") (Join-Path $work "stage1.c") (Join-Path $work "jts_runtime.o")
if ($LASTEXITCODE -ne 0) { throw "stage1 native build failed" }
Write-Host "      ok" -ForegroundColor Green

# ---- stage 2: native transpiler compiles itself -------------------------------
Write-Host "[4/5] stage2: native transpiler compiles itself"
& (Join-Path $work "jts_transpile.exe") (Join-Path $boot "transpile.jts") (Join-Path $work "stage2.c")
if ($LASTEXITCODE -ne 0) { throw "stage2 transpile failed" }
$stage2Lines = (Get-Content (Join-Path $work "stage2.c")).Count
Write-Host "      ok ($stage2Lines lines)" -ForegroundColor Green

# ---- stage 3: prove the fixed point ------------------------------------------
Write-Host "[5/5] stage3: second native transpiler, checking fixed point"
& $gcc -O2 -std=c11 -I $boot -o (Join-Path $work "jts_transpile2.exe") (Join-Path $work "stage2.c") (Join-Path $work "jts_runtime.o")
if ($LASTEXITCODE -ne 0) { throw "stage2 native build failed" }
& (Join-Path $work "jts_transpile2.exe") (Join-Path $boot "transpile.jts") (Join-Path $work "stage3.c")
if ($LASTEXITCODE -ne 0) { throw "stage3 transpile failed" }

$a = Get-Content (Join-Path $work "stage2.c") -Raw
$b = Get-Content (Join-Path $work "stage3.c") -Raw

Write-Host ""
if ($a -ne $b) {
    Write-Host "NOT YET A FIXED POINT - stage2.c differs from stage3.c" -ForegroundColor Yellow
    exit 1
}

# ---- coverage report ---------------------------------------------------------
# The transpiler implements a subset of the language. Report what it still
# cannot compile so the gap stays visible instead of quietly rotting.
Write-Host ""
Write-Host "Language coverage (tutorials + examples):" -ForegroundColor Cyan
$files = @(Get-ChildItem (Join-Path $root "tutorials\*.jts")) + @(Get-ChildItem (Join-Path $root "examples\*.jts"))
$built = 0
$gaps = @{}
foreach ($f in $files) {
    $o = Join-Path $work ("cov_" + $f.BaseName + ".c")
    $err = & (Join-Path $work "jts_transpile.exe") $f.FullName $o 2>&1 | Select-Object -First 1
    if (-not $err) { $built++ }
    else {
        $gaps[$f.BaseName] = "$err"
    }
}
Write-Host ("  compiles: {0}/{1}" -f $built, $files.Count)
foreach ($k in ($gaps.Keys | Sort-Object)) {
    Write-Host ("  gap: {0,-22} {1}" -f $k, $gaps[$k]) -ForegroundColor DarkYellow
}

Write-Host ""
Write-Host "BOOTSTRAP COMPLETE - stage2.c == stage3.c (fixed point reached)" -ForegroundColor Green
Write-Host ""
Write-Host "The transpiler is written in JTS GO and compiles itself."
Write-Host "The native compiler needs no C VM:" -ForegroundColor Cyan
Write-Host "  bootstrap\build\jts_transpile.exe input.jts output.c"
Write-Host "  gcc -I bootstrap -o app output.c bootstrap\jts_runtime.c -lm"
