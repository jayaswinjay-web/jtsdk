# Bootstrap status and roadmap

## What works now

The transpiler (`bootstrap/transpile.jts`, ~1200 lines of JTS GO) compiles JTS
GO to C, and it compiles itself to a fixed point:

```
stage 1   jts.exe (C VM)         runs transpile.jts on itself  -> stage1.c
stage 2   jts_transpile.exe      compiles itself               -> stage2.c
stage 3   jts_transpile2.exe     compiles itself               -> stage3.c
                                    stage2.c == stage3.c
```

`bootstrap/build.ps1` runs the whole chain and exits non-zero unless the fixed
point is reached, so it doubles as the regression test for the bootstrap.

Language coverage: **26 of 29** tutorial and example programs compile.
Supported: numbers, strings, arithmetic, comparison, logical operators, if /
elif / else, while, for over ranges and iterables, functions, return,
assignment (+=, index assignment), lists, dicts, closures are NOT supported,
`del`, and the builtins `say ask str len type number append keys values
has_key clear join read_file write_file exit int float del args`.

The string methods are all there too: `trim upper lower contains starts_with
ends_with replace split join repeat substring find len`.

## Known gaps

Three programs still do not transpile. All three are real language features,
not codegen bugs.

### 1. Sets — `tutorials/08_dicts_sets.jts`

Needs set literals `{1, 2, 3}`, `set.add(x)`, and the operators `&` (intersect),
`-` (difference), `|` (union), plus `list(set)` and `len(set)`.

This is the smallest of the three. A set can be a dict with value `true` as its
backing store, which reuses everything just built:

- `{1, 2, 3}` — a dict literal with no values; transpiler would need to
  recognise the bare-key form, which currently already parses
  (`pdict` tolerates a missing `:` and defaults the value).
- `set.add(x)` -> `jts_dict_set(d, x, jts_bool(true))`
- `a & b` -> intersect: iterate a's keys, keep those in b
- `a - b` -> difference; `a | b` -> union
- `list(s)` -> `jts_dict_keys(s)`
- `len(s)` -> already works, `jts_list_len` handles dicts

The ambiguity to watch: `{}` is already a dict literal, and `{1, 2, 3}` would
now be ambiguous between a set and a dict with nil values. JTS GO resolves it
by context; the transpiler can treat a brace literal whose entries have no `:`
as a set and give it value `true`, which is the only reading that makes
`len()` and `&` behave sensibly.

### 2. Classes — `tutorials/09_classes.jts`

Needs `class Name`, `extends`, `new Name(...)`, `self.field` read and write,
`super.init(...)`, and method dispatch that respects overriding.

This is the largest remaining item. It requires first-class function values,
which the runtime does not have yet — `VAL_FUNC` is declared in the enum but
nothing produces or calls one.

Design sketch:

- **Representation.** An object is a dict whose `"__class"` entry names its
  class, and whose own keys are the instance fields. `self.x = v` becomes
  `jts_index_set(self, "x", v)`; `self.x` becomes `jts_index(self, "x")`, so
  the field machinery already written covers instances.
- **First-class functions.** Add a `JtsFn` struct (function pointer plus a
  `self` binding) and put it in the union's `as.func`. `VAL_FUNC` already
  exists for this.
- **Methods.** A class becomes a dict of name -> function value. Constructing
  one builds the method table, walking the `extends` chain so a subclass
  table starts as a copy of its parent's (which gives overriding for free).
- **Dispatch.** `obj.m(...)` compiles to `jts_call_method(obj, "m", args)`,
  which looks the name up in the method table and calls it with `self` bound.
  Because the table is a copy of the parent's, a subclass's `speak` shadows the
  parent's without any extra lookup logic.
- **Construction.** `new Dog(name)` becomes
  `jts_new_object(class_table_Dog, name)`, which makes an empty instance dict,
  stamps `"__class"`, then calls the table's `init` with `self` pre-bound.
- **`super`.** `super.init(self, a, b)` becomes a direct call to the parent
  table's `init` with `self` bound. Since the transpiler knows the class
  hierarchy statically, it can emit the parent table by name.

The transpiler side needs a `class` statement form: parse the header, record
the name and parent, and emit the method table rather than a C function.
Method bodies are then parsed with `self` registered as a parameter so the
existing function machinery handles them.

### 3. GUI builtins — `examples/task_manager.jts`

Needs `win btn lbl txt on show set_text get_text`. These call into
`src/gui/gui_win32.c` and open a real window, so they cannot be exercised by a
headless transpile-and-run test even once they parse. Worth transpiling for
parse coverage, but it will not be verifiable end to end without a display.

## The last un-bootstrapped piece

`jts_runtime.c` is still hand-written C. The compiler is self-hosted; the
runtime it targets is not written in JTS GO yet. Closing that would mean giving
the generated code FFI access to the host process, at which point the runtime
could be JTS GO too and the chain would be closed end to end.
