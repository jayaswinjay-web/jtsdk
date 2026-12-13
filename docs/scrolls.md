# JTS GO — Scrolls and Explicit Imports

JTS GO has two kinds of reusable code:

1. **Built-in natives** — implemented in C and always available (`say`, `ask`,
   `len`, `sqrt`, `json_parse`, `read_file`, the regex and list helpers, …).
   They need **no** import.
2. **Scrolls** — ordinary `.jts` source files in `scrolls/`. Their functions and
   constants are **never** loaded automatically. A program must say
   `bring <name>` to execute a scroll and add its exports.

This rule is identical in the native CLI, the REPL, standalone executables and
the browser playground.

---

## Bringing a scroll

```jts
# Without this line, factorial is undefined:
bring math

say(factorial(5))         # 120
say(math.pi)              # 3.141592653589793
```

Available forms:

```jts
bring math                # scrolls/math.jts
bring math.stats          # scrolls/math/stats.jts (dotted path)
bring "path/to/scroll"    # explicit relative path
```

A scroll is executed at most once per process. Bringing the same scroll again
is a no-op, so it is safe to put `bring` at the top of every file.

### What happens without `bring`

```jts
say(factorial(5))
```

```
Undefined variable 'factorial'.
[line 1] in script
Runtime error.
```

This is a catchable runtime error:

```jts
try
    say(factorial(5))
catch e
    say("forgot to bring math: " + e)
end
bring math
say(factorial(5))         # 120
```

---

## Namespaced and flat access

After `bring math`, exports are available both as `math.<name>` and as flat
globals:

```jts
bring math
say(math.factorial(6))    # 720
say(factorial(6))         # 720
```

A scroll named `math` replaces the built-in `math("op", value)` dispatcher with
a namespace dictionary. Built-in natives such as `sin`, `sqrt` and
`file_exists` remain callable with no prefix.

---

## Standard scrolls

| Scroll | Highlights |
| :--- | :--- |
| `math` | `factorial`, `gcd`, `lcm`, `is_prime`, `clamp`, `lerp`, `log2`, `hypot`, constants `pi`, `e`, `tau` |
| `strings` | `reverse`, `is_palindrome`, `count_words`, `repeat`, `truncate`, `words` |
| `lists` | `flatten`, `unique`, `reversed`, `chunk`, `rotate`, `median` |
| `random` | `random`, `int_between`, `choice`, `sample`, `coin_flip` |
| `json` | `parse`, `stringify`, `load`, `save`, `pretty` |
| `os` | `get_env`, `current_dir`, `program_args`, `file_read`, `file_write` |
| `time` | `sleep_ms`, `epoch`, `stamp`, `today`, `clock_time` |
| `dates`, `fs`, `numbers`, `seq`, `sets`, `stats`, `text` | date, file, number, sequence, set, statistics and text helpers |

---

## Resolution order

For `bring foo`, the VM searches, in order:

1. the running script's directory (`<script_dir>/foo.jts`)
2. `<script_dir>/scrolls/foo.jts`
3. the installation directory and its parents
4. `<install_dir>/scrolls/foo.jts`
5. the current working directory

Dots become path separators, so `bring math.stats` resolves to
`scrolls/math/stats.jts`.

---

## Browser playground

The playground embeds the standard scroll sources in `scrolls.js`. When you
press Run, those files are written into Emscripten's in-memory filesystem —
they are **not executed**. The VM reads and runs one only when the program says
`bring <name>`, exactly as on the native compiler.

```jts
bring strings
say(strings.reverse("jts"))        # stj
```

---

## Packages (`jts pkg`)

`jts pkg add <name> <source>` copies a scroll into `./scrolls/<name>.jts` and
records the source in `jts.json`. Use it in code with `bring <name>`:

```bash
jts pkg add mathx vendor/mathx.jts
```

```jts
bring mathx
say(mathx.square(7))               # 49
```

---

## See also

- [Language specification](https://github.com/jayaswinjay-web/jtsdk/blob/main/LANGUAGE_SPEC.md#21-scrolls-packages)
- [Built-in functions](builtins.md)
- [Package manager](tooling.md#package-manager-jts-pkg)
- [Playground](https://jts-playground.pages.dev/) · [Staging](https://jts-playground-staging.pages.dev/)
