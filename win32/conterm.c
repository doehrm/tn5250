/*
 * Copyright (C) 2026
 *
 * This file is part of TN5250.
 *
 * TN5250 is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1, or (at your option)
 * any later version.
 *
 * TN5250 is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this software; see the file COPYING.  If not, write to
 * the Free Software Foundation, Inc., 59 Temple Place, Suite 330,
 * Boston, MA 02111-1307 USA
 *
 */

/* Console terminal for telnet5250. Draws into the current console
 * (Windows Terminal, conhost) with WriteConsoleOutputW. */

#define _TN5250_TERMINAL_PRIVATE_DEFINED
#include "tn5250-private.h"
#include <tlhelp32.h>
#include <wingdi.h>

/* Open Watcom's wincon.h does not declare this console mode. */
#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

#define CON_UNDERLINE  0x01
#define CON_BLINK      0x02
#define CON_NONDISPLAY 0x04
#define CON_VERTICAL   0x08
#define CON_REVERSE    0x10

#define CON_KEYQ 1024

#define CON_GREEN  0
#define CON_WHITE  1
#define CON_RED    2
#define CON_TURQ   3
#define CON_YELLOW 4
#define CON_PINK   5
#define CON_BLUE   6
#define CON_BLACK  7

struct _Tn5250TerminalPrivate {
    HANDLE in;
    HANDLE out;
    DWORD in_mode;
    char title[256];
    CONSOLE_CURSOR_INFO cursor;
    CONSOLE_SCREEN_BUFFER_INFO screen;
    LONG restored;
    int active;

    HANDLE quit_ev;
    WSAEVENT sock_ev;
    SOCKET sock_ev_fd;
    volatile LONG quit;

    int keyq[CON_KEYQ];
    int key_head;
    int key_tail;
    int ctrl_modified;

    int underscores;
    int ruler;
    int last_width;
    int last_height;
    UINT codepage;
    Tn5250Display* display;

    CHAR_INFO* cells;
    int cell_count;

    CONSOLE_FONT_INFOEX saved_font;
    int have_font;
    int grid_cols;
    int grid_rows;
    int fitting;

    /* Windows Terminal ignores SetCurrentConsoleFontEx. A sixel of the whole
     * grid was the old way to scale the glyphs, and rebuilding that image on
     * every update is what made this client slow. vt paints changed cells as
     * truecolor text instead, with the same palette. */
    int vt;
    int wt;
    int alt;
    UINT out_cp;
    DWORD out_mode;
    int have_out_mode;
    CHAR_INFO* prev;
    int prev_count;
    int prev_cols;
    int prev_rows;
    int vt_force;
    int vt_cursor_x;
    int vt_cursor_y;
    int resize_pending;
    int painted_w;
    int painted_h;

    int sel_on;
    int sel_drag;
    int sel_x0;
    int sel_y0;
    int sel_x1;
    int sel_y1;
};

static struct _Tn5250TerminalPrivate* g_con = NULL;

static const struct {
    int color;
    int flags;
} con_attrs[32] = {
    { CON_GREEN,  0                                              },
    { CON_GREEN,  CON_REVERSE                                    },
    { CON_WHITE,  0                                              },
    { CON_WHITE,  CON_REVERSE                                    },
    { CON_GREEN,  CON_UNDERLINE                                  },
    { CON_GREEN,  CON_REVERSE | CON_UNDERLINE                    },
    { CON_WHITE,  CON_UNDERLINE                                  },
    { CON_BLACK,  CON_NONDISPLAY                                 },
    { CON_RED,    0                                              },
    { CON_RED,    CON_REVERSE                                    },
    { CON_RED,    CON_BLINK                                      },
    { CON_RED,    CON_REVERSE | CON_BLINK                        },
    { CON_RED,    CON_UNDERLINE                                  },
    { CON_RED,    CON_REVERSE | CON_UNDERLINE                    },
    { CON_RED,    CON_UNDERLINE | CON_BLINK                      },
    { CON_BLACK,  CON_NONDISPLAY                                 },
    { CON_TURQ,   CON_VERTICAL                                   },
    { CON_TURQ,   CON_REVERSE | CON_VERTICAL                     },
    { CON_YELLOW, CON_VERTICAL                                   },
    { CON_YELLOW, CON_REVERSE | CON_VERTICAL                     },
    { CON_TURQ,   CON_VERTICAL | CON_UNDERLINE                   },
    { CON_TURQ,   CON_REVERSE | CON_VERTICAL | CON_UNDERLINE     },
    { CON_YELLOW, CON_VERTICAL | CON_UNDERLINE                   },
    { CON_BLACK,  CON_REVERSE | CON_NONDISPLAY                   },
    { CON_PINK,   0                                              },
    { CON_PINK,   CON_REVERSE                                    },
    { CON_BLUE,   0                                              },
    { CON_BLUE,   CON_REVERSE                                    },
    { CON_PINK,   CON_UNDERLINE                                  },
    { CON_PINK,   CON_REVERSE | CON_UNDERLINE                    },
    { CON_BLUE,   CON_UNDERLINE                                  },
    { CON_BLACK,  CON_NONDISPLAY                                 },
};

static const WORD con_fg[8] = {
    FOREGROUND_GREEN | FOREGROUND_INTENSITY,
    FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
    FOREGROUND_RED | FOREGROUND_INTENSITY,
    FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
    FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY,
    FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
    FOREGROUND_BLUE | FOREGROUND_INTENSITY,
    0
};

/* Same order as con_fg, and the same colors as the GUI (winterm.c
 * colorlist). 5250 blue is cyan there; pure blue (0,0,255) on black is
 * too dark to read. Turquoise stays the darker teal so the two differ. */
static const COLORREF con_palette[8] = {
    RGB(0, 255, 0),
    RGB(255, 255, 255),
    RGB(255, 0, 0),
    RGB(0, 128, 128),
    RGB(255, 255, 0),
    RGB(255, 0, 255),
    RGB(0, 255, 255),
    RGB(0, 0, 0)
};

static void con_restore(struct _Tn5250TerminalPrivate* d);
static void con_set_palette(HANDLE out);
static BOOL WINAPI con_ctrl(DWORD type);

static int con_push_key(struct _Tn5250TerminalPrivate* d, int key) {
    int next = (d->key_tail + 1) % CON_KEYQ;
    if (next == d->key_head) {
        return -1;
    }
    d->keyq[d->key_tail] = key;
    d->key_tail = next;
    return 0;
}

static int con_pop_key(struct _Tn5250TerminalPrivate* d) {
    int key;
    if (d->key_head == d->key_tail) {
        return -1;
    }
    key = d->keyq[d->key_head];
    d->key_head = (d->key_head + 1) % CON_KEYQ;
    return key;
}

static UINT con_codepage(const char* name) {
    if (name == NULL) {
        return 28591;
    }
    if (strncmp(name, "win", 3) == 0) {
        if (strcmp(name, "win870") == 0) return 1250;
        if (strcmp(name, "win880") == 0) return 1251;
        if (strcmp(name, "win875") == 0) return 1253;
        if (strcmp(name, "win905") == 0 || strcmp(name, "win1026") == 0) {
            return 1254;
        }
        if (strcmp(name, "win424") == 0) return 1255;
        if (strcmp(name, "win420") == 0) return 1256;
        return 1252;
    }
    if (strcmp(name, "870") == 0) return 28592;
    if (strcmp(name, "905") == 0) return 28593;
    if (strcmp(name, "880") == 0) return 28595;
    if (strcmp(name, "420") == 0) return 28596;
    if (strcmp(name, "875") == 0) return 28597;
    if (strcmp(name, "424") == 0) return 28598;
    if (strcmp(name, "1026") == 0) return 28599;
    return 28591;
}

static wchar_t con_to_wide(UINT codepage, unsigned char ch) {
    wchar_t w = L' ';
    char mb = (char)ch;
    if (MultiByteToWideChar(codepage, 0, &mb, 1, &w, 1) != 1) {
        w = (wchar_t)ch;
    }
    return w;
}

static int con_from_wide(UINT codepage, wchar_t w) {
    char mb = 0;
    if (w < 32) {
        return 0;
    }
    if (WideCharToMultiByte(codepage, 0, &w, 1, &mb, 1, NULL, NULL) != 1) {
        return 0;
    }
    if ((unsigned char)mb < 32) {
        return 0;
    }
    return (unsigned char)mb;
}

static void con_clipboard_set(const wchar_t* text, int n) {
    HGLOBAL mem;
    wchar_t* dst;
    if (text == NULL || n < 0 || !OpenClipboard(NULL)) {
        return;
    }
    EmptyClipboard();
    mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)(n + 1) * sizeof(wchar_t));
    if (mem != NULL) {
        dst = (wchar_t*)GlobalLock(mem);
        if (dst != NULL) {
            memcpy(dst, text, (size_t)n * sizeof(wchar_t));
            dst[n] = L'\0';
            GlobalUnlock(mem);
            if (SetClipboardData(CF_UNICODETEXT, mem) == NULL) {
                GlobalFree(mem);
            }
        }
        else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
}

static void con_decode_row(struct _Tn5250TerminalPrivate* d,
                           Tn5250Display* display, int y, wchar_t* out,
                           int cols) {
    unsigned char attr = 0x20;
    int x;
    for (x = 0; x < cols; x++) {
        unsigned char c = tn5250_display_char_at(display, y, x);
        wchar_t w = L' ';
        if ((c & 0xe0) == 0x20) {
            attr = c;
        }
        else if ((con_attrs[(attr - 0x20) & 31].flags & CON_NONDISPLAY) == 0) {
            if ((c == 0x1f) || (c == 0x3f) || (c < 0x40 && c > 0x00) ||
                c == 0xff) {
                w = L' ';
            }
            else {
                w = con_to_wide(
                    d->codepage,
                    tn5250_char_map_to_local(tn5250_display_char_map(display),
                                             c));
            }
        }
        out[x] = w;
    }
}

static int con_append_span(wchar_t* text, int n, const wchar_t* row, int from,
                           int to, int newline) {
    int end = to;
    int x;
    while (end >= from && row[end] == L' ') {
        end--;
    }
    for (x = from; x <= end; x++) {
        text[n++] = row[x];
    }
    /* A newline after the last line would paste as Enter. */
    if (newline) {
        text[n++] = L'\r';
        text[n++] = L'\n';
    }
    return n;
}

static void con_copy_lines(struct _Tn5250TerminalPrivate* d, int y0, int x0,
                           int y1, int x1) {
    Tn5250Display* display = d->display;
    int rows, cols, y, n;
    wchar_t* text;
    wchar_t* row;
    if (display == NULL) {
        return;
    }
    rows = tn5250_display_height(display);
    cols = tn5250_display_width(display);
    if (rows < 1 || cols < 1 || y0 > y1 || y0 < 0 || y1 >= rows) {
        return;
    }
    text = (wchar_t*)malloc((size_t)(rows * (cols + 2) + 1) * sizeof(wchar_t));
    row = (wchar_t*)malloc((size_t)cols * sizeof(wchar_t));
    if (text == NULL || row == NULL) {
        free(text);
        free(row);
        return;
    }
    if (x0 > x1) {
        int tx = x0;
        x0 = x1;
        x1 = tx;
    }
    n = 0;
    for (y = y0; y <= y1; y++) {
        int from = x0;
        int to = x1;
        con_decode_row(d, display, y, row, cols);
        if (from < 0) {
            from = 0;
        }
        if (to >= cols) {
            to = cols - 1;
        }
        if (from <= to) {
            n = con_append_span(text, n, row, from, to, y != y1);
        }
    }
    con_clipboard_set(text, n);
    free(row);
    free(text);
}

static void con_normalize_sel(struct _Tn5250TerminalPrivate* d, int* y0,
                              int* x0, int* y1, int* x1) {
    *y0 = d->sel_y0;
    *x0 = d->sel_x0;
    *y1 = d->sel_y1;
    *x1 = d->sel_x1;
    if (*y0 > *y1) {
        int ty = *y0;
        *y0 = *y1;
        *y1 = ty;
    }
    if (*x0 > *x1) {
        int tx = *x0;
        *x0 = *x1;
        *x1 = tx;
    }
}

static int con_cell_selected(struct _Tn5250TerminalPrivate* d, int x, int y) {
    int y0, x0, y1, x1;
    if (!d->sel_on) {
        return 0;
    }
    con_normalize_sel(d, &y0, &x0, &y1, &x1);
    return y >= y0 && y <= y1 && x >= x0 && x <= x1;
}

static WORD con_reverse_attr(WORD attr) {
    WORD fg = (WORD)(attr & 0x0f);
    WORD bg = (WORD)((attr >> 4) & 0x0f);
    WORD extra = (WORD)(attr & ~0x00ff);
    if (fg == bg) {
        return (WORD)(extra | (0x0f << 4));
    }
    return (WORD)(extra | bg | (fg << 4));
}

static void con_copy_screen(struct _Tn5250TerminalPrivate* d) {
    Tn5250Display* display = d->display;
    int rows, cols;
    if (display == NULL) {
        return;
    }
    rows = tn5250_display_height(display);
    cols = tn5250_display_width(display);
    con_copy_lines(d, 0, 0, rows - 1, cols - 1);
}

static void con_copy_selection(struct _Tn5250TerminalPrivate* d) {
    int y0, x0, y1, x1;
    if (!d->sel_on) {
        con_copy_screen(d);
        return;
    }
    con_normalize_sel(d, &y0, &x0, &y1, &x1);
    con_copy_lines(d, y0, x0, y1, x1);
}

static void con_paste(struct _Tn5250TerminalPrivate* d) {
    HANDLE mem;
    const wchar_t* src;
    if (!OpenClipboard(NULL)) {
        return;
    }
    mem = GetClipboardData(CF_UNICODETEXT);
    src = (mem != NULL) ? (const wchar_t*)GlobalLock(mem) : NULL;
    if (src != NULL) {
        int cr = 0;
        for (; *src != L'\0'; src++) {
            int key = 0;
            if (*src == L'\r') {
                key = K_ENTER;
                cr = 1;
            }
            else if (*src == L'\n') {
                if (cr) {
                    cr = 0;
                    continue;
                }
                key = K_ENTER;
            }
            else if (*src == L'\t') {
                key = K_TAB;
                cr = 0;
            }
            else {
                key = con_from_wide(d->codepage, *src);
                cr = 0;
            }
            if (key != 0 && con_push_key(d, key) != 0) {
                break;
            }
        }
        GlobalUnlock(mem);
    }
    CloseClipboard();
}

static int con_translate_key(struct _Tn5250TerminalPrivate* d,
                             const KEY_EVENT_RECORD* k) {
    int shift = (k->dwControlKeyState & SHIFT_PRESSED) != 0;
    int ctrl = (k->dwControlKeyState &
                (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
    int alt = (k->dwControlKeyState &
               (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) != 0;
    int enhanced = (k->dwControlKeyState & ENHANCED_KEY) != 0;
    WORD vk = k->wVirtualKeyCode;

    if (!k->bKeyDown) {
        if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) {
            if (d->ctrl_modified) {
                d->ctrl_modified = 0;
                return 0;
            }
            if (vk == VK_RCONTROL || enhanced) {
                return K_FIELDEXIT;
            }
            return K_RESET;
        }
        return 0;
    }

    if (vk == VK_SHIFT || vk == VK_MENU || vk == VK_CAPITAL || vk == VK_NUMLOCK ||
        vk == VK_LWIN || vk == VK_RWIN || vk == VK_CONTROL ||
        vk == VK_LCONTROL || vk == VK_RCONTROL) {
        return 0;
    }
    if (ctrl) {
        d->ctrl_modified = 1;
    }

    if (shift && vk == VK_TAB) return K_BACKTAB;
    if (vk >= VK_F1 && vk <= VK_F12 && !ctrl && !alt) {
        return (shift ? K_F13 : K_F1) + (vk - VK_F1);
    }
    if (vk == VK_PRIOR) return K_ROLLDN;
    if (vk == VK_NEXT) return K_ROLLUP;
    if (vk == VK_UP) return K_UP;
    if (vk == VK_DOWN) return K_DOWN;
    if (vk == VK_LEFT) return ctrl ? K_PREVFLD : K_LEFT;
    if (vk == VK_RIGHT) return ctrl ? K_NEXTFLD : K_RIGHT;
    if (vk == VK_INSERT) return shift ? K_PASTE_TEXT : K_INSERT;
    if (vk == VK_DELETE) return shift ? K_COPY_TEXT : K_DELETE;
    if (vk == VK_HOME) return K_HOME;
    if (vk == VK_END) return K_END;
    if (vk == VK_ADD) return K_FIELDPLUS;
    if (vk == VK_SUBTRACT) return K_FIELDMINUS;
    if (vk == VK_SCROLL) return K_HELP;
    if (vk == VK_RETURN) {
        if (enhanced && shift) return K_NEWLINE;
        if (enhanced) return K_FIELDEXIT;
        return K_ENTER;
    }
    if (vk == VK_BACK) return K_BACKSPACE;
    if (vk == VK_TAB) return K_TAB;
    if (vk == VK_ESCAPE) return K_ATTENTION;
    if (vk == VK_SNAPSHOT) return alt ? K_SYSREQ : K_PRINT;

    if (ctrl && !alt) {
        unsigned code = k->uChar.UnicodeChar;
        /* Windows Terminal reports Ctrl+Q as the letter Q, not as control
         * code 17. The virtual key is the reliable one. */
        if (vk >= 'A' && vk <= 'Z') {
            code = (unsigned)(vk - 'A' + 1);
        }
        else if (code >= 'a' && code <= 'z') {
            code = code - 'a' + 1;
        }
        else if (code >= 'A' && code <= 'Z') {
            code = code - 'A' + 1;
        }
        switch (code) {
        case 1: return K_ATTENTION;
        case 2: return K_ROLLDN;
        case 3: return K_COPY_TEXT;
        case 4: return K_ROLLUP;
        case 5: return K_ERASE;
        case 6: return K_ROLLUP;
        case 11: return K_FIELDEXIT;
        case 12: return K_REFRESH;
        case 15: return K_HOME;
        case 16: return K_PRINT;
        case 17: return K_CTRL('Q');
        case 18: return K_RESET;
        case 19: return K_MEMO;
        case 20: return K_TESTREQ;
        case 21: return K_ROLLDN;
        case 22: return K_PASTE_TEXT;
        case 23: return K_EXEC;
        case 24: return K_FIELDPLUS;
        default: return 0;
        }
    }
    if (alt) {
        return 0;
    }
    return con_from_wide(d->codepage, k->uChar.UnicodeChar);
}

static void con_on_key(struct _Tn5250TerminalPrivate* d,
                       const KEY_EVENT_RECORD* k) {
    int key = con_translate_key(d, k);
    int repeat;
    if (key == 0) {
        return;
    }
    repeat = k->bKeyDown ? (int)k->wRepeatCount : 1;
    if (repeat < 1) {
        repeat = 1;
    }
    while (repeat-- > 0) {
        if (key == K_CTRL('Q')) {
            d->quit = 1;
            if (d->quit_ev != NULL) {
                SetEvent(d->quit_ev);
            }
            return;
        }
        if (key == K_COPY_TEXT) {
            con_copy_selection(d);
            continue;
        }
        if (d->sel_on && d->display != NULL && k->bKeyDown) {
            d->sel_on = 0;
            tn5250_display_update(d->display);
        }
        if (key == K_PASTE_TEXT) {
            con_paste(d);
            continue;
        }
        if (con_push_key(d, key) != 0) {
            return;
        }
    }
}

static int con_mouse_cell(struct _Tn5250TerminalPrivate* d,
                          const MOUSE_EVENT_RECORD* m, int* out_x,
                          int* out_y) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    Tn5250Display* display = d->display;
    int x = m->dwMousePosition.X;
    int y = m->dwMousePosition.Y;
    int rows, cols;
    if (display == NULL) {
        return 0;
    }
    rows = tn5250_display_height(display);
    cols = tn5250_display_width(display);
    if (GetConsoleScreenBufferInfo(d->out, &info)) {
        x -= info.srWindow.Left;
        y -= info.srWindow.Top;
    }
    if (cols < 1 || rows < 1) {
        return 0;
    }
    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    if (x >= cols) {
        x = cols - 1;
    }
    if (y >= rows) {
        y = rows - 1;
    }
    *out_x = x;
    *out_y = y;
    return 1;
}

static void con_on_mouse(Tn5250Terminal* This, const MOUSE_EVENT_RECORD* m) {
    struct _Tn5250TerminalPrivate* d = This->data;
    Tn5250Display* display = d->display;
    int left, right, moved;
    int x = 0;
    int y = 0;
    if (display == NULL) {
        return;
    }
    if ((m->dwEventFlags & MOUSE_WHEELED) != 0) {
        return;
    }
    left = (m->dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED) != 0;
    right = (m->dwButtonState & RIGHTMOST_BUTTON_PRESSED) != 0;
    moved = (m->dwEventFlags & MOUSE_MOVED) != 0;
    if (!con_mouse_cell(d, m, &x, &y)) {
        return;
    }
    if (right && !moved && !left && d->sel_on && !d->sel_drag) {
        con_copy_selection(d);
        return;
    }
    if (moved) {
        if (d->sel_drag && left && (x != d->sel_x1 || y != d->sel_y1)) {
            d->sel_x1 = x;
            d->sel_y1 = y;
            d->sel_on = (x != d->sel_x0 || y != d->sel_y0);
            tn5250_display_update(display);
        }
        return;
    }
    if (left) {
        d->sel_drag = 1;
        d->sel_x0 = d->sel_x1 = x;
        d->sel_y0 = d->sel_y1 = y;
        if (d->sel_on) {
            d->sel_on = 0;
            tn5250_display_update(display);
        }
        return;
    }
    /* Button up still carries the cell under the pointer, so a drag is a
     * selection even when the console never reported the moves. */
    if (d->sel_drag) {
        d->sel_drag = 0;
        if (x != d->sel_x0 || y != d->sel_y0) {
            d->sel_x1 = x;
            d->sel_y1 = y;
            d->sel_on = 1;
            tn5250_display_update(display);
            return;
        }
        if (!d->sel_on) {
            tn5250_display_set_cursor(display, y, x);
            tn5250_display_update(display);
        }
    }
}

static void con_scale_font(struct _Tn5250TerminalPrivate* d, int cols, int rows,
                           int force_fit);

static void con_read_input(Tn5250Terminal* This) {
    DWORD pending = 0;
    while (GetNumberOfConsoleInputEvents(This->data->in, &pending) &&
           pending > 0) {
        INPUT_RECORD rec[32];
        DWORD n = 0;
        DWORD i;
        if (!ReadConsoleInputW(This->data->in, rec, 32, &n)) {
            return;
        }
        for (i = 0; i < n; i++) {
            if (rec[i].EventType == KEY_EVENT) {
                con_on_key(This->data, &rec[i].Event.KeyEvent);
            }
            else if (rec[i].EventType == MOUSE_EVENT) {
                con_on_mouse(This, &rec[i].Event.MouseEvent);
            }
            else if (rec[i].EventType == WINDOW_BUFFER_SIZE_EVENT) {
                /* One event arrives per pixel of a drag. Painting here
                 * repeats lines. The wait loop redraws once the drag stops.
                 * Resizing the console from this thread deadlocks Windows
                 * Terminal, so the handler only records the event. */
                This->data->resize_pending = 1;
            }
        }
    }
}

static void con_fit(HANDLE out, int cols, int rows) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    COORD largest;
    COORD size;
    SMALL_RECT rect;
    int win_cols = cols;
    int win_rows = rows;

    if (cols < 1 || rows < 1 || !GetConsoleScreenBufferInfo(out, &info)) {
        return;
    }
    largest = GetLargestConsoleWindowSize(out);
    if (largest.X > 0 && win_cols > largest.X) {
        win_cols = largest.X;
    }
    if (largest.Y > 0 && win_rows > largest.Y) {
        win_rows = largest.Y;
    }

    rect.Left = 0;
    rect.Top = 0;
    rect.Right = (SHORT)(win_cols - 1);
    rect.Bottom = (SHORT)(win_rows - 1);
    if ((info.srWindow.Right - info.srWindow.Left + 1) > win_cols ||
        (info.srWindow.Bottom - info.srWindow.Top + 1) > win_rows) {
        SMALL_RECT small = info.srWindow;
        if ((small.Right - small.Left + 1) > win_cols) {
            small.Right = (SHORT)(small.Left + win_cols - 1);
        }
        if ((small.Bottom - small.Top + 1) > win_rows) {
            small.Bottom = (SHORT)(small.Top + win_rows - 1);
        }
        SetConsoleWindowInfo(out, TRUE, &small);
    }

    size.X = (SHORT)cols;
    size.Y = (SHORT)rows;
    SetConsoleScreenBufferSize(out, size);
    SetConsoleWindowInfo(out, TRUE, &rect);
}

/* Grow or shrink the console font so the 5250 grid fills the window. */
static void con_scale_font(struct _Tn5250TerminalPrivate* d, int cols,
                           int rows, int force_fit) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    CONSOLE_FONT_INFOEX font;
    int win_cols, win_rows;
    int new_w, new_h;
    int changed = 0;

    if (d->fitting || cols < 1 || rows < 1) {
        return;
    }
    d->grid_cols = cols;
    d->grid_rows = rows;
    if (!GetConsoleScreenBufferInfo(d->out, &info)) {
        return;
    }
    win_cols = info.srWindow.Right - info.srWindow.Left + 1;
    win_rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (win_cols < 1 || win_rows < 1) {
        return;
    }

    memset(&font, 0, sizeof(font));
    font.cbSize = sizeof(font);
    if (!GetCurrentConsoleFontEx(d->out, FALSE, &font) ||
        font.dwFontSize.Y < 1) {
        if (force_fit) {
            con_fit(d->out, cols, rows);
        }
        return;
    }
    /* TrueType console fonts report a width of 0. Use the real cell, or
     * half the height, so the size math still has a pixel to scale. */
    if (font.dwFontSize.X < 1) {
        COORD actual = GetConsoleFontSize(d->out, font.nFont);
        if (actual.X > 0) {
            font.dwFontSize.X = actual.X;
        }
        else {
            font.dwFontSize.X = (SHORT)(font.dwFontSize.Y / 2);
        }
        if (font.dwFontSize.X < 1) {
            font.dwFontSize.X = 1;
        }
    }

    new_w = (win_cols * font.dwFontSize.X) / cols;
    new_h = (win_rows * font.dwFontSize.Y) / rows;
    if (new_w < 1) {
        new_w = 1;
    }
    if (new_h < 1) {
        new_h = 1;
    }

    d->fitting = 1;
    if (new_w != font.dwFontSize.X || new_h != font.dwFontSize.Y) {
        font.dwFontSize.X = (SHORT)new_w;
        font.dwFontSize.Y = (SHORT)new_h;
        if (SetCurrentConsoleFontEx(d->out, FALSE, &font)) {
            CONSOLE_FONT_INFOEX now;
            memset(&now, 0, sizeof(now));
            now.cbSize = sizeof(now);
            if (GetCurrentConsoleFontEx(d->out, FALSE, &now) &&
                now.dwFontSize.X == (SHORT)new_w &&
                now.dwFontSize.Y == (SHORT)new_h) {
                changed = 1;
            }
        }
    }
    if (changed || force_fit) {
        con_fit(d->out, cols, rows);
    }
    d->fitting = 0;
}

static WORD con_cell_attr(int color, int flags, int ruler) {
    WORD fg;
    WORD bg = 0;
    if ((flags & CON_NONDISPLAY) != 0) {
        return 0;
    }
    if (color < 0 || color > 7) {
        color = CON_GREEN;
    }
    fg = con_fg[color];
    if ((flags & CON_VERTICAL) != 0) {
        fg |= COMMON_LVB_GRID_LVERTICAL;
    }
    if (ruler) {
        flags |= CON_REVERSE;
    }
    if ((flags & CON_REVERSE) != 0) {
        bg = (WORD)((fg & 0x0f) << 4);
        fg = 0;
    }
    /* Windows Terminal drops COMMON_LVB_UNDERSCORE. The underline pass
     * redraws these cells with a real underline in this same color. */
    if ((flags & CON_UNDERLINE) != 0) {
        fg |= COMMON_LVB_UNDERSCORE;
    }
    return (WORD)(fg | bg);
}

static void con_put_cell(CHAR_INFO* cell, wchar_t ch, WORD attr) {
    cell->Char.UnicodeChar = ch;
    cell->Attributes = attr;
}

static void con_terminal_update(Tn5250Terminal* This, Tn5250Display* display);
static void con_terminal_update_indicators(Tn5250Terminal* This,
                                           Tn5250Display* display);

static int con_write_raw(HANDLE out, const void* data, int len) {
    const char* p = (const char*)data;
    while (len > 0) {
        DWORD chunk = (DWORD)len;
        DWORD wrote = 0;
        if (chunk > 16000) {
            chunk = 16000;
        }
        if (!WriteConsoleA(out, p, chunk, &wrote, NULL) || wrote == 0) {
            return 0;
        }
        p += wrote;
        len -= (int)wrote;
    }
    return 1;
}

/* Windows Terminal (and OpenConsole in front of it) does not honor
 * SetCurrentConsoleFontEx. Detect it so the grid is drawn as text with
 * the terminal's own font, not as a sixel bitmap. */
static int con_name_is_terminal(const char* name) {
    if (name == NULL) {
        return 0;
    }
    return strstr(name, "WindowsTerminal") != NULL ||
           strstr(name, "OpenConsole") != NULL ||
           _stricmp(name, "wt.exe") == 0;
}

static int con_use_sixel(void) {
    char env[80];
    char cls[64];
    HANDLE snap;
    PROCESSENTRY32 pe;
    DWORD pid;
    int hops;
    int yes = 0;
    HWND hwnd;

    if (GetEnvironmentVariableA("WT_SESSION", env, sizeof(env)) > 0 ||
        GetEnvironmentVariableA("WT_PROFILE_ID", env, sizeof(env)) > 0) {
        return 1;
    }
    hwnd = GetConsoleWindow();
    cls[0] = '\0';
    if (hwnd != NULL) {
        GetClassNameA(hwnd, cls, (int)sizeof(cls));
    }
    /* Default-terminal Windows Terminal does not set WT_SESSION. The console
     * window class is PseudoConsoleWindow. */
    if (strstr(cls, "PseudoConsole") != NULL ||
        strstr(cls, "CASCADIA") != NULL) {
        yes = 1;
    }
    pid = GetCurrentProcessId();
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        for (hops = 0; hops < 8; hops++) {
            DWORD parent = 0;
            int found = 0;
            pe.dwSize = sizeof(pe);
            if (!Process32First(snap, &pe)) {
                break;
            }
            do {
                if (pe.th32ProcessID != pid) {
                    continue;
                }
                found = 1;
                parent = pe.th32ParentProcessID;
                if (con_name_is_terminal(pe.szExeFile)) {
                    yes = 1;
                }
                break;
            } while (Process32Next(snap, &pe));
            if (!found || parent == 0 || parent == pid) {
                break;
            }
            pid = parent;
        }
        CloseHandle(snap);
    }
    return yes;
}

static int con_attr_index(WORD nibble) {
    switch (nibble & 7) {
    case 1: return CON_BLUE;
    case 2: return CON_GREEN;
    case 3: return CON_TURQ;
    case 4: return CON_RED;
    case 5: return CON_PINK;
    case 6: return CON_YELLOW;
    case 7: return CON_WHITE;
    default: return CON_BLACK;
    }
}

static int con_vt_add(char** p, int* n, int* cap, const char* s, int len) {
    char* grown;
    int next;
    if (len <= 0) {
        return 1;
    }
    if (*n + len + 1 > *cap) {
        next = (*cap > 0) ? *cap : 4096;
        while (next < *n + len + 1) {
            if (next > 1024 * 1024) {
                return 0;
            }
            next *= 2;
        }
        grown = (char*)realloc(*p, (size_t)next);
        if (grown == NULL) {
            return 0;
        }
        *p = grown;
        *cap = next;
    }
    memcpy(*p + *n, s, (size_t)len);
    *n += len;
    (*p)[*n] = 0;
    return 1;
}

/* Paint changed cells as truecolor text. A full-screen sixel redrew every
 * cell through GDI and then encoded the bitmap, on every update. */
static int con_vt_paint(struct _Tn5250TerminalPrivate* d, CHAR_INFO* cells,
                        int cols, int rows, int cursor_x, int cursor_y) {
    char* out = NULL;
    char prefix[160];
    char run[132 * 4];
    int n = 0;
    int cap = 0;
    int y;
    int need;
    int force;
    int ok = 0;
    int win_cols;
    CHAR_INFO* prev;
    CONSOLE_SCREEN_BUFFER_INFO info;

    if (cols < 1 || rows < 1 || cells == NULL) {
        return 0;
    }
    if (cursor_x < 0) {
        cursor_x = 0;
    }
    if (cursor_y < 0) {
        cursor_y = 0;
    }
    if (cursor_x >= cols) {
        cursor_x = cols - 1;
    }
    if (cursor_y >= rows) {
        cursor_y = rows - 1;
    }
    win_cols = cols;
    if (GetConsoleScreenBufferInfo(d->out, &info) && info.dwSize.X > 1) {
        /* The last buffer column wraps onto the next line. Stop short of it. */
        win_cols = info.dwSize.X - 1;
        d->painted_w = info.srWindow.Right - info.srWindow.Left + 1;
        d->painted_h = info.srWindow.Bottom - info.srWindow.Top + 1;
    }
    if (win_cols < 1) {
        win_cols = 1;
    }

    need = cols * rows;
    if (d->prev_count < need) {
        CHAR_INFO* grown =
            (CHAR_INFO*)realloc(d->prev, (size_t)need * sizeof(CHAR_INFO));
        if (grown == NULL) {
            return 0;
        }
        d->prev = grown;
        d->prev_count = need;
        d->vt_force = 1;
    }
    force = d->vt_force || d->prev_cols != cols || d->prev_rows != rows;
    prev = d->prev;
    /* Keep wrap off and, on a full redraw, home before clearing. WriteConsoleW
     * does not act on these sequences, so the bytes go out through
     * WriteConsoleA below. Otherwise each refresh is appended under the last. */
    if (!con_vt_add(&out, &n, &cap, "\033[?7l", 5)) {
        free(out);
        return 0;
    }
    if (force) {
        if (!con_vt_add(&out, &n, &cap, "\033[H\033[2J", 7)) {
            free(out);
            return 0;
        }
    }

    for (y = 0; y < rows; y++) {
        int x = 0;
        while (x < cols && x < win_cols) {
            int i = y * cols + x;
            int start;
            int count;
            int plen;
            WORD attr;
            COLORREF fg;
            COLORREF bg;
            if (!force &&
                prev[i].Char.UnicodeChar == cells[i].Char.UnicodeChar &&
                prev[i].Attributes == cells[i].Attributes) {
                x++;
                continue;
            }
            start = x;
            attr = cells[i].Attributes;
            x++;
            while (x < cols && x < win_cols && (x - start) < 132) {
                int j = y * cols + x;
                if (cells[j].Attributes != attr) {
                    break;
                }
                if (!force &&
                    prev[j].Char.UnicodeChar == cells[j].Char.UnicodeChar &&
                    prev[j].Attributes == cells[j].Attributes) {
                    break;
                }
                x++;
            }
            count = x - start;
            fg = con_palette[con_attr_index(attr & 0x0f)];
            bg = con_palette[con_attr_index((attr >> 4) & 0x0f)];
            plen = _snprintf(
                prefix, sizeof(prefix),
                "\033[%d;%dH\033[%d;38;2;%d;%d;%d;48;2;%d;%d;%dm", y + 1,
                start + 1, (attr & COMMON_LVB_UNDERSCORE) != 0 ? 4 : 24,
                (int)GetRValue(fg), (int)GetGValue(fg), (int)GetBValue(fg),
                (int)GetRValue(bg), (int)GetGValue(bg), (int)GetBValue(bg));
            if (plen < 1 || plen >= (int)sizeof(prefix) ||
                !con_vt_add(&out, &n, &cap, prefix, plen)) {
                free(out);
                return 0;
            }
            {
                wchar_t wide[132];
                int k;
                int bytes;
                for (k = 0; k < count; k++) {
                    wchar_t ch = cells[start + k].Char.UnicodeChar;
                    if (ch < 32 || ch == 0x7f) {
                        ch = L' ';
                    }
                    wide[k] = ch;
                }
                bytes = WideCharToMultiByte(CP_UTF8, 0, wide, count, run,
                                            (int)sizeof(run), NULL, NULL);
                if (bytes < 1 || !con_vt_add(&out, &n, &cap, run, bytes)) {
                    free(out);
                    return 0;
                }
            }
        }
    }

    if (n > 0 || cursor_x != d->vt_cursor_x || cursor_y != d->vt_cursor_y) {
        int plen = _snprintf(prefix, sizeof(prefix), "\033[%d;%dH",
                             cursor_y + 1, cursor_x + 1);
        if (plen < 1 || plen >= (int)sizeof(prefix) ||
            !con_vt_add(&out, &n, &cap, prefix, plen)) {
            free(out);
            return 0;
        }
    }
    if (n == 0) {
        ok = 1;
    }
    else {
        ok = con_write_raw(d->out, out, n);
    }
    free(out);
    if (!ok) {
        return 0;
    }
    memcpy(prev, cells, (size_t)need * sizeof(CHAR_INFO));
    d->prev_cols = cols;
    d->prev_rows = rows;
    d->vt_force = 0;
    d->vt_cursor_x = cursor_x;
    d->vt_cursor_y = cursor_y;
    return 1;
}


static void con_terminal_init(Tn5250Terminal* This) {
    struct _Tn5250TerminalPrivate* d = This->data;
    DWORD mode;
    CONSOLE_CURSOR_INFO cursor;

    d->in = GetStdHandle(STD_INPUT_HANDLE);
    d->out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (d->in == INVALID_HANDLE_VALUE || d->out == INVALID_HANDLE_VALUE ||
        !GetConsoleMode(d->in, &d->in_mode) ||
        !GetConsoleScreenBufferInfo(d->out, &d->screen) ||
        !GetConsoleCursorInfo(d->out, &d->cursor)) {
        fprintf(stderr, "telnet5250: this program must run in a console.\n");
        d->quit = 1;
        return;
    }
    d->title[0] = '\0';
    GetConsoleTitleA(d->title, sizeof(d->title));
    d->quit_ev = CreateEvent(NULL, TRUE, FALSE, NULL);
    g_con = d;
    SetConsoleCtrlHandler(con_ctrl, TRUE);
    mode = ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS;
    SetConsoleMode(d->in, mode);
    SetConsoleTitleA("telnet5250");
    cursor.dwSize = 100;
    cursor.bVisible = TRUE;
    SetConsoleCursorInfo(d->out, &cursor);
    d->active = 1;
    d->restored = 0;
    memset(&d->saved_font, 0, sizeof(d->saved_font));
    d->saved_font.cbSize = sizeof(d->saved_font);
    d->have_font = GetCurrentConsoleFontEx(d->out, FALSE, &d->saved_font);
    d->grid_cols = 80;
    d->grid_rows = 25;
    d->have_out_mode = GetConsoleMode(d->out, &d->out_mode);
    /* Windows Terminal paints escape sequences unreliably: lines repeat,
     * a resize reprints the screen, and resizing the console deadlocks.
     * WriteConsoleOutputW puts each cell on the grid. The palette below
     * is the same colors the GUI uses. */
    d->wt = con_use_sixel();
    d->vt = 0;
    d->alt = 0;
    d->vt_cursor_x = -1;
    d->vt_cursor_y = -1;
    d->out_cp = GetConsoleOutputCP();
    con_set_palette(d->out);
    /* The alternate screen is a grid: a resize does not reflow it into
     * copies of the same line, and it has no scrollback above the viewport.
     * Cell writes below do the painting. Escape sequences are only used to
     * enter and leave that grid. */
    if (d->have_out_mode) {
        DWORD out_mode = d->out_mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        if (SetConsoleMode(d->out, out_mode)) {
            const char* enter = "\033[?1049h\033[?7l\033[?25h";
            if (con_write_raw(d->out, enter, (int)strlen(enter))) {
                d->alt = 1;
            }
        }
    }
    if (!d->wt && !d->alt) {
        con_fit(d->out, 80, 25);
    }
}

static void con_set_palette(HANDLE out) {
    CONSOLE_SCREEN_BUFFER_INFOEX info;
    int i;
    memset(&info, 0, sizeof(info));
    info.cbSize = sizeof(info);
    if (!GetConsoleScreenBufferInfoEx(out, &info)) {
        return;
    }
    for (i = 0; i < 16; i++) {
        info.ColorTable[i] = RGB(0, 0, 0);
    }
    /* Index is the console attribute nibble: 1 blue, 2 green, 4 red,
     * plus 8 for intensity. Both forms of each 5250 color are set. */
    info.ColorTable[0] = RGB(0, 0, 0);
    info.ColorTable[8] = RGB(0, 0, 0);
    info.ColorTable[1] = RGB(0, 255, 255);
    info.ColorTable[9] = RGB(0, 255, 255);
    info.ColorTable[2] = RGB(0, 255, 0);
    info.ColorTable[10] = RGB(0, 255, 0);
    info.ColorTable[3] = RGB(0, 128, 128);
    info.ColorTable[11] = RGB(0, 128, 128);
    info.ColorTable[4] = RGB(255, 0, 0);
    info.ColorTable[12] = RGB(255, 0, 0);
    info.ColorTable[5] = RGB(255, 0, 255);
    info.ColorTable[13] = RGB(255, 0, 255);
    info.ColorTable[6] = RGB(255, 255, 0);
    info.ColorTable[14] = RGB(255, 255, 0);
    info.ColorTable[7] = RGB(255, 255, 255);
    info.ColorTable[15] = RGB(255, 255, 255);
    /* Get returns an inclusive rectangle; Set treats it as exclusive. */
    info.srWindow.Right += 1;
    info.srWindow.Bottom += 1;
    SetConsoleScreenBufferInfoEx(out, &info);
}

static void con_restore(struct _Tn5250TerminalPrivate* d) {
    SMALL_RECT win;
    if (d == NULL || !d->active) {
        return;
    }
    if (InterlockedExchange(&d->restored, 1) != 0) {
        return;
    }
    if (d->alt || d->vt) {
        const char* leave = "\033[0 q\033[?7h\033[?25h\033[?1049l";
        con_write_raw(d->out, leave, (int)strlen(leave));
        SetConsoleOutputCP(d->out_cp);
    }
    if (d->have_out_mode) {
        SetConsoleMode(d->out, d->out_mode);
    }
    SetConsoleCtrlHandler(con_ctrl, FALSE);
    SetConsoleMode(d->in, d->in_mode);
    SetConsoleCursorInfo(d->out, &d->cursor);
    if (d->have_font) {
        d->saved_font.cbSize = sizeof(d->saved_font);
        SetCurrentConsoleFontEx(d->out, FALSE, &d->saved_font);
    }
    if (d->title[0] != '\0') {
        SetConsoleTitleA(d->title);
    }
    win = d->screen.srWindow;
    /* Make the window small enough that the original buffer size is legal. */
    {
        SMALL_RECT tiny;
        tiny.Left = 0;
        tiny.Top = 0;
        tiny.Right = 0;
        tiny.Bottom = 0;
        SetConsoleWindowInfo(d->out, TRUE, &tiny);
    }
    SetConsoleScreenBufferSize(d->out, d->screen.dwSize);
    SetConsoleWindowInfo(d->out, TRUE, &win);
    if (g_con == d) {
        g_con = NULL;
    }
    d->active = 0;
}

static BOOL WINAPI con_ctrl(DWORD type) {
    struct _Tn5250TerminalPrivate* d = g_con;
    if (type == CTRL_C_EVENT) {
        return TRUE;
    }
    if (type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT ||
        type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT) {
        if (d != NULL) {
            d->quit = 1;
            if (d->quit_ev != NULL) {
                SetEvent(d->quit_ev);
            }
            if (type != CTRL_BREAK_EVENT) {
                con_restore(d);
            }
        }
        return TRUE;
    }
    return FALSE;
}

static void con_terminal_term(Tn5250Terminal* This) {
    struct _Tn5250TerminalPrivate* d = This->data;
    con_restore(d);
    if (d->sock_ev != NULL) {
        WSACloseEvent(d->sock_ev);
        d->sock_ev = NULL;
    }
    if (d->quit_ev != NULL) {
        CloseHandle(d->quit_ev);
        d->quit_ev = NULL;
    }
    if (d->cells != NULL) {
        free(d->cells);
        d->cells = NULL;
        d->cell_count = 0;
    }
    if (d->prev != NULL) {
        free(d->prev);
        d->prev = NULL;
        d->prev_count = 0;
    }
}

static void con_terminal_destroy(Tn5250Terminal* This) {
    con_terminal_term(This);
    free(This->data);
    free(This);
}

static int con_terminal_width(Tn5250Terminal* This) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(This->data->out, &info)) {
        return info.dwSize.X;
    }
    return 80;
}

static int con_terminal_height(Tn5250Terminal* This) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(This->data->out, &info)) {
        return info.dwSize.Y;
    }
    return 25;
}

static int con_terminal_flags(Tn5250Terminal* This) {
    (void)This;
    return TN5250_TERMINAL_HAS_COLOR;
}

/* WriteConsoleOutput uses screen-buffer coordinates. The visible window is
 * srWindow, which is not always (0,0): a tall scrollback keeps the prompt
 * at the bottom, and a write at (0,0) lands above what the user can see. */
static int con_viewport(HANDLE out, int* left, int* top, int* width,
                        int* height) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(out, &info)) {
        *left = 0;
        *top = 0;
        *width = 0;
        *height = 0;
        return 0;
    }
    *left = info.srWindow.Left;
    *top = info.srWindow.Top;
    *width = info.srWindow.Right - info.srWindow.Left + 1;
    *height = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (*width < 0) {
        *width = 0;
    }
    if (*height < 0) {
        *height = 0;
    }
    return 1;
}

/* Grow the buffer so the grid fits. Do not move or shrink the window:
 * SetConsoleWindowInfo from this process deadlocks Windows Terminal. */
static void con_grow_buffer(HANDLE out, int left, int top, int cols, int rows) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    COORD size;
    if (cols < 1 || rows < 1 || !GetConsoleScreenBufferInfo(out, &info)) {
        return;
    }
    size = info.dwSize;
    if (size.X < (SHORT)(left + cols)) {
        size.X = (SHORT)(left + cols);
    }
    if (size.Y < (SHORT)(top + rows)) {
        size.Y = (SHORT)(top + rows);
    }
    if (size.X != info.dwSize.X || size.Y != info.dwSize.Y) {
        SetConsoleScreenBufferSize(out, size);
    }
}

static void con_write_cells(HANDLE out, const CHAR_INFO* cells, int cols,
                            int rows, int x, int y) {
    COORD size;
    COORD origin;
    SMALL_RECT rect;
    if (out == NULL || cells == NULL || cols < 1 || rows < 1) {
        return;
    }
    size.X = (SHORT)cols;
    size.Y = (SHORT)rows;
    origin.X = 0;
    origin.Y = 0;
    rect.Left = (SHORT)x;
    rect.Top = (SHORT)y;
    rect.Right = (SHORT)(x + cols - 1);
    rect.Bottom = (SHORT)(y + rows - 1);
    WriteConsoleOutputW(out, cells, size, origin, &rect);
}

/* A nondisplay cell is black on black. The console caret is drawn in the
 * cell color, so a password field has no visible cursor. The GUI inverts
 * the cell, which turns that blank into a solid block. */
static void con_mark_cursor_cell(CHAR_INFO* cells, int cols, int rows, int cx,
                                 int cy) {
    CHAR_INFO* cur;
    WORD fg;
    WORD bg;
    if (cells == NULL || cx < 0 || cy < 0 || cx >= cols || cy >= rows) {
        return;
    }
    cur = &cells[(cy * cols) + cx];
    fg = (WORD)(cur->Attributes & 0x0f);
    bg = (WORD)((cur->Attributes >> 4) & 0x0f);
    if (fg != bg) {
        return;
    }
    cur->Attributes = (WORD)(BACKGROUND_RED | BACKGROUND_GREEN |
                             BACKGROUND_BLUE | BACKGROUND_INTENSITY);
    if (cur->Char.UnicodeChar == 0) {
        cur->Char.UnicodeChar = L' ';
    }
}

static void con_blank_outside(HANDLE out, int left, int top, int view_w,
                              int view_h, int used_cols, int used_rows) {
    CHAR_INFO* row;
    int x;
    int y;
    if (view_w < 1 || view_h < 1) {
        return;
    }
    row = (CHAR_INFO*)malloc((size_t)view_w * sizeof(CHAR_INFO));
    if (row == NULL) {
        return;
    }
    for (x = 0; x < view_w; x++) {
        row[x].Char.UnicodeChar = L' ';
        row[x].Attributes = 0;
    }
    for (y = 0; y < view_h; y++) {
        int from = (y < used_rows) ? used_cols : 0;
        int n;
        if (from >= view_w) {
            continue;
        }
        n = view_w - from;
        con_write_cells(out, row, n, 1, left + from, top + y);
    }
    free(row);
}

static void con_terminal_update(Tn5250Terminal* This, Tn5250Display* display) {
    struct _Tn5250TerminalPrivate* d = This->data;
    int rows, cols, y, x, need;
    unsigned char attr = 0x20;
    CHAR_INFO* cells;
    const char* mapname;

    if (!d->active || display == NULL) {
        return;
    }
    d->display = display;
    mapname = (display->map != NULL) ? display->map->name : NULL;
    d->codepage = con_codepage(mapname);

    rows = tn5250_display_height(display);
    cols = tn5250_display_width(display);
    if (rows < 1 || cols < 1) {
        return;
    }
    if (d->last_width != cols || d->last_height != rows) {
        if (!d->wt && !d->alt) {
            con_scale_font(d, cols, rows + 1, 1);
        }
        d->last_width = cols;
        d->last_height = rows;
    }

    need = cols * (rows + 1);
    if (d->cell_count < need) {
        CHAR_INFO* grown =
            (CHAR_INFO*)realloc(d->cells, (size_t)need * sizeof(CHAR_INFO));
        if (grown == NULL) {
            return;
        }
        d->cells = grown;
        d->cell_count = need;
    }
    cells = d->cells;

    for (y = 0; y < rows; y++) {
        for (x = 0; x < cols; x++) {
            unsigned char c = tn5250_display_char_at(display, y, x);
            int ruler = 0;
            wchar_t w = L' ';
            int flags;
            int color;
            if (d->ruler && (x == tn5250_display_cursor_x(display) ||
                             y == tn5250_display_cursor_y(display))) {
                ruler = 1;
            }
            if ((c & 0xe0) == 0x20) {
                attr = c;
                flags = con_attrs[0].flags;
                color = con_attrs[0].color;
            }
            else {
                int idx = (attr >= 0x20 && attr <= 0x3f) ? (attr - 0x20) : 0;
                flags = con_attrs[idx].flags;
                color = con_attrs[idx].color;
                if ((flags & CON_NONDISPLAY) == 0) {
                    if ((c == 0x1f) || (c == 0x3f)) {
                        w = L' ';
                        flags ^= CON_REVERSE;
                    }
                    else if ((c < 0x40 && c > 0x00) || c == 0xff) {
                        w = L' ';
                    }
                    else {
                        unsigned char local = tn5250_char_map_to_local(
                            tn5250_display_char_map(display), c);
                        w = con_to_wide(d->codepage, local);
                    }
                }
            }
            /* A blank underlined cell is the entry-field line. Drawing it
             * afterwards with cursor-addressing repaints the field on every
             * key and the screen flickers. A bottom block is part of the
             * cell, in the field color, and is painted with the rest. */
            if ((flags & CON_NONDISPLAY) == 0 &&
                (flags & CON_UNDERLINE) != 0 && w == L' ') {
                w = d->underscores ? L'_' : L'\u2581';
                flags &= ~CON_UNDERLINE;
            }
            con_put_cell(&cells[y * cols + x], w,
                         con_cell_attr(color, flags, ruler));
            if (con_cell_selected(d, x, y)) {
                cells[y * cols + x].Attributes =
                    con_reverse_attr(cells[y * cols + x].Attributes);
            }
        }
    }
    con_mark_cursor_cell(cells, cols, rows, tn5250_display_cursor_x(display),
                         tn5250_display_cursor_y(display));

    if (!d->vt) {
        int left = 0;
        int top = 0;
        int view_w = 0;
        int view_h = 0;
        con_viewport(d->out, &left, &top, &view_w, &view_h);
        con_grow_buffer(d->out, left, top, cols, rows + 1);
        con_viewport(d->out, &left, &top, &view_w, &view_h);
        con_write_cells(d->out, cells, cols, rows, left, top);
    }
    con_terminal_update_indicators(This, display);
    if (!d->vt) {
        int left = 0;
        int top = 0;
        int view_w = 0;
        int view_h = 0;
        con_viewport(d->out, &left, &top, &view_w, &view_h);
        con_blank_outside(d->out, left, top, view_w, view_h, cols, rows + 1);
    }
}

static void con_terminal_update_indicators(Tn5250Terminal* This,
                                           Tn5250Display* display) {
    struct _Tn5250TerminalPrivate* d = This->data;
    int inds = tn5250_display_indicators(display);
    int cols = tn5250_display_width(display);
    int row = tn5250_display_height(display);
    char ind[132];
    int i;
    int n;
    CHAR_INFO* cells;
    COORD cursor;
    /* White on black, the same as the GUI status line (attribute 0x22).
     * BACKGROUND_BLUE follows the 5250 blue attribute, which is cyan, so
     * white text on that bar does not read. */
    WORD attr = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE |
                FOREGROUND_INTENSITY;

    if (!d->active || cols < 1 || row < 0) {
        return;
    }
    n = cols;
    if (n > (int)sizeof(ind)) {
        n = (int)sizeof(ind);
    }
    memset(ind, ' ', sizeof(ind));
    memcpy(ind, "5250", 4);
    if ((inds & TN5250_DISPLAY_IND_MESSAGE_WAITING) != 0) {
        memcpy(ind + 23, "MW", 2);
    }
    if ((inds & TN5250_DISPLAY_IND_INHIBIT) != 0) {
        memcpy(ind + 9, "X II", 4);
    }
    else if ((inds & TN5250_DISPLAY_IND_X_CLOCK) != 0) {
        memcpy(ind + 9, "X CLOCK", 7);
    }
    else if ((inds & TN5250_DISPLAY_IND_X_SYSTEM) != 0) {
        memcpy(ind + 9, "X SYSTEM", 8);
    }
    if ((inds & TN5250_DISPLAY_IND_INSERT) != 0) {
        memcpy(ind + 30, "IM", 2);
    }
    if ((inds & TN5250_DISPLAY_IND_FER) != 0) {
        memcpy(ind + 33, "FER", 3);
    }
    if ((inds & TN5250_DISPLAY_IND_MACRO) != 0 && n > 65) {
        memcpy(ind + 54, tn5250_macro_printstate(display), 11);
    }
    if (n >= 80) {
        sprintf(ind + 72, "%03.3d/%03.3d", tn5250_display_cursor_x(display) + 1,
                tn5250_display_cursor_y(display) + 1);
    }

    if (d->cell_count < cols * (row + 1)) {
        return;
    }
    cells = d->cells + (row * cols);
    for (i = 0; i < cols; i++) {
        char ch = (i < n) ? ind[i] : ' ';
        if (ch == '\0') {
            ch = ' ';
        }
        con_put_cell(&cells[i], (wchar_t)(unsigned char)ch, attr);
    }

    cursor.X = (SHORT)tn5250_display_cursor_x(display);
    cursor.Y = (SHORT)tn5250_display_cursor_y(display);
    if (cursor.X < 0) cursor.X = 0;
    if (cursor.Y < 0) cursor.Y = 0;
    if (cursor.X >= cols) cursor.X = (SHORT)(cols - 1);
    if (cursor.Y >= row) cursor.Y = (SHORT)(row - 1);
    if (d->vt) {
        con_vt_paint(d, d->cells, cols, row + 1, cursor.X, cursor.Y);
        return;
    }

    {
        int left = 0;
        int top = 0;
        int view_w = 0;
        int view_h = 0;
        CONSOLE_SCREEN_BUFFER_INFO info;
        con_viewport(d->out, &left, &top, &view_w, &view_h);
        con_write_cells(d->out, cells, cols, 1, left, top + row);
        cursor.X = (SHORT)(left + cursor.X);
        cursor.Y = (SHORT)(top + cursor.Y);
        /* Keep the viewport where the grid was written. Moving the caret
         * below the window scrolls the menu off the top. */
        if (GetConsoleScreenBufferInfo(d->out, &info)) {
            if (cursor.X < info.srWindow.Left) {
                cursor.X = info.srWindow.Left;
            }
            if (cursor.X > info.srWindow.Right) {
                cursor.X = info.srWindow.Right;
            }
            if (cursor.Y < info.srWindow.Top) {
                cursor.Y = info.srWindow.Top;
            }
            if (cursor.Y > info.srWindow.Bottom) {
                cursor.Y = info.srWindow.Bottom;
            }
        }
        SetConsoleCursorPosition(d->out, cursor);
    }
}

/* Bytes already queued when WSAEventSelect is called never signal FD_READ.
 * The host often sends the panel while the terminal is still starting. */
static int con_socket_pending(Tn5250Terminal* This) {
    fd_set fds;
    struct timeval tv;
    SOCKET sock;

    if (WAS_INVAL_SOCK(This->conn_fd)) {
        return 0;
    }
    sock = (SOCKET)This->conn_fd;
    FD_ZERO(&fds);
    FD_SET(sock, &fds);
    tv.tv_sec = 0;
    tv.tv_usec = 0;
    return select(0, &fds, NULL, NULL, &tv) > 0;
}

static int con_terminal_waitevent(Tn5250Terminal* This) {
    struct _Tn5250TerminalPrivate* d = This->data;
    HANDLE wait[3];
    DWORD nwait;

    if (d->quit) {
        return TN5250_TERMINAL_EVENT_QUIT;
    }
    if (!d->active) {
        return TN5250_TERMINAL_EVENT_QUIT;
    }
    if (d->key_head != d->key_tail) {
        return TN5250_TERMINAL_EVENT_KEY;
    }

    if (!WAS_INVAL_SOCK(This->conn_fd) && d->sock_ev_fd != (SOCKET)This->conn_fd) {
        if (d->sock_ev == NULL) {
            d->sock_ev = WSACreateEvent();
        }
        if (d->sock_ev != NULL &&
            WSAEventSelect((SOCKET)This->conn_fd, d->sock_ev,
                           FD_READ | FD_CLOSE) == 0) {
            d->sock_ev_fd = (SOCKET)This->conn_fd;
        }
    }
    if (con_socket_pending(This)) {
        return TN5250_TERMINAL_EVENT_DATA;
    }

    for (;;) {
        int result = 0;
        DWORD wr;
        if (d->quit) {
            return TN5250_TERMINAL_EVENT_QUIT;
        }
        nwait = 0;
        if (d->quit_ev != NULL) {
            wait[nwait++] = d->quit_ev;
        }
        wait[nwait++] = d->in;
        if (d->sock_ev != NULL && d->sock_ev_fd == (SOCKET)This->conn_fd) {
            wait[nwait++] = (HANDLE)d->sock_ev;
        }
        wr = WaitForMultipleObjects(
            nwait, wait, FALSE, d->resize_pending ? 80 : INFINITE);
        if (wr == WAIT_TIMEOUT) {
            if (d->resize_pending && d->display != NULL) {
                d->resize_pending = 0;
                d->vt_force = 1;
                tn5250_display_update(d->display);
            }
            continue;
        }
        if (wr == WAIT_FAILED) {
            return TN5250_TERMINAL_EVENT_QUIT;
        }
        if (d->quit_ev != NULL &&
            WaitForSingleObject(d->quit_ev, 0) == WAIT_OBJECT_0) {
            return TN5250_TERMINAL_EVENT_QUIT;
        }
        con_read_input(This);
        if (d->sock_ev != NULL && d->sock_ev_fd == (SOCKET)This->conn_fd &&
            WaitForSingleObject((HANDLE)d->sock_ev, 0) == WAIT_OBJECT_0) {
            WSANETWORKEVENTS nev;
            memset(&nev, 0, sizeof(nev));
            WSAEnumNetworkEvents((SOCKET)This->conn_fd, d->sock_ev, &nev);
            if ((nev.lNetworkEvents & (FD_READ | FD_CLOSE)) != 0) {
                result |= TN5250_TERMINAL_EVENT_DATA;
            }
        }
        if (d->key_head != d->key_tail) {
            result |= TN5250_TERMINAL_EVENT_KEY;
        }
        if (d->quit) {
            result |= TN5250_TERMINAL_EVENT_QUIT;
        }
        if (result != 0) {
            return result;
        }
    }
}

static int con_terminal_getkey(Tn5250Terminal* This) {
    return con_pop_key(This->data);
}

static void con_terminal_beep(Tn5250Terminal* This) {
    (void)This;
    MessageBeep(MB_OK);
}

static int con_terminal_enhanced(Tn5250Terminal* This) {
    (void)This;
    return 0;
}

static int con_terminal_config(Tn5250Terminal* This, Tn5250Config* config) {
    if (tn5250_config_get(config, "ruler") != NULL) {
        This->data->ruler = tn5250_config_get_bool(config, "ruler");
    }
    if (tn5250_config_get(config, "underscores") != NULL) {
        This->data->underscores = tn5250_config_get_bool(config, "underscores");
    }
    return 0;
}

static void con_noop_window(Tn5250Terminal* This, Tn5250Display* display,
                            Tn5250Window* window) {
    (void)This;
    (void)display;
    (void)window;
}

static void con_noop_scrollbar(Tn5250Terminal* This, Tn5250Display* display,
                               Tn5250Scrollbar* scrollbar) {
    (void)This;
    (void)display;
    (void)scrollbar;
}

static void con_noop_scrollbar_destroy(Tn5250Terminal* This,
                                       Tn5250Display* display) {
    (void)This;
    (void)display;
}

static void con_noop_menubar(Tn5250Terminal* This, Tn5250Display* display,
                             Tn5250Menubar* menubar) {
    (void)This;
    (void)display;
    (void)menubar;
}

static void con_noop_menuitem(Tn5250Terminal* This, Tn5250Display* display,
                              Tn5250Menuitem* menuitem) {
    (void)This;
    (void)display;
    (void)menuitem;
}

Tn5250Terminal* tn5250_console_terminal_new(void) {
    Tn5250Terminal* r = tn5250_new(Tn5250Terminal, 1);
    if (r == NULL) {
        return NULL;
    }
    r->data = tn5250_new(struct _Tn5250TerminalPrivate, 1);
    if (r->data == NULL) {
        free(r);
        return NULL;
    }
    r->data->in = INVALID_HANDLE_VALUE;
    r->data->out = INVALID_HANDLE_VALUE;
    r->data->sock_ev_fd = INVALID_SOCKET;
    r->data->codepage = 28591;
    r->conn_fd = (SOCKET_TYPE)-1;
    r->init = con_terminal_init;
    r->term = con_terminal_term;
    r->destroy = con_terminal_destroy;
    r->width = con_terminal_width;
    r->height = con_terminal_height;
    r->flags = con_terminal_flags;
    r->update = con_terminal_update;
    r->update_indicators = con_terminal_update_indicators;
    r->waitevent = con_terminal_waitevent;
    r->getkey = con_terminal_getkey;
    r->putkey = NULL;
    r->beep = con_terminal_beep;
    r->enhanced = con_terminal_enhanced;
    r->config = con_terminal_config;
    r->create_window = con_noop_window;
    r->destroy_window = con_noop_window;
    r->create_scrollbar = con_noop_scrollbar;
    r->destroy_scrollbar = con_noop_scrollbar_destroy;
    r->create_menubar = con_noop_menubar;
    r->destroy_menubar = con_noop_menubar;
    r->create_menuitem = con_noop_menuitem;
    r->destroy_menuitem = con_noop_menuitem;
    return r;
}
