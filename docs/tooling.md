# JTS GO — Tooling Guide

JTS GO ships a single `jts` binary that includes a compiler, bytecode VM,
profiler, benchmark runner, package manager, test runner, formatter, linter,
language server, standalone executable builder, and native FFI. This guide
covers each command with verified examples.

---

## Command overview

```text
jts <file.jts>                 Compile and run
jts run <file.jts>             Same as above
jts build <file.jts>           Compile to .jbc bytecode
jts build --exe <file> [out]   Build a standalone executable
jts test [dir]                 Run .jts tests (default: tests)
jts fmt <file.jts>             Format in place (4-space indent)
jts lint <file.jts>            Report warnings
jts lsp                        Language server (JSON-RPC over stdio)
jts profile <file> [--top N]   Call/instruction profile
jts bench <file> [--runs N]    Timed benchmark (default 5 runs)
jts pkg init|add|list|remove|update   Scroll package manager
jts init / jts new <name>      Project and file scaffolding
jts                            Interactive REPL
```

Run `jts --help` for the built-in summary.

---

## Profiler

`jts profile` runs a script with per-function call and instruction counters and
prints a report when the script finishes.

```bash
jts profile fib.jts --top 10
```

```text
55
Profile report (top by instructions):
fib calls=177 instructions=2385
<script> calls=1 instructions=8
Total instructions: 2393
Functions profiled: 2
Elapsed: 0.389 ms
```

`--top N` limits the report (default 20). The same data is available from JTS
code through four natives:

| Native | Purpose |
| :--- | :--- |
| `profile_start()` | begin counting |
| `profile_stop()` | stop counting |
| `profile_reset()` | clear counters |
| `profile_report([top_n])` | return the report as a string |

```jts
func fib(n)
    if n <= 1
        return n
    end
    return fib(n - 1) + fib(n - 2)
end

profile_start()
say(fib(10))          # 55
profile_stop()
say(profile_report(1))
```

```
Profile report (top by instructions):
fib calls=177 instructions=2385
Total instructions: 2392
```

Counter updates are skipped while the profiler is disabled, so normal execution
is unaffected.

---

## Benchmarking

`jts bench` runs the whole script several times and reports wall-clock timings
measured with a high-resolution timer. Program output is printed for each run.

```bash
jts bench loop.jts --runs 3
```

```text
499500
Run 1: 0.663 ms
499500
Run 2: 0.454 ms
499500
Run 3: 0.374 ms
Runs: 3  Best: 0.374 ms  Average: 0.497 ms
```

Use cryptography-strength timing for relative comparisons only; OS scheduling
still affects the numbers.

---

## Package manager (`jts pkg`)

Packages in JTS GO are **scrolls**: `.jts` source files that export functions
and values. The package manager stores them in `scrolls/` and records their
sources in `jts.json`.

### Create a project manifest

```bash
jts pkg init my-app
```

```text
Created: jts.json
Created: scrolls/
```

The generated `jts.json`:

```json
{
  "name": "my-app",
  "version": "1.0.0",
  "dependencies": {}
}
```

### Install a package

```bash
# From a local file
jts pkg add mathx vendor/mathx.jts

# From a URL
jts pkg add mathx https://example.com/mathx.jts

# Name only: searches ./mathx.jts and ./vendor/mathx.jts
jts pkg add mathx
```

The file is copied to `scrolls/mathx.jts` (dotted names such as `math.stats`
create subdirectories), compile-checked, and recorded in `jts.json`. If the
download or compile check fails, the partial file is removed.

### Use an installed scroll

```jts
bring mathx
say(mathx.square(7))    # 49
```

Nothing is loaded automatically — `bring` is required in the CLI, the REPL and
the browser. See [Scrolls and Explicit Imports](scrolls.md).

### Inspect and maintain

```bash
jts pkg list             # installed dependencies + scroll files
jts pkg update           # refresh all packages from recorded sources
jts pkg update mathx     # refresh one package
jts pkg remove mathx     # delete scroll and manifest entry
```

---

## Test runner

```bash
jts test tests
```

The runner executes every `.jts` file in the directory. A file passes when it
exits with status `0`; non-zero exit status counts as a failure. The final line
summarizes the run:

```text
38 passed, 3 failed, 3 skipped (of 44 files)
```

Files whose names are registered as long-running server tests are skipped.
Tests can use ordinary `say`, `try` / `catch`, atoms, and file I/O.

---

## Formatter and linter

```bash
jts fmt main.jts     # rewrites the file with 4-space indentation
jts lint main.jts    # prints warnings, does not modify the file
```

`jts fmt` is intentionally conservative: it normalizes indentation and spacing
without changing program behavior. `jts lint` reports suspicious constructs
such as unused locals and unreachable code.

---

## Standalone executables

`jts build --exe` embeds the compiled bytecode into a copy of the `jts` binary,
producing a single-file application that runs without the `.jts` source or a
separate `.jbc` file.

```bash
jts build --exe app.jts
# creates app.exe on Windows (app on other platforms)

jts build --exe app.jts dist/myapp
```

The executable understands its embedded payload and otherwise behaves like the
normal VM. This is native-only; the browser build reports that the command is
unavailable.

---

## Language server (`jts lsp`)

`jts lsp` speaks JSON-RPC 2.0 over stdin/stdout using `Content-Length` framing.
It is suitable for editors that support a generic stdio language server.

Features:

- **Diagnostics** on open and change (scanner/compiler errors with line numbers)
- **Completion** for keywords, built-ins, locals, and class members
- **Hover** for identifiers, functions, and built-ins
- **Definition** for user-defined functions, classes, and variables
- **Shutdown** / **exit** with clean status `0`

A minimal editor configuration:

```json
{
  "command": "jts",
  "args": ["lsp"],
  "transport": "stdio"
}
```

The server keeps documents in memory; it does not modify files.

---

## Native FFI

Native builds can load shared libraries and call C functions. FFI is unavailable
in the browser (attempts raise catchable errors).

```jts
lib = ffi_load("kernel32.dll")          # Windows example
tick = ffi_func(lib, "GetTickCount")
say(ffi_call_i(tick))                   # milliseconds since boot
ffi_free(lib)
```

| Function | Purpose |
| :--- | :--- |
| `ffi_load(path)` | load a DLL/`.so`, return a library id |
| `ffi_func(lib, name)` | resolve a symbol, return a function id |
| `ffi_call_i(fn[, a1..a4])` | call with up to 4 integer args, return int64 |
| `ffi_call_s(fn[, a1..a4])` | call returning a C string |
| `ffi_free(lib)` | unload a library |

Arguments are passed as 64-bit integers, so pointers must be obtained from other
FFI calls or natives. All FFI errors are catchable.

---

## Building the browser runtime

The WebAssembly build lives in `playground/` and runs entirely client-side.

```bash
# POSIX shell with emsdk active
./scripts/build-wasm.sh

# Windows PowerShell with emsdk active
powershell -File scripts/build-wasm.ps1
```

Outputs:

- `playground/jts.js` — Emscripten glue
- `playground/jts.wasm` — runtime
- `playground/jts.bin` — copy of the WASM served through `Module.locateFile`

Deploy the folder to any static host. For Cloudflare Pages:

```bash
npx wrangler pages deploy playground --project-name jts-playground
```

The page runs programs through `jts_run_source` and keeps input inline in the
terminal. No server, account, or build step is required at runtime.

### Browser limitations

| Feature | Browser behavior |
| :--- | :--- |
| Threads | `thread_spawn` runs synchronously |
| FFI | catchable "not available" error |
| Native GUI | catchable error |
| Sockets / HTTP servers | not available |
| File I/O | in-memory (MEMFS), works per session |
| HTTPS requests | synchronous XHR (CORS rules apply) |

---

## Native build

Windows (MSVC):

```bat
scripts\build.ps1
```

POSIX (cc/clang):

```bash
sh scripts/build.sh
```

Both produce `bin/<platform>/jts` (plus `jtsc` and `jtsvm` aliases).

---

## See also

- [Advanced language features](advanced-features.md)
- [Regex and list algorithms](regex-and-algorithms.md)
- [Built-in functions](builtins.md)
