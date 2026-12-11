# JTS GO — Windows GUI Widgets

JTS GO includes a native Win32 GUI layer. Windows are real OS windows with
buttons, labels, text boxes, checkboxes, sliders, progress bars, and combo
boxes. It is available in native Windows builds only.

> **Browser note:** the WebAssembly playground has no native windowing.
> GUI calls raise a catchable error there, so wrap them in `try` if a script
> must also run in the browser.

---

## Quick start

```jts
w = win("JTS GUI Demo", 420, 320)

title = lbl(w, "Slider: 50", 20, 20, 260, 24)
s = slider(w, 20, 55, 380, 40, 0, 100)
bar = pbar(w, 20, 105, 380, 20)
set_slider(s, 50)
set_progress(bar, 50)

func update()
    v = slider_value(s)
    set_text(title, "Slider: " + str(v))
    set_progress(bar, v)
end

on_change(s, update)
show(w)          # blocks until the window closes
```

`show(w)` runs the Win32 message loop until the window is closed or
`close_win(w)` is called.

---

## Windows and widgets

All widget constructors take the parent window id, the widget text, and a
`x, y, width, height` rectangle. They return a numeric widget id.

| Function | Signature | Returns |
| :--- | :--- | :--- |
| `win` | `win(title, width, height)` | window id |
| `btn` | `btn(parent, text, x, y, w, h)` | button id |
| `lbl` | `lbl(parent, text, x, y, w, h)` | label id |
| `txt` | `txt(parent, text, x, y, w, h)` | text box id |
| `chk` | `chk(parent, text, x, y, w, h[, checked])` | checkbox id |
| `slider` | `slider(parent, x, y, w, h, min, max)` | slider id |
| `pbar` | `pbar(parent, x, y, w, h)` | progress bar id (0–100) |
| `combo` | `combo(parent, x, y, w, h)` | combo box id |

```jts
w = win("Form", 400, 300)
name_box = txt(w, "", 20, 20, 200, 24)
ok = btn(w, "OK", 20, 60, 80, 28)
remember = chk(w, "Remember me", 20, 100, 160, 24, true)
level = slider(w, 20, 140, 300, 40, 1, 10)
progress = pbar(w, 20, 190, 300, 20)
choice = combo(w, 20, 220, 200, 120)
combo_add(choice, "Alpha")
combo_add(choice, "Beta")
combo_set(choice, 0)
```

---

## Reading and updating state

| Function | Purpose |
| :--- | :--- |
| `set_text(widget, text)` | change label/button/text-box text |
| `get_text(widget)` | read text |
| `is_checked(widget)` | checkbox state |
| `set_checked(widget, bool)` | set checkbox state |
| `slider_value(widget)` | slider position |
| `set_slider(widget, value)` | move slider (clamped to min/max) |
| `set_progress(widget, 0..100)` | set progress bar |
| `combo_add(widget, text)` | add an item |
| `combo_text(widget)` | selected item (empty string when none) |
| `combo_set(widget, index)` | select by index |
| `combo_count(widget)` | number of items |
| `set_enabled(widget, bool)` | enable/disable a control |
| `set_visible(widget, bool)` | show/hide a control |
| `close_win(window)` | close a window and exit its loop |

```jts
set_text(name_box, "Ada")
say(get_text(name_box))        # Ada

set_checked(remember, false)
say(is_checked(remember))      # false

say(combo_count(choice))       # 2
say(combo_text(choice))        # Alpha

set_enabled(ok, false)
set_visible(progress, false)
```

---

## Events

`on(widget, fn)` registers a click handler for a button.
`on_change(widget, fn)` registers a change handler for checkboxes, sliders,
combo boxes, and text controls. Callbacks take **no arguments**; read the
current state inside the callback.

```jts
w = win("Counter", 320, 220)
count = 0
label = lbl(w, "0", 20, 20, 200, 30)
button = btn(w, "+1", 20, 70, 100, 30)

func increment()
    count = count + 1
    set_text(label, str(count))
end

on(button, increment)
show(w)
```

A slider event updates a label and a progress bar:

```jts
w = win("Volume", 360, 220)
value_label = lbl(w, "50", 20, 20, 120, 24)
volume = slider(w, 20, 55, 320, 40, 0, 100)
meter = pbar(w, 20, 105, 320, 20)

func on_volume()
    v = slider_value(volume)
    set_text(value_label, str(v))
    set_progress(meter, v)
end

on_change(volume, on_volume)
set_slider(volume, 50)
show(w)
```

A checkbox reports its state:

```jts
w = win("Options", 320, 200)
opt = chk(w, "Enabled", 20, 20, 160, 24)
status = lbl(w, "off", 20, 60, 160, 24)

func toggled()
    if is_checked(opt)
        set_text(status, "on")
    else
        set_text(status, "off")
    end
end

on_change(opt, toggled)
show(w)
```

---

## Closing a window from code

`close_win(w)` destroys the window. If it is the window passed to `show`, the
message loop stops and `show` returns.

```jts
w = win("Auto close", 300, 160)
btn_close = btn(w, "Quit", 20, 20, 100, 30)

on(btn_close, func()
    close_win(w)
end)

show(w)
```

---

## Error handling

Native GUI calls return catchable errors for invalid handles or bad arguments.
In the browser every GUI call fails with a catchable error:

```jts
try
    w = win("Demo", 320, 200)
    show(w)
catch e
    say("GUI unavailable: " + e)
end
```

---

## See also

- [Advanced language features](advanced-features.md)
- [Tooling](tooling.md)
- [Built-in functions](builtins.md)
