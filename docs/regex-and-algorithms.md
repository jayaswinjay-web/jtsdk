# JTS GO — Regex and List Algorithms

JTS GO includes a small regular-expression engine and a set of higher-order
list helpers. All regex functions are native (no scroll/import needed) and work
on Unicode code points in both native and browser builds.

---

## Regular expressions

### Argument order

Every regex function takes the **text first** and the **pattern second**:

```jts
regex_match(text, pattern[, flags])
```

This matches `regex_replace` and `regex_split`, and is the order used throughout
this documentation.

### Functions

| Function | Returns | Description |
| :--- | :--- | :--- |
| `regex_match(text, pattern[, flags])` | bool | `true` only when the **whole** text matches |
| `regex_search(text, pattern[, flags])` | bool | `true` when the pattern matches anywhere |
| `regex_find(text, pattern[, flags])` | string | first match, or `void` |
| `regex_find_all(text, pattern[, flags])` | list | every non-overlapping match |
| `regex_replace(text, pattern, replacement[, flags])` | string | replace every match |
| `regex_split(text, pattern[, flags])` | list | split on every match |

The optional `flags` argument is a string. Currently `"i"` enables
case-insensitive matching.

```jts
say(regex_match("abc123", "[a-z]+[0-9]+"))     # true
say(regex_match("abc", "[a-z]+[0-9]+"))        # false
say(regex_search("abc123", "[0-9]{3}"))        # true
say(regex_find("abc123", "[0-9]+"))            # 123
say(regex_find_all("a1 b2 c3", "[0-9]"))       # [1, 2, 3]
say(regex_replace("hello world", "o", "0"))    # hell0 w0rld
say(regex_split("a1b2c", "[0-9]"))             # [a, b, c]
say(regex_match("ABC", "[a-z]+", "i"))         # true
```

`regex_match` must consume the entire text; use `regex_search` for a substring
test.

### Replacement groups

Use `$0` for the whole match and `$1` … `$9` for capture groups:

```jts
say(regex_replace("2026-12-11",
                  "([0-9]{4})-([0-9]{2})-([0-9]{2})",
                  "$3/$2/$1"))
# 11/12/2026
```

### Supported syntax

| Syntax | Meaning |
| :--- | :--- |
| `abc` | literal characters |
| `.` | any character |
| `[abc]`, `[a-z]`, `[^0-9]` | character classes, ranges, negation |
| `\d`, `\D` | digit / non-digit |
| `\w`, `\W` | word character / non-word |
| `\s`, `\S` | whitespace / non-whitespace |
| `\b`, `\B` | word boundary / non-boundary |
| `^`, `$` | start / end of text |
| `(...)` | capturing group (max 16) |
| `(?:...)` | non-capturing group |
| `a|b` | alternation |
| `*`, `+`, `?` | zero-or-more, one-or-more, optional |
| `{n}`, `{n,}`, `{n,m}` | counted repetition (max 1000) |
| escapes such as `\.` | literal special characters |

Patterns are compiled to a small instruction program. The matcher has a bounded
step limit (4,000,000 instructions per attempt) and reports a catchable error if
a pattern is invalid or the limit is exceeded.

```jts
try
    say(regex_match("x", "(unclosed"))
catch e
    say("bad pattern: " + e)
end
```

### Unicode

Text and patterns are decoded to code points before matching, and matches are
encoded back to UTF-8. This means `regex_find_all("தமிழ்", "[ங-ஜ]")` works on
characters, not bytes.

---

## List algorithms

These functions accept a list and a JTS function (closure, lambda, or named
function).

| Function | Signature | Result |
| :--- | :--- | :--- |
| `map_list` | `map_list(list, fn)` | new list of `fn(item)` |
| `filter_list` | `filter_list(list, fn)` | new list of items where `fn(item)` is truthy |
| `reduce_list` | `reduce_list(list, fn, initial)` | fold with `fn(acc, item)` |
| `sort_by` | `sort_by(list, keyfn)` | new list sorted by `keyfn(item)` |
| `min_by` | `min_by(list, keyfn)` | item with the smallest key |
| `max_by` | `max_by(list, keyfn)` | item with the largest key |
| `find_index` | `find_index(list, fn)` | index of the first match, or `-1` |
| `any_match` | `any_match(list, fn)` | `true` if any item matches |
| `all_match` | `all_match(list, fn)` | `true` if every item matches |

```jts
xs = [1, 2, 3, 4]

say(map_list(xs, func(x) return x * 2 end))          # [2, 4, 6, 8]
say(filter_list(xs, func(x) return x % 2 == 0 end))  # [2, 4]
say(reduce_list(xs, func(a, b) return a + b end, 0)) # 10

people = [{"name": "Ada", "age": 36}, {"name": "Alan", "age": 41}]
by_age = sort_by(people, func(p) return p["age"] end)
say(by_age[0]["name"])                               # Ada
say(min_by(people, func(p) return p["age"] end)["name"])
say(find_index(xs, func(x) return x == 3 end))       # 2
say(any_match(xs, func(x) return x > 3 end))         # true
say(all_match(xs, func(x) return x > 0 end))         # true
```

`sort_by` is stable and supports numeric and string keys. The older `sort(list)`
sorts a list of numbers **in place** and returns the same list:

```jts
xs = [3, 1, 2]
say(sort(xs))       # [1, 2, 3]
say(xs)             # [1, 2, 3]
```

Lambdas are ordinary functions with expression bodies:

```jts
double = func(x) return x * 2 end
say(double(21))     # 42
```

---

## See also

- [Advanced language features](advanced-features.md)
- [Built-in functions](builtins.md)
- [Tooling](tooling.md)
