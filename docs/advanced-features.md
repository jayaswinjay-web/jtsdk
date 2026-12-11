# JTS GO — Advanced Language Features

This guide covers the language features added in the 2026 release: generics,
abstract classes, namespaces, visibility, finalizers, `defer`, operator
overloading, typed containers, threads, and runtime guarantees.

Every example in this page is valid JTS GO and was verified with the native
compiler. Browser notes are marked where the WebAssembly runtime differs.

---

## Table of contents

1. [Generic functions](#1-generic-functions)
2. [Abstract classes, virtual and override](#2-abstract-classes-virtual-and-override)
3. [Namespaces](#3-namespaces)
4. [Visibility: public, protected, private](#4-visibility-public-protected-private)
5. [Finalizers (`destroy`)](#5-finalizers-destroy)
6. [Defer](#6-defer)
7. [Operator overloading](#7-operator-overloading)
8. [Typed containers](#8-typed-containers)
9. [Threads and atomics](#9-threads-and-atomics)
10. [Runtime guarantees](#10-runtime-guarantees)

---

## 1. Generic functions

Generic functions declare type parameters in angle brackets after the function
name. Type parameters can be used in parameter annotations and in the return
annotation.

```jts
func identity<T>(x: T) -> T
    return x
end

say(identity(42))          # 42
say(identity("hello"))     # hello
say(type_params(identity)) # [T]
```

Type checking happens at runtime, so a mismatch is a **catchable** error rather
than a compile error:

```jts
func same<T>(a: T, b: T) -> T
    return a
end

try
    say(same(1, "x"))
catch e
    say("caught: " + e)    # caught: ... expected int ... got string
end
```

Multiple type parameters are allowed:

```jts
func pair<A, B>(first: A, second: B) -> A
    say(type_params(pair))  # [A, B]
    return first
end

say(pair(1, "one"))         # 1
```

### Annotation names

| Annotation | Matches |
| :--- | :--- |
| `int`, `integer` | integers and integral floats (`2.0` counts as `int`) |
| `number` | any numeric value (int or float) |
| `string` | strings |
| `bool`, `boolean` | booleans |
| `list`, `dict`, `set` | the matching container |
| `function` | functions and closures |
| `instance` | class instances |
| `tensor`, `matrix` | tensor and matrix values |
| `any` | anything |

### Bytecode compatibility

Generic metadata is stored in `.jbc` **version 3** files (magic `JTS3`). The VM
still loads version 1 and version 2 bytecode.

---

## 2. Abstract classes, virtual and override

An `abstract class` cannot be instantiated. An `abstract func` declares a
method that subclasses must implement.

```jts
abstract class Shape
    abstract func area(self) -> number
end

class Square extends Shape
    func init(self, side)
        self.side = side
    end
    func area(self)
        return self.side * self.side
    end
end

say(new Square(3).area())   # 9
```

Instantiating an abstract class, or a subclass that does not implement every
abstract method, raises a catchable runtime error.

```jts
abstract class Animal
    abstract func speak(self)
end

try
    a = new Animal()
catch e
    say("cannot instantiate: " + e)
end
```

`virtual func` marks a method as intentionally overridable. `override func`
asserts that a superclass method exists; the compiler checks it when the class
is defined.

```jts
class Base
    virtual func name(self)
        return "base"
    end
end

class Child extends Base
    override func name(self)
        return "child"
    end
end

say(new Child().name())     # child
```

If `override` is used and no matching superclass method exists:

```jts
class Broken
    override func missing(self)
        return 1
    end
end
# The program stops here with:
# Method 'missing' does not override any superclass method.
```

This check runs when the class definition executes; it is not a catchable
runtime error.

---

## 3. Namespaces

`namespace` groups functions and values under a dotted name. The body is a
normal block; top-level definitions become members of the namespace.

```jts
namespace geometry
    func circle_area(r)
        return 3.14159 * r * r
    end
end

say(geometry.circle_area(2))  # 12.5664
```

A namespace body accepts **only `func` definitions**. Variables, classes, and
nested namespaces are not allowed inside it; use a scroll (module) when you need
to group data or classes. Each function becomes a member of the namespace object,
which is stored in a global of the same name.

```jts
namespace app_math
    func double(x)
        return x * 2
    end
end

say(app_math.double(21))      # 42
```

---

## 4. Visibility: public, protected, private

Methods can be prefixed with a visibility keyword:

```jts
class Account
    func init(self, cents)
        self._cents = cents          # fields starting with _ are private
    end

    public func balance(self)
        return self._cents
    end

    private func secret(self)
        return 42
    end

    protected func audit(self)
        return self._cents
    end
end
```

| Modifier | Accessible from |
| :--- | :--- |
| `public` (default) | anywhere |
| `protected` | the class and its subclasses |
| `private` | the declaring class only |

Fields whose names start with `_` are **private**: reading or writing them from
outside the class raises a catchable error.

```jts
a = new Account(100)
say(a.balance())      # 100
say(a.pub)            # works for public fields

try
    say(a._cents)
catch e
    say("private field: " + e)
end

try
    say(a.secret())
catch e
    say("private method: " + e)
end
```

Inside a method, private members of the same class are accessible, so
`balance()` can read `self._cents`.

---

## 5. Finalizers (`destroy`)

A method named `destroy` is a finalizer. It is called once when the instance is
collected by the garbage collector, and also by scope-exit cleanup for tracked
locals.

```jts
class Resource
    func init(self, name)
        self.name = name
        say("open " + name)
    end

    func destroy(self)
        say("close " + self.name)
    end
end

func use()
    r = new Resource("file")
    say("working")
end

use()
# open file
# working
# close file
```

Finalizers must not rely on a particular collector timing when the instance is
stored in a global or container; they run when the object becomes unreachable
or at interpreter shutdown.

---

## 6. Defer

`defer <statement>` registers a thunk that runs when the enclosing scope or
function exits. Defers run in **last-in, first-out** order.

```jts
func work()
    defer say("cleanup 1")
    defer say("cleanup 2")
    say("body")
    return 1
end

say(work())
# body
# cleanup 2
# cleanup 1
# 1
```

Defers inside a block run when the block ends:

```jts
if true
    defer say("block done")
    say("inside")
end
# inside
# block done
```

> **Limitation:** defers currently run on normal return and block exit, but
> **not** when an exception unwinds the function. Use `try` / `finally` for
> cleanup that must run on errors:
>
> ```jts
> try
>     risky()
> finally
>     say("always runs")
> end
> ```

---

## 7. Operator overloading

Define methods with reserved names to overload operators. Binary operators try
the left operand first and then the reflected (`_r...`) method on the right
operand.

| Method | Operator |
| :--- | :--- |
| `_add`, `_radd` | `+` |
| `_sub`, `_rsub` | `-` |
| `_mul`, `_rmul` | `*` |
| `_div`, `_rdiv` | `/` |
| `_mod`, `_rmod` | `%` |
| `_eq` | `==` |
| `_ne` | `!=` |
| `_lt` | `<` |
| `_gt` | `>` |
| `_le` | `<=` |
| `_ge` | `>=` |
| `_str` | used by `say`, `str`, string concatenation |

```jts
class Vec
    func init(self, x, y)
        self.x = x
        self.y = y
    end

    func _add(self, other)
        return new Vec(self.x + other.x, self.y + other.y)
    end

    func _mul(self, factor)
        return new Vec(self.x * factor, self.y * factor)
    end

    func _eq(self, other)
        return self.x == other.x and self.y == other.y
    end

    func _str(self)
        return "Vec(" + str(self.x) + ", " + str(self.y) + ")"
    end
end

a = new Vec(1, 2)
b = new Vec(3, 4)
say(a + b)          # Vec(4, 6)
say(a * 3)          # Vec(3, 6)
say(a == b)         # false
```

---

## 8. Typed containers

Typed containers wrap a list, dict, or set and validate every inserted value.
The element type is a string: `"int"`, `"number"`, `"string"`, `"bool"`, or
`"any"`.

```jts
scores = typed_list("int")
typed_append(scores, 10)
typed_append(scores, 20)
say(typed_len(scores))     # 2
say(typed_get(scores, 0))  # 10

try
    typed_append(scores, "bad")
catch e
    say("rejected: " + e)
end
```

Typed dictionaries and sets:

```jts
ages = typed_dict("int")
typed_dict_set(ages, "ada", 36)
say(typed_dict_get(ages, "ada"))   # 36

tags = typed_set("string")
typed_set_add(tags, "jts")
say(typed_set_contains(tags, "jts"))  # true
```

| Function | Purpose |
| :--- | :--- |
| `typed_list(type)` | create a typed list |
| `typed_append(list, value)` | append with type check |
| `typed_get(list, index)` | read an element |
| `typed_len(list)` | element count |
| `typed_list_set(list, index, value)` | replace with type check |
| `typed_dict(type)` | create a typed dict |
| `typed_dict_set(dict, key, value)` | insert with type check |
| `typed_dict_get(dict, key)` | read (void when missing) |
| `typed_set(type)` | create a typed set |
| `typed_set_add(set, value)` | insert with type check |
| `typed_set_contains(set, value)` | membership test |

Type mismatches are catchable errors; the container is left unchanged.

---

## 9. Threads and atomics

Native builds use real OS threads. Shared counters should use atomics.

```jts
counter = atomic_new(0)

thread_spawn(func()
    for i of 0 to 1000
        atomic_add(counter, 1)
    end
end)

thread_join(0)
say(atomic_get(counter))   # 1000
```

`thread_spawn` accepts a function plus optional arguments and returns a thread
id. `thread_join(id)` waits and returns the function's return value, or `void`.

```jts
a = atomic_new(0)
b = atomic_new(0)

t = thread_spawn(func(x)
    atomic_add(a, x)
    atomic_set(b, x * 2)
end, 21)

thread_join(t)
say(atomic_get(a))   # 21
say(atomic_get(b))   # 42
```

| Function | Purpose |
| :--- | :--- |
| `atomic_new(value)` | create an atomic integer cell |
| `atomic_get(cell)` | read |
| `atomic_set(cell, value)` | write |
| `atomic_add(cell, delta)` | atomic add |
| `atomic_inc(cell)` / `atomic_dec(cell)` | add/subtract one |
| `thread_spawn(fn[, args...])` | start a thread, return id |
| `thread_join(id)` | wait, return result |
| `thread_yield()` | yield the CPU |

> **Browser note:** WebAssembly builds have no OS threads. `thread_spawn` runs
> the function immediately and `thread_join` returns its result, so threaded
> code produces the same output but is not parallel.

---

## 10. Runtime guarantees

### Mark-and-sweep garbage collection

The VM uses a mark-sweep collector with precise roots for the stack, globals,
open upvalues, closures, threads, and GUI callbacks. Large allocation loops no
longer leak memory.

### Catchable runtime errors

Runtime failures raise values that can be handled with `try` / `catch`:

- division by zero
- type and argument mismatches
- typed-container violations
- generic type mismatches
- index errors
- filesystem and network errors

Uncaught errors print a message and stack trace and exit with status `70`.

```jts
try
    say(1 / 0)
catch e
    say("caught: " + e)   # caught: Division by zero.
end
```

### Exact 64-bit integers

Integer literals and integer arithmetic use a distinct `int64` value type.
Large values such as `9007199254740993` stay exact. `type()` reports numbers as
`int` while they are integral, and `number` once they have a fractional part.

### Unicode strings

Strings store Unicode code points. `len("தமிழ்")` is `5`, indexing returns one
code point, and regex functions operate on code points rather than bytes.

### Falsy empty collections

Empty strings, lists, dicts, and sets are falsy; non-empty ones are truthy,
along with `false`, `void`, `0`, and `0.0`.

```jts
if []
    say("never")
else
    say("empty list is falsy")
end
```

### `.jbc` v3

The bytecode format now carries generic type metadata. Version 1 and 2 files
remain loadable, and version 3 files run on native and WebAssembly builds.

---

## See also

- [Tooling: profiler, bench, package manager, LSP](tooling.md)
- [Regex and list algorithms](regex-and-algorithms.md)
- [Windows GUI widgets](gui-widgets.md)
- [Built-in functions](builtins.md)
