param(
    [switch]$Staging,
    [string]$AccountId = "2f81e1da4e374a120a2e1755ece1eb7e"
)
$ErrorActionPreference = "Stop"

# Builds the WASM runtime, patches the optional ctor export, embeds scroll
# sources, and deploys the playground to stable or staging on Cloudflare Pages.
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$playground = Join-Path $root "playground"
$emsdk = "F:\vhtemp\emsdk2"

Write-Host "== JTS GO playground deploy ==" -ForegroundColor Cyan
cmd /c "call $emsdk\emsdk_env.bat >nul 2>&1 && powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build-wasm.ps1"
if ($LASTEXITCODE -ne 0) { throw "WASM build failed" }

python "F:\vhtemp\patchjts.py"
if ($LASTEXITCODE -ne 0) { throw "jts.js patch failed" }

$project = if ($Staging) { "jts-playground-staging" } else { "jts-playground" }
$stage = Join-Path $env:TEMP "jts-deploy-$project"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item (Join-Path $playground "*") $stage -Recurse -Force

$env:CLOUDFLARE_ACCOUNT_ID = $AccountId
npx --yes wrangler pages deploy $stage --project-name $project --commit-dirty=true
if ($LASTEXITCODE -ne 0) { throw "Deploy failed" }

Write-Host "Deployed $project" -ForegroundColor Green
