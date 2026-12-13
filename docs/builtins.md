# Built-in Functions

JTS GO comes with a set of built-in functions that are always available. You do not need to import anything.

## say()

Outputs a value to the console followed by a newline.

### Syntax

```
say(VALUE)
```

### Examples

```jts
# Print a string
say("Hello, World!")

# Print a number
say(42)
say(3.14)

# Print a boolean
say(true)
say(false)

# Print void
say(void)

# Print the result of an expression
say(10 + 5)          # 15
say("AB" + "CD")     # ABCD

# Print the result of a function call
say(len("JTS"))      # 3
```

### Building Messages

`say()` is most often used with string concatenation to display formatted messages:

```jts
name = "Alice"
age = 30
say("Name: " + name)
say("Age: " + age)
say(name + " is " + age + " years old")
```

## ask()

Reads a line from the user's keyboard and **auto-parses it** into the right type.

### Syntax

```
ask(PROMPT)
```

- `PROMPT` is a string displayed to the user before waiting for input. It is optional.

### Auto-Parsing

| User enters | `ask()` returns |
|-------------|-----------------|
| `true` | boolean `true` |
| `false` | boolean `false` |
| `void` | `void` |
| `42`, `3.14`, `-7` | number |
| `hello`, `123abc` | string |

Use `str()` to force any answer back to a string, or `number()` to convert a string.

### Examples

```jts
# Simple greeting
name = ask("Enter your name: ")
say("Hello, " + name + "!")
```

```
Enter your name: Alice
Hello, Alice!
```

```jts
# Reading a number (numeric input is parsed automatically)
age = ask("How old are you? ")
say("You said you are " + str(age) + " years old")
```

```jts
# Multiple inputs
first = ask("First name: ")
last = ask("Last name: ")
say("Full name: " + first + " " + last)
```

### Note

`ask()` parses the line: `true`, `false`, and `void` become those values, and
numeric text becomes a number. Anything else is returned as a string. Use
`type()` to inspect the result, `str()` to force a string, or `number()` to
convert explicitly.

```jts
age = ask("Enter age: ")   # entering 36 gives a number
say(type(age))             # int
```

## GUI builtins (Windows desktop)

These functions create native desktop windows and wire button callbacks. They block
until the window closes, so place any post-show logic after `show()`.

### win()

```
win(TITLE, WIDTH, HEIGHT) -> window_handle
```

Creates a top-level window and returns a numeric handle used as the parent for
widgets.

### lbl()

```
lbl(PARENT, TEXT, X, Y, W, H) -> widget_handle
```

Creates a static text label inside the given parent window.

### txt()

```
txt(PARENT, TEXT, X, Y, W, H) -> widget_handle
```

Creates a single-line text entry. The initial `TEXT` can be `""`.

### btn()

```
btn(PARENT, TEXT, X, Y, W, H) -> widget_handle
```

Creates a push-button.

### on()

```
on(WIDGET, CALLBACK)
```

Registers `CALLBACK` (a function defined with `func`) to run when the button is
clicked. The callback receives no arguments and runs in the same thread as the
window message loop — use `+=` (not plain `=`) to modify any top-level numeric
state from inside a callback.

### set_text() / get_text()

```
set_text(WIDGET, TEXT)
get_text(WIDGET) -> STRING
```

Update or read the current text of a widget. Use `set_text` to update labels or
buttons after the window is shown.

### show()

```
show(WINDOW)
```

Displays the window and enters a blocking message loop. The loop exits when the
window is closed. Any code after `show()` runs after the window closes.

### Extended widgets

```
chk(PARENT, TEXT, X, Y, W, H[, CHECKED]) -> widget_handle
slider(PARENT, X, Y, W, H, MIN, MAX)     -> widget_handle
pbar(PARENT, X, Y, W, H)                 -> widget_handle   # 0..100
combo(PARENT, X, Y, W, H)                -> widget_handle
```

```jts
is_checked(WIDGET) -> BOOL
set_checked(WIDGET, BOOL)
slider_value(WIDGET) -> NUMBER
set_slider(WIDGET, NUMBER)
set_progress(WIDGET, 0..100)
combo_add(WIDGET, TEXT)
combo_text(WIDGET) -> STRING
combo_set(WIDGET, INDEX)
combo_count(WIDGET) -> NUMBER
set_enabled(WIDGET, BOOL)
set_visible(WIDGET, BOOL)
close_win(WINDOW)
```

`on_change(WIDGET, CALLBACK)` registers a change handler for checkboxes,
sliders, combo boxes, and text controls. Callbacks take no arguments; read the
current value with the matching getter. See the
[GUI widget guide](gui-widgets.md) for complete examples.

### Example

```jts
w = win("Counter", 300, 200)
lbl_out = lbl(w, "Count: 0", 20, 20, 150, 24)
btn_inc = btn(w, "Add", 20, 60, 80, 36)

counter = 0

func increment()
    counter += 1
    set_text(lbl_out, "Count: " + str(counter))
end

on(btn_inc, increment)
show(w)
```

---

## len()

Returns the length (number of characters) of a string.

### Syntax

```
len(STRING)
```

### Examples

```jts
say(len("JTS"))          # 3
say(len("Hello"))        # 5
say(len(""))             # 0
say(len("Hello World"))  # 11
```

### Practical Uses

```jts
# Validate ask
name = ask("Enter your name: ")
if len(name) == 0
    say("You didn't enter anything!")
elif len(name) > 20
    say("Name is too long!")
else
    say("Hello, " + name + "!")
end
```

```jts
# Count characters
message = "JTS GO"
say("The message has " + len(message) + " characters")
# The message has 6 characters
```

```jts
# Use len() of a loop
text = "Hello"
i = 0
while i < len(text)
    say(text[i])    # Note: string indexing may not be available
    i = i + 1
end
```

## type()

Returns the type of a value as a string. This is useful for checking what kind of data you are working with.

### Syntax

```
type(VALUE)
```

### Return Values

| Value | type() returns |
|-------|----------------|
| `42` | `"number"` |
| `3.14` | `"number"` |
| `"hello"` | `"string"` |
| `true` | `"boolean"` |
| `false` | `"boolean"` |
| `void` | `"void"` |

### Examples

```jts
say(type(42))          # number
say(type(3.14))        # number
say(type("hello"))     # string
say(type(true))        # boolean
say(type(void))         # void
```

### Using type() in Conditions

Since `type()` returns a string, you can compare it:

```jts
value = "hello"

if type(value) == "string"
    say("It's a string!")
end

if type(42) == "number"
    say("42 is a number")
end
```

### Checking Multiple Types

```jts
func describe(value)
    t = type(value)
    if t == "string"
        say("String of length " + len(value))
    elif t == "number"
        say("A number")
    elif t == "boolean"
        if value
            say("Boolean: true")
        else
            say("Boolean: false")
        end
    else
        say("void")
    end
end

describe("hello")    # String of length 5
describe(42)         # A number
describe(true)       # Boolean: true
describe(void)        # void
```

## Combining Built-in Functions

The real power comes from combining these functions together.

```jts
# Interactive calculator
a_str = ask("Enter first number: ")
b_str = ask("Enter second number: ")

# Note: ask() returns strings. Arithmetic works because
# JTS GO handles number-string interactions.
say("You entered: " + a_str + " and " + b_str)
say("Type of first ask: " + type(a_str))
```

```jts
# Validate and process a name
name = ask("Enter your name: ")

if type(name) == "string"
    if len(name) > 0
        say("Welcome, " + name + "!")
        say("Your name has " + len(name) + " characters.")
    else
        say("Please enter a name.")
    end
end
```

```jts
# Quick type-checking utility
func print_type_info(value)
    say("Value: " + value)
    say("Type: " + type(value))
end

print_type_info("hello")
print_type_info(42)
print_type_info(true)
```

## Summary

| Function | Purpose | Returns |
|----------|---------|---------|
| `say(value)` | Output to console | Nothing (void) |
| `ask(prompt)` | Read user input | String |
| `len(value)` | Count characters (string) or elements (list/dict/set) | Number |
| `type(value)` | Check data type | String |
| `str(value)` / `string(value)` | Convert any value to string | String |
| `number(value)` / `float(value)` | Convert string to number | Number |
| `int(value)` | Convert to integer (truncates) | Number |
| `bool(value)` | Convert to boolean | Boolean |
| `list(value)` | Convert string/set/tensor to list | List |
| `read_file(path)` | Read file contents | String |
| `write_file(path, data)` | Write data to file | Nothing (void) |

## Conversion Functions

These functions convert values between different types.

### str(value) / string(value)

Converts any value to its string representation.

```jts
say(str(123))           # 123
say(str(true))          # true
say(str(void))           # void
say(str([1, 2, 3]))     # [1, 2, 3]
```

### number(value) / float(value)

Converts a string to a floating-point number.

```jts
say(number("42"))       # 42
say(number("3.5"))      # 3.5
say(float("3.5"))       # 3.5
```

### int(value)

Converts a value to an integer, truncating any fractional part.

```jts
say(int("42"))          # 42
say(int(3.99))          # 3
say(int("3.7"))         # 3
```

### bool(value)

Converts a value to a boolean following truthiness rules.

```jts
say(bool("x"))          # true
say(bool(""))           # false
say(bool(0))            # false
say(bool(1))            # true
```

### list(value)

Converts a string, set, tensor, or list to a new list.

```jts
say(list("abc"))        # [a, b, c]
say(list({1, 2, 3}))    # [1, 2, 3]
say(list([1, 2]))       # [1, 2] (copy)
```

## String Methods

String methods are called directly on string variables using dot notation.

### upper()
```jts
s = "hello"
say(s.upper())    # HELLO
```

### lower()
```jts
s = "HELLO"
say(s.lower())    # hello
```

### trim()
```jts
s = "  hello  "
say(s.trim())     # hello
```

### lstrip()
```jts
s = "  hello  "
say(s.lstrip())   # hello
```

### rstrip()
```jts
s = "  hello  "
say(s.rstrip())   # hello
```

### contains(substring)
```jts
s = "hello world"
say(s.contains("world"))    # true
say(s.contains("xyz"))      # false
```

### replace(old, new)
```jts
s = "hello world"
say(s.replace("world", "JTS"))    # hello JTS
```

### substring(start, end)
```jts
s = "hello"
say(s.substring(0, 3))    # hel
say(s.substring(1, 4))    # ell
```

### starts_with(prefix)
```jts
s = "hello world"
say(s.starts_with("hello"))    # true
say(s.starts_with("world"))    # false
```

### ends_with(suffix)
```jts
s = "hello world"
say(s.ends_with("world"))    # true
say(s.ends_with("hello"))    # false
```

### ljust(width)
```jts
s = "hi"
say(s.ljust(5))     # hi
```

### rjust(width)
```jts
s = "hi"
say(s.rjust(5))     # hi
```

### join(separator, list)
```jts
say(join("-", ["a", "b", "c"]))      # a-b-c
say(join(["a", "b"], "|"))           # a|b
say("-".join(["a", "b", "c"]))       # a-b-c
```

Joins a list of **strings** with a string separator. Both argument orders are
accepted; the method form `"sep".join(items)` works too. Elements must already
be strings — convert numbers first with a lambda such as
`map_list(xs, func(x) return str(x) end)`, otherwise a catchable error is
raised. `map_list` expects a JTS function/closure, not a native built-in.

---

## New built-in families (2026)

The following families were added in the 2026 release. See the linked guides for
details and examples. Built-in natives need no import; scroll functions always
require an explicit `bring` — see [Scrolls and Explicit Imports](scrolls.md).

### Regex — [full reference](regex-and-algorithms.md)

All regex functions take the **text first**, then the pattern:

```
regex_match(TEXT, PATTERN[, FLAGS])   -> BOOL    # whole-text match
regex_search(TEXT, PATTERN[, FLAGS])  -> BOOL    # substring match
regex_find(TEXT, PATTERN[, FLAGS])    -> STRING  # first match or void
regex_find_all(TEXT, PATTERN[, FLAGS])-> LIST
regex_replace(TEXT, PATTERN, REPLACEMENT[, FLAGS]) -> STRING
regex_split(TEXT, PATTERN[, FLAGS])   -> LIST
```

`FLAGS` may contain `"i"` for case-insensitive matching. Replacement strings
support `$0` … `$9` group references.

### List algorithms — [full reference](regex-and-algorithms.md)

```
map_list(LIST, FN)             -> LIST
filter_list(LIST, FN)          -> LIST
reduce_list(LIST, FN, INITIAL) -> VALUE
sort_by(LIST, KEY_FN)          -> LIST
min_by(LIST, KEY_FN)           -> VALUE
max_by(LIST, KEY_FN)           -> VALUE
find_index(LIST, FN)           -> NUMBER   # -1 when not found
any_match(LIST, FN)            -> BOOL
all_match(LIST, FN)            -> BOOL
```

### Typed containers — [full reference](advanced-features.md#8-typed-containers)

```
typed_list(TYPE)               -> typed list
typed_append(LIST, VALUE)
typed_get(LIST, INDEX)         -> VALUE
typed_len(LIST)                -> NUMBER
typed_list_set(LIST, INDEX, VALUE)

typed_dict(TYPE)               -> typed dict
typed_dict_set(DICT, KEY, VALUE)
typed_dict_get(DICT, KEY)      -> VALUE

typed_set(TYPE)                -> typed set
typed_set_add(SET, VALUE)
typed_set_contains(SET, VALUE) -> BOOL
```

`TYPE` is one of `"int"`, `"number"`, `"string"`, `"bool"`, `"any"`.

### Threads and atomics — [full reference](advanced-features.md#9-threads-and-atomics)

```
atomic_new(VALUE) -> CELL       atomic_get(CELL) -> NUMBER
atomic_set(CELL, VALUE)         atomic_add(CELL, DELTA)
atomic_inc(CELL)                atomic_dec(CELL)

thread_spawn(FN[, ARGS...]) -> ID
thread_join(ID) -> VALUE
thread_yield()
```

### Profiler — [full reference](tooling.md#profiler)

```
profile_start()              profile_stop()
profile_reset()              profile_report([TOP_N]) -> STRING
```

### Error objects

```
error_new(TYPE, MESSAGE) -> ERROR
error_type(ERROR)        -> STRING
error_message(ERROR)     -> STRING
```

Errors created with `error_new` can be thrown and inspected in a `catch` block.

### Filesystem and time

```
read_file(PATH)             write_file(PATH, TEXT)
file_exists(PATH)           file_size(PATH)
path_exists(PATH)           is_dir(PATH)
list_dir(PATH)              make_dir(PATH)
remove_path(PATH)           cwd()
time_ms()                   clock_ms()
now()                       sleep(SECONDS)
strftime([FORMAT])          env(NAME)
```

### Misc

```
type_params(FN)             -> LIST of generic parameter names
http_request(URL[, BODY])   -> [STATUS, BODY]   # HTTPS via system curl / XHR
ffi_load(PATH)              -> LIB_ID           # native builds only
ffi_func(LIB_ID, NAME)      -> FN_ID
ffi_call_i(FN_ID[, A1..A4]) -> INT
ffi_call_s(FN_ID[, A1..A4]) -> STRING
ffi_free(LIB_ID)
```
