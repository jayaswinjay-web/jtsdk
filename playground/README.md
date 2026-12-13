# JTS GO Playground

Browser-based JTS GO playground, designed for free static hosting on Cloudflare Pages.

## What this is

- `index.html` - editor, stdin, output, examples, share links
- `jts.js` + `jts.bin` - WebAssembly runtime built from the JTS C core (generated)
- `scrolls.js` - generated copy of the standard scroll sources, installed into MEMFS only
- `favicon.ico` - local favicon so the deployed page has no broken asset requests

## Build the WASM runtime

Install [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html), activate it, then run:

```powershell
# Windows
./scripts/build-wasm.ps1
```

```sh
# Linux/macOS
sh scripts/build-wasm.sh
```

This generates `playground/jts.js` and `playground/jts.wasm`.

## Run locally

Serve the `playground/` directory with any static file server:

```sh
python -m http.server 8080 --directory playground
```

Then open `http://localhost:8080`.

## Deploy to Cloudflare Pages (free)

### Option A: GitHub integration

1. Push this repo to GitHub.
2. In Cloudflare Dashboard, create a Pages project from the repo.
3. Build command: `sh scripts/build-wasm.sh` (or install emsdk in CI; see workflow).
4. Build output directory: `playground`.

### Option B: Wrangler CLI

```powershell
# stable  -> https://jts-playground.pages.dev/
powershell -File scripts/deploy-playground.ps1

# staging -> private URL, requires the staging user and token
powershell -File scripts/deploy-playground.ps1 -Staging
```

### Option C: GitHub Actions

- `.github/workflows/deploy-playground.yml` deploys `main` to **stable**.
- `.github/workflows/deploy-playground-staging.yml` deploys the `staging` branch
  (or a manual `workflow_dispatch`) to the private **staging** project. Staging is
  protected by HTTP Basic Auth using the Pages secrets `STAGING_USER` and
  `STAGING_TOKEN`.

Set repository secrets:

- `CLOUDFLARE_API_TOKEN`
- `CLOUDFLARE_ACCOUNT_ID`

## Notes

- Runtime executes fully in the browser - no server compute required.
- Standard scrolls are **not** preloaded. `scrolls.js` writes their sources to
  MEMFS, and the VM executes a scroll only when the program says `bring <name>`.
- Staging is not linked from any public page. New compiler features are tested
  there with the credentials held by the project owner before reaching stable.
- `ask()` reads from the stdin panel in the playground.
- Socket-based `http_server/http_request` are not supported in browser WASM runtime.
- GUI builtins (`win/btn/lbl/...`) are not available in browser runtime.
