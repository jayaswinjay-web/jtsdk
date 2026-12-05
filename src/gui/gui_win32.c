#ifdef _WIN32

#include "gui.h"
#include "../vm/native.h"
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")

#define MAX_WIDGETS 256
#define MAX_WINDOWS 32

typedef struct {
    HWND hwnd;
    HWND parent;
    int type;                 /* 0=label, 1=button, 2=edit, 3=checkbox, 4=slider, 5=progress, 6=combo */
    int id;
    Value on_click;           /* JTS callback */
    Value on_change;          /* JTS callback */
    int min_value;
    int max_value;
    bool used;
} Widget;

typedef struct {
    HWND hwnd;
    int next_id;
    Widget widgets[MAX_WIDGETS];
    bool used;
} GuiWindow;

static GuiWindow windows[MAX_WINDOWS];
static int window_count = 0;
static HWND main_hwnd = NULL;
static HINSTANCE app_hinst = NULL;
static bool gui_running = false;

/* Forward declaration */
static LRESULT CALLBACK gui_wndproc(HWND, UINT, WPARAM, LPARAM);

/* ---- helpers ---- */

static int alloc_window(void) {
    for (int i = 0; i < MAX_WINDOWS; i++) {
        if (!windows[i].used) {
            windows[i].used = true;
            windows[i].next_id = 1000;
            memset(windows[i].widgets, 0, sizeof(windows[i].widgets));
            return i;
        }
    }
    return -1;
}

static GuiWindow* get_window(int idx) {
    if (idx < 0 || idx >= MAX_WINDOWS || !windows[idx].used) return NULL;
    return &windows[idx];
}

static Widget* alloc_widget(GuiWindow* win) {
    for (int i = 0; i < MAX_WIDGETS; i++) {
        if (!win->widgets[i].used) {
            win->widgets[i].used = true;
            win->widgets[i].id = win->next_id++;
            return &win->widgets[i];
        }
    }
    return NULL;
}

static Widget* find_widget_by_hwnd(HWND hwnd) {
    for (int w = 0; w < MAX_WINDOWS; w++) {
        if (!windows[w].used) continue;
        for (int i = 0; i < MAX_WIDGETS; i++) {
            Widget* wt = &windows[w].widgets[i];
            if (wt->used && wt->hwnd == hwnd) return wt;
        }
    }
    return NULL;
}

static Widget* find_widget_by_id(int widget_id) {
    for (int w = 0; w < MAX_WINDOWS; w++) {
        if (!windows[w].used) continue;
        for (int i = 0; i < MAX_WIDGETS; i++) {
            Widget* wt = &windows[w].widgets[i];
            if (wt->used && wt->id == widget_id) return wt;
        }
    }
    return NULL;
}

/* ---- Store callback in a JTS global so GC won't collect it ---- */

static void store_callback_named(const char* prefix, int widget_id, Value cb) {
    char name[64];
    snprintf(name, sizeof(name), "%s%d", prefix, widget_id);
    ObjString* key = copy_string(name, (int)strlen(name));
    push(OBJ_VAL(key));
    table_set(&vm.globals, key, cb);
    pop();
}

static void store_callback(int widget_id, Value cb) {
    store_callback_named("_gui_cb_", widget_id, cb);
}

/* ---- native: win(title, w, h) ---- */
static bool native_win(int arg_count, Value* args, Value* result) {
    if (arg_count < 3) {
        fprintf(stderr, "JTS GO: win() expects (title, width, height)\n");
        return false;
    }
    if (!IS_STRING(args[0]) || !IS_NUMBER(args[1]) || !IS_NUMBER(args[2])) {
        fprintf(stderr, "JTS GO: win(title, width, height) — all three required\n");
        return false;
    }

    const char* title = AS_CSTRING(args[0]);
    int w = (int)AS_NUMBER(args[1]);
    int h = (int)AS_NUMBER(args[2]);

    if (w < 100) w = 100;
    if (h < 100) h = 100;

    int wi = alloc_window();
    if (wi < 0) {
        fprintf(stderr, "JTS GO: too many windows (max %d)\n", MAX_WINDOWS);
        return false;
    }

    if (!app_hinst) {
        app_hinst = GetModuleHandle(NULL);
        INITCOMMONCONTROLSEX icex;
        icex.dwSize = sizeof(icex);
        icex.dwICC = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
        InitCommonControlsEx(&icex);
    }

    /* Register window class once */
    static bool class_registered = false;
    if (!class_registered) {
        WNDCLASSEX wc = {0};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = gui_wndproc;
        wc.hInstance = app_hinst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = "JtsGoWindow";
        RegisterClassEx(&wc);
        class_registered = true;
    }

    /* Adjust client area so the window content size matches requested w x h */
    RECT rc = {0, 0, w, h};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);

    HWND hwnd = CreateWindowEx(
        0, "JtsGoWindow", title,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        NULL, NULL, app_hinst, NULL
    );

    if (!hwnd) {
        fprintf(stderr, "JTS GO: failed to create window\n");
        windows[wi].used = false;
        return false;
    }

    windows[wi].hwnd = hwnd;
    SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)wi);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    *result = NUMBER_VAL((double)wi);
    return true;
}

/* ---- native: btn(parent, text, x, y, w, h) ---- */
static bool native_btn(int arg_count, Value* args, Value* result) {
    if (arg_count < 6) {
        fprintf(stderr, "JTS GO: btn(parent, text, x, y, w, h)\n");
        return false;
    }
    int wi = (int)AS_NUMBER(args[0]);
    GuiWindow* win = get_window(wi);
    if (!win) { fprintf(stderr, "JTS GO: invalid window handle\n"); return false; }
    const char* text = AS_CSTRING(args[1]);
    int x = (int)AS_NUMBER(args[2]);
    int y = (int)AS_NUMBER(args[3]);
    int bw = (int)AS_NUMBER(args[4]);
    int bh = (int)AS_NUMBER(args[5]);

    Widget* wt = alloc_widget(win);
    if (!wt) { fprintf(stderr, "JTS GO: too many widgets\n"); return false; }
    wt->type = 1;

    wt->hwnd = CreateWindow("BUTTON", text,
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        x, y, bw, bh,
        win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);

    SetWindowLongPtr(wt->hwnd, GWLP_USERDATA, (LONG_PTR)wt->id);

    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: lbl(parent, text, x, y, w, h) ---- */
static bool native_lbl(int arg_count, Value* args, Value* result) {
    if (arg_count < 6) {
        fprintf(stderr, "JTS GO: lbl(parent, text, x, y, w, h)\n");
        return false;
    }
    int wi = (int)AS_NUMBER(args[0]);
    GuiWindow* win = get_window(wi);
    if (!win) { fprintf(stderr, "JTS GO: invalid window handle\n"); return false; }
    const char* text = AS_CSTRING(args[1]);
    int x = (int)AS_NUMBER(args[2]);
    int y = (int)AS_NUMBER(args[3]);
    int bw = (int)AS_NUMBER(args[4]);
    int bh = (int)AS_NUMBER(args[5]);

    Widget* wt = alloc_widget(win);
    if (!wt) { fprintf(stderr, "JTS GO: too many widgets\n"); return false; }
    wt->type = 0;

    wt->hwnd = CreateWindow("STATIC", text,
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        x, y, bw, bh,
        win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);

    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: txt(parent, text, x, y, w, h) ---- */
static bool native_txt(int arg_count, Value* args, Value* result) {
    if (arg_count < 6) {
        fprintf(stderr, "JTS GO: txt(parent, text, x, y, w, h)\n");
        return false;
    }
    int wi = (int)AS_NUMBER(args[0]);
    GuiWindow* win = get_window(wi);
    if (!win) { fprintf(stderr, "JTS GO: invalid window handle\n"); return false; }
    const char* text = IS_STRING(args[1]) ? AS_CSTRING(args[1]) : "";
    int x = (int)AS_NUMBER(args[2]);
    int y = (int)AS_NUMBER(args[3]);
    int bw = (int)AS_NUMBER(args[4]);
    int bh = (int)AS_NUMBER(args[5]);

    Widget* wt = alloc_widget(win);
    if (!wt) { fprintf(stderr, "JTS GO: too many widgets\n"); return false; }
    wt->type = 2;

    wt->hwnd = CreateWindow("EDIT", text,
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
        x, y, bw, bh,
        win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);

    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: on(widget_id, callback_func) ---- */
static bool native_on(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: on(widget, callback)\n");
        return false;
    }
    int widget_id = (int)AS_NUMBER(args[0]);
    Value cb = args[1];

    if (!IS_CLOSURE(cb) && !IS_FUNCTION(cb)) {
        fprintf(stderr, "JTS GO: on() second argument must be a function\n");
        return false;
    }

    /* Find the widget and store callback */
    bool found = false;
    for (int w = 0; w < MAX_WINDOWS; w++) {
        if (!windows[w].used) continue;
        for (int i = 0; i < MAX_WIDGETS; i++) {
            Widget* wt = &windows[w].widgets[i];
            if (wt->used && wt->id == widget_id) {
                wt->on_click = cb;
                store_callback(widget_id, cb);
                found = true;
                break;
            }
        }
        if (found) break;
    }

    if (!found) {
        fprintf(stderr, "JTS GO: on() — widget %d not found\n", widget_id);
        return false;
    }

    *result = VOID_VAL;
    return true;
}

/* ---- native: set_text(widget_id, text) ---- */
static bool native_set_text(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: set_text(widget, text)\n");
        return false;
    }
    int widget_id = (int)AS_NUMBER(args[0]);
    const char* text = AS_CSTRING(args[1]);

    for (int w = 0; w < MAX_WINDOWS; w++) {
        if (!windows[w].used) continue;
        for (int i = 0; i < MAX_WIDGETS; i++) {
            Widget* wt = &windows[w].widgets[i];
            if (wt->used && wt->id == widget_id) {
                SetWindowText(wt->hwnd, text);
                *result = VOID_VAL;
                return true;
            }
        }
    }

    fprintf(stderr, "JTS GO: set_text() — widget %d not found\n", widget_id);
    return false;
}

/* ---- native: get_text(widget_id) -> string ---- */
static bool native_get_text(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: get_text(widget)\n");
        return false;
    }
    int widget_id = (int)AS_NUMBER(args[0]);

    for (int w = 0; w < MAX_WINDOWS; w++) {
        if (!windows[w].used) continue;
        for (int i = 0; i < MAX_WIDGETS; i++) {
            Widget* wt = &windows[w].widgets[i];
            if (wt->used && wt->id == widget_id) {
                int len = GetWindowTextLength(wt->hwnd);
                char* buf = (char*)malloc(len + 1);
                GetWindowText(wt->hwnd, buf, len + 1);
                ObjString* str = copy_string(buf, len);
                free(buf);
                *result = OBJ_VAL(str);
                return true;
            }
        }
    }

    fprintf(stderr, "JTS GO: get_text() — widget %d not found\n", widget_id);
    return false;
}

/* ---- helpers for the extended widgets ---- */

static Widget* gui_alloc(Value parent, GuiWindow** out_win) {
    int wi = (int)AS_NUMERIC(parent);
    GuiWindow* win = get_window(wi);
    if (!win) { fprintf(stderr, "JTS GO: invalid window handle\n"); return NULL; }
    Widget* wt = alloc_widget(win);
    if (!wt) { fprintf(stderr, "JTS GO: too many widgets\n"); return NULL; }
    if (out_win != NULL) *out_win = win;
    return wt;
}

static bool gui_geom(int argc, Value* args, int first, int* x, int* y, int* w, int* h) {
    if (argc < first + 4) return false;
    *x = (int)AS_NUMERIC(args[first]);
    *y = (int)AS_NUMERIC(args[first + 1]);
    *w = (int)AS_NUMERIC(args[first + 2]);
    *h = (int)AS_NUMERIC(args[first + 3]);
    return true;
}

/* ---- native: chk(parent, text, x, y, w, h [, checked]) ---- */
static bool native_chk(int arg_count, Value* args, Value* result) {
    if (arg_count < 6) {
        fprintf(stderr, "JTS GO: chk(parent, text, x, y, w, h [, checked])\n");
        return false;
    }
    GuiWindow* win = NULL;
    Widget* wt = gui_alloc(args[0], &win);
    if (!wt) return false;
    const char* text = IS_STRING(args[1]) ? AS_CSTRING(args[1]) : "";
    int x, y, bw, bh;
    if (!gui_geom(arg_count, args, 2, &x, &y, &bw, &bh)) return false;
    wt->type = 3;
    wt->hwnd = CreateWindow("BUTTON", text,
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
        x, y, bw, bh, win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);
    if (arg_count >= 7 && IS_BOOL(args[6]) && AS_BOOL(args[6]) && wt->hwnd != NULL) {
        SendMessage(wt->hwnd, BM_SETCHECK, BST_CHECKED, 0);
    }
    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: is_checked(widget) -> bool ---- */
static bool native_is_checked(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: is_checked(widget)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: is_checked() — widget not found\n"); return false; }
    *result = BOOL_VAL(SendMessage(wt->hwnd, BM_GETCHECK, 0, 0) == BST_CHECKED);
    return true;
}

/* ---- native: set_checked(widget, bool) ---- */
static bool native_set_checked(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: set_checked(widget, bool)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: set_checked() — widget not found\n"); return false; }
    bool on = IS_BOOL(args[1]) ? AS_BOOL(args[1]) : (IS_NUMERIC(args[1]) && AS_NUMERIC(args[1]) != 0);
    SendMessage(wt->hwnd, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    *result = VOID_VAL;
    return true;
}

/* ---- native: slider(parent, x, y, w, h, min, max) ---- */
static bool native_slider(int arg_count, Value* args, Value* result) {
    if (arg_count < 7) {
        fprintf(stderr, "JTS GO: slider(parent, x, y, w, h, min, max)\n");
        return false;
    }
    GuiWindow* win = NULL;
    Widget* wt = gui_alloc(args[0], &win);
    if (!wt) return false;
    int x, y, bw, bh;
    if (!gui_geom(arg_count, args, 1, &x, &y, &bw, &bh)) return false;
    int mn = (int)AS_NUMERIC(args[5]);
    int mx = (int)AS_NUMERIC(args[6]);
    if (mx < mn) { int t = mn; mn = mx; mx = t; }
    wt->type = 4;
    wt->min_value = mn;
    wt->max_value = mx;
    wt->hwnd = CreateWindow(TRACKBAR_CLASS, "",
        WS_CHILD | WS_VISIBLE | TBS_HORZ,
        x, y, bw, bh, win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);
    if (wt->hwnd != NULL) {
        SendMessage(wt->hwnd, TBM_SETRANGE, TRUE, MAKELPARAM(mn, mx));
        SendMessage(wt->hwnd, TBM_SETPAGESIZE, 0, 1);
        SendMessage(wt->hwnd, TBM_SETPOS, TRUE, mn);
    }
    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: slider_value(widget) -> number ---- */
static bool native_slider_value(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: slider_value(widget)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: slider_value() — widget not found\n"); return false; }
    *result = NUMBER_VAL((double)SendMessage(wt->hwnd, TBM_GETPOS, 0, 0));
    return true;
}

/* ---- native: set_slider(widget, value) ---- */
static bool native_set_slider(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: set_slider(widget, value)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: set_slider() — widget not found\n"); return false; }
    int v = (int)AS_NUMERIC(args[1]);
    if (v < wt->min_value) v = wt->min_value;
    if (v > wt->max_value) v = wt->max_value;
    SendMessage(wt->hwnd, TBM_SETPOS, TRUE, v);
    *result = VOID_VAL;
    return true;
}

/* ---- native: pbar(parent, x, y, w, h) — progress bar, range 0..100 ---- */
static bool native_pbar(int arg_count, Value* args, Value* result) {
    if (arg_count < 5) {
        fprintf(stderr, "JTS GO: pbar(parent, x, y, w, h)\n");
        return false;
    }
    GuiWindow* win = NULL;
    Widget* wt = gui_alloc(args[0], &win);
    if (!wt) return false;
    int x, y, bw, bh;
    if (!gui_geom(arg_count, args, 1, &x, &y, &bw, &bh)) return false;
    wt->type = 5;
    wt->min_value = 0;
    wt->max_value = 100;
    wt->hwnd = CreateWindow(PROGRESS_CLASS, NULL,
        WS_CHILD | WS_VISIBLE,
        x, y, bw, bh, win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);
    if (wt->hwnd != NULL) {
        SendMessage(wt->hwnd, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
        SendMessage(wt->hwnd, PBM_SETPOS, 0, 0);
    }
    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: set_progress(widget, 0..100) ---- */
static bool native_set_progress(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: set_progress(widget, value)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: set_progress() — widget not found\n"); return false; }
    int v = (int)AS_NUMERIC(args[1]);
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    SendMessage(wt->hwnd, PBM_SETPOS, v, 0);
    *result = VOID_VAL;
    return true;
}

/* ---- native: combo(parent, x, y, w, h) ---- */
static bool native_combo(int arg_count, Value* args, Value* result) {
    if (arg_count < 5) {
        fprintf(stderr, "JTS GO: combo(parent, x, y, w, h)\n");
        return false;
    }
    GuiWindow* win = NULL;
    Widget* wt = gui_alloc(args[0], &win);
    if (!wt) return false;
    int x, y, bw, bh;
    if (!gui_geom(arg_count, args, 1, &x, &y, &bw, &bh)) return false;
    wt->type = 6;
    wt->hwnd = CreateWindow("COMBOBOX", "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
        x, y, bw, bh, win->hwnd, (HMENU)(LONG_PTR)wt->id, app_hinst, NULL);
    *result = NUMBER_VAL((double)wt->id);
    return true;
}

/* ---- native: combo_add(widget, text) ---- */
static bool native_combo_add(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: combo_add(widget, text)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: combo_add() — widget not found\n"); return false; }
    const char* text = IS_STRING(args[1]) ? AS_CSTRING(args[1]) : "";
    SendMessage(wt->hwnd, CB_ADDSTRING, 0, (LPARAM)text);
    *result = VOID_VAL;
    return true;
}

/* ---- native: combo_text(widget) -> selected text ("" when none) ---- */
static bool native_combo_text(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: combo_text(widget)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: combo_text() — widget not found\n"); return false; }
    LRESULT sel = SendMessage(wt->hwnd, CB_GETCURSEL, 0, 0);
    if (sel == CB_ERR) {
        *result = OBJ_VAL(copy_string("", 0));
        return true;
    }
    LRESULT len = SendMessage(wt->hwnd, CB_GETLBTEXTLEN, (WPARAM)sel, 0);
    if (len == CB_ERR || len < 0) {
        *result = OBJ_VAL(copy_string("", 0));
        return true;
    }
    char* buf = (char*)malloc((size_t)len + 1);
    if (buf == NULL) { *result = OBJ_VAL(copy_string("", 0)); return true; }
    SendMessage(wt->hwnd, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)buf);
    *result = OBJ_VAL(copy_string(buf, (int)len));
    free(buf);
    return true;
}

/* ---- native: combo_set(widget, index) ---- */
static bool native_combo_set(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: combo_set(widget, index)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: combo_set() — widget not found\n"); return false; }
    SendMessage(wt->hwnd, CB_SETCURSEL, (WPARAM)(int)AS_NUMERIC(args[1]), 0);
    *result = VOID_VAL;
    return true;
}

/* ---- native: combo_count(widget) -> number ---- */
static bool native_combo_count(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: combo_count(widget)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: combo_count() — widget not found\n"); return false; }
    *result = NUMBER_VAL((double)SendMessage(wt->hwnd, CB_GETCOUNT, 0, 0));
    return true;
}

/* ---- native: set_enabled(widget, bool) ---- */
static bool native_set_enabled(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: set_enabled(widget, bool)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: set_enabled() — widget not found\n"); return false; }
    bool on = IS_BOOL(args[1]) ? AS_BOOL(args[1]) : (IS_NUMERIC(args[1]) && AS_NUMERIC(args[1]) != 0);
    EnableWindow(wt->hwnd, on ? TRUE : FALSE);
    *result = VOID_VAL;
    return true;
}

/* ---- native: set_visible(widget, bool) ---- */
static bool native_set_visible(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: set_visible(widget, bool)\n");
        return false;
    }
    Widget* wt = find_widget_by_id((int)AS_NUMERIC(args[0]));
    if (!wt) { fprintf(stderr, "JTS GO: set_visible() — widget not found\n"); return false; }
    bool on = IS_BOOL(args[1]) ? AS_BOOL(args[1]) : (IS_NUMERIC(args[1]) && AS_NUMERIC(args[1]) != 0);
    ShowWindow(wt->hwnd, on ? SW_SHOW : SW_HIDE);
    *result = VOID_VAL;
    return true;
}

/* ---- native: on_change(widget_id, callback_func) ---- */
static bool native_on_change(int arg_count, Value* args, Value* result) {
    if (arg_count < 2) {
        fprintf(stderr, "JTS GO: on_change(widget, callback)\n");
        return false;
    }
    int widget_id = (int)AS_NUMERIC(args[0]);
    Value cb = args[1];
    if (!IS_CLOSURE(cb) && !IS_FUNCTION(cb)) {
        fprintf(stderr, "JTS GO: on_change() second argument must be a function\n");
        return false;
    }
    Widget* wt = find_widget_by_id(widget_id);
    if (!wt) {
        fprintf(stderr, "JTS GO: on_change() — widget %d not found\n", widget_id);
        return false;
    }
    wt->on_change = cb;
    store_callback_named("_gui_chg_", widget_id, cb);
    *result = VOID_VAL;
    return true;
}

/* ---- native: close_win(window) ---- */
static bool native_close_win(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: close_win(window)\n");
        return false;
    }
    int wi = (int)AS_NUMERIC(args[0]);
    GuiWindow* win = get_window(wi);
    if (!win) { fprintf(stderr, "JTS GO: invalid window handle\n"); return false; }
    HWND hwnd = win->hwnd;
    win->used = false;
    win->hwnd = NULL;
    if (hwnd == main_hwnd) gui_running = false;
    if (hwnd != NULL) DestroyWindow(hwnd);
    *result = VOID_VAL;
    return true;
}

/* ---- native: show(window) — blocking message loop ---- */
static bool native_show(int arg_count, Value* args, Value* result) {
    if (arg_count < 1) {
        fprintf(stderr, "JTS GO: show(window)\n");
        return false;
    }
    int wi = (int)AS_NUMBER(args[0]);
    GuiWindow* win = get_window(wi);
    if (!win) { fprintf(stderr, "JTS GO: invalid window handle\n"); return false; }

    main_hwnd = win->hwnd;
    gui_running = true;

    MSG msg;
    while (gui_running && GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    *result = VOID_VAL;
    return true;
}

/* ---- Win32 WndProc ---- */
static LRESULT CALLBACK gui_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_COMMAND: {
        int ctrl_id = LOWORD(wParam);
        int code = HIWORD(wParam);
        HWND ctrl_hwnd = (HWND)lParam;
        (void)ctrl_hwnd;
        if (code == BN_CLICKED) {
            /* Find widget by control ID and fire callback */
            for (int w = 0; w < MAX_WINDOWS; w++) {
                if (!windows[w].used) continue;
                for (int i = 0; i < MAX_WIDGETS; i++) {
                    Widget* wt = &windows[w].widgets[i];
                    if (wt->used && wt->id == ctrl_id && IS_CLOSURE(wt->on_click)) {
                        vm_invoke_callback(wt->on_click, 0);
                        if (IS_CLOSURE(wt->on_change)) vm_invoke_callback(wt->on_change, 0);
                        return 0;
                    }
                    if (wt->used && wt->id == ctrl_id && IS_CLOSURE(wt->on_change)) {
                        vm_invoke_callback(wt->on_change, 0);
                        return 0;
                    }
                }
            }
        } else if (code == EN_CHANGE || code == CBN_SELCHANGE) {
            for (int w = 0; w < MAX_WINDOWS; w++) {
                if (!windows[w].used) continue;
                for (int i = 0; i < MAX_WIDGETS; i++) {
                    Widget* wt = &windows[w].widgets[i];
                    if (wt->used && wt->id == ctrl_id && IS_CLOSURE(wt->on_change)) {
                        vm_invoke_callback(wt->on_change, 0);
                        return 0;
                    }
                }
            }
        }
        break;
    }
    case WM_HSCROLL: {
        HWND ctrl_hwnd = (HWND)lParam;
        if (ctrl_hwnd != NULL) {
            Widget* wt = find_widget_by_hwnd(ctrl_hwnd);
            if (wt != NULL && wt->type == 4 && IS_CLOSURE(wt->on_change)) {
                vm_invoke_callback(wt->on_change, 0);
                return 0;
            }
        }
        break;
    }
    case WM_CLOSE:
        gui_running = false;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (hwnd == main_hwnd) {
            gui_running = false;
            PostQuitMessage(0);
        }
        return 0;
    }
    return DefWindowProc(hwnd, msg, wParam, lParam);
}

/* ---- Registration ---- */
void register_gui_natives(void) {
    /* Store native functions — called from native.c's register_native_functions */
}

/* ---- Native table entries (called from native.c) ---- */
typedef struct {
    const char* name;
    bool (*func)(int, Value*, Value*);
} GuiNativeEntry;

static GuiNativeEntry gui_natives[] = {
    {"win",      native_win},
    {"btn",      native_btn},
    {"lbl",      native_lbl},
    {"txt",      native_txt},
    {"on",       native_on},
    {"show",     native_show},
    {"set_text", native_set_text},
    {"get_text", native_get_text},
    {"chk",           native_chk},
    {"is_checked",    native_is_checked},
    {"set_checked",   native_set_checked},
    {"slider",        native_slider},
    {"slider_value",  native_slider_value},
    {"set_slider",    native_set_slider},
    {"pbar",          native_pbar},
    {"set_progress",  native_set_progress},
    {"combo",         native_combo},
    {"combo_add",     native_combo_add},
    {"combo_text",    native_combo_text},
    {"combo_set",     native_combo_set},
    {"combo_count",   native_combo_count},
    {"set_enabled",   native_set_enabled},
    {"set_visible",   native_set_visible},
    {"on_change",     native_on_change},
    {"close_win",     native_close_win},
    {NULL, NULL}
};

/* Called from native.c's call_native fallback */
bool call_gui_native(const char* name, int arg_count, Value* args, Value* result) {
    for (int i = 0; gui_natives[i].name != NULL; i++) {
        if (strcmp(gui_natives[i].name, name) == 0) {
            return gui_natives[i].func(arg_count, args, result);
        }
    }
    return false;
}

#endif /* _WIN32 */

