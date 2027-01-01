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

    /* Windows Terminal ignores SetCurrentConsoleFontEx, so the 5250 grid is
     * painted as a sixel sized to the viewport. The terminal scales it. */
    int sixel;
    DWORD out_mode;
    int have_out_mode;
    int view_cols;
    int view_rows;
    int sixel_view_cols;
    int sixel_view_rows;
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

/* Same order as con_fg. Windows Terminal draws a sixel at 10x20 pixels per
 * cell and scales that image to the real font. */
static const COLORREF con_palette[8] = {
    RGB(0, 255, 0),
    RGB(255, 255, 255),
    RGB(255, 0, 0),
    RGB(0, 255, 255),
    RGB(255, 255, 0),
    RGB(255, 0, 255),
    RGB(0, 0, 255),
    RGB(0, 0, 0)
};

#define CON_SIXEL_CELL_W 10
#define CON_SIXEL_CELL_H 20

static void con_restore(struct _Tn5250TerminalPrivate* d);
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

static void con_copy_screen(struct _Tn5250TerminalPrivate* d) {
    Tn5250Display* display = d->display;
    int rows, cols, y, x, n;
    wchar_t* text;
    HGLOBAL mem;
    wchar_t* dst;
    unsigned char attr = 0x20;

    if (display == NULL) {
        return;
    }
    rows = tn5250_display_height(display);
    cols = tn5250_display_width(display);
    if (rows < 1 || cols < 1) {
        return;
    }
    text = (wchar_t*)malloc((size_t)(rows * (cols + 2) + 1) * sizeof(wchar_t));
    if (text == NULL) {
        return;
    }
    n = 0;
    for (y = 0; y < rows; y++) {
        int end = 0;
        for (x = 0; x < cols; x++) {
            unsigned char c = tn5250_display_char_at(display, y, x);
            wchar_t w = L' ';
            if ((c & 0xe0) == 0x20) {
                attr = c;
            }
            else if ((con_attrs[(attr - 0x20) & 31].flags & CON_NONDISPLAY) ==
                     0) {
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
            text[n++] = w;
            if (w != L' ') {
                end = n;
            }
        }
        n = end;
        text[n++] = L'\r';
        text[n++] = L'\n';
    }
    text[n] = L'\0';

    if (OpenClipboard(NULL)) {
        EmptyClipboard();
        mem = GlobalAlloc(GMEM_MOVEABLE, (size_t)(n + 1) * sizeof(wchar_t));
        if (mem != NULL) {
            dst = (wchar_t*)GlobalLock(mem);
            if (dst != NULL) {
                memcpy(dst, text, (size_t)(n + 1) * sizeof(wchar_t));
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
    free(text);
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
        if (code == 0 && vk >= 'A' && vk <= 'Z') {
            code = (unsigned)(vk - 'A' + 1);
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
            con_copy_screen(d);
            continue;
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

static void con_on_mouse(Tn5250Terminal* This, const MOUSE_EVENT_RECORD* m) {
    Tn5250Display* display = This->data->display;
    int x, y;
    if (display == NULL) {
        return;
    }
    if ((m->dwButtonState & FROM_LEFT_1ST_BUTTON_PRESSED) == 0) {
        return;
    }
    if ((m->dwEventFlags & (MOUSE_MOVED | MOUSE_WHEELED)) != 0) {
        return;
    }
    x = m->dwMousePosition.X;
    y = m->dwMousePosition.Y;
    if (This->data->sixel && This->data->view_cols > 0 &&
        This->data->view_rows > 0) {
        int gw = tn5250_display_width(display);
        int gh = tn5250_display_height(display) + 1;
        if (gw < 1) {
            gw = 1;
        }
        if (gh < 1) {
            gh = 1;
        }
        x = x * gw / This->data->view_cols;
        y = y * gh / This->data->view_rows;
    }
    if (y < 0 || x < 0 || y >= tn5250_display_height(display) ||
        x >= tn5250_display_width(display)) {
        return;
    }
    tn5250_display_set_cursor(display, y, x);
    tn5250_display_update(display);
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
                if (This->data->sixel && This->data->display != NULL) {
                    tn5250_display_update(This->data->display);
                }
                else if (This->data->grid_cols > 0 &&
                         This->data->grid_rows > 0) {
                    con_scale_font(This->data, This->data->grid_cols,
                                   This->data->grid_rows, 0);
                }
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
        flags |= CON_UNDERLINE;
    }
    if (ruler) {
        flags |= CON_REVERSE;
    }
    if ((flags & CON_REVERSE) != 0) {
        bg = (WORD)((fg & 0x0f) << 4);
        fg = 0;
    }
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

static int con_add(char** p, int* n, int* cap, const void* s, int len) {
    char* grown;
    int next;
    if (len <= 0) {
        return 1;
    }
    if (*n + len + 1 > *cap) {
        next = (*cap > 0) ? *cap : 4096;
        while (next < *n + len + 1) {
            if (next > 32 * 1024 * 1024) {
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
    (*p)[*n] = '\0';
    return 1;
}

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

static int con_add_run(char** p, int* n, int* cap, char ch, int count) {
    char tmp[16];
    int len;
    if (count <= 0) {
        return 1;
    }
    if (count < 4) {
        while (count-- > 0) {
            if (!con_add(p, n, cap, &ch, 1)) {
                return 0;
            }
        }
        return 1;
    }
    len = sprintf(tmp, "!%d%c", count, ch);
    return con_add(p, n, cap, tmp, len);
}

/* Windows Terminal (and OpenConsole in front of it) does not honor
 * SetCurrentConsoleFontEx. A sixel image is the way the glyphs can grow
 * and shrink with the window. */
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

static int con_nearest(DWORD pix) {
    int b = (int)(pix & 0xff);
    int g = (int)((pix >> 8) & 0xff);
    int r = (int)((pix >> 16) & 0xff);
    int i;
    int best = CON_BLACK;
    int best_d = 1 << 30;
    for (i = 0; i < 8; i++) {
        int dr = r - (int)GetRValue(con_palette[i]);
        int dg = g - (int)GetGValue(con_palette[i]);
        int db = b - (int)GetBValue(con_palette[i]);
        int d = dr * dr + dg * dg + db * db;
        if (d < best_d) {
            best_d = d;
            best = i;
            if (d == 0) {
                return i;
            }
        }
    }
    return best;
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

/* Draw the 5250 grid into a sixel that occupies the current viewport.
 * Returns 1 when the image was written. */
static int con_sixel_emit(struct _Tn5250TerminalPrivate* d, CHAR_INFO* cells,
                          int cols, int rows, int cursor_x, int cursor_y) {
    CONSOLE_SCREEN_BUFFER_INFO info;
    BITMAPINFO bmi;
    LOGFONT lf;
    HDC dc;
    HBITMAP dib;
    HBITMAP old_bm;
    HFONT font;
    HFONT old_font;
    HPEN pens[8];
    HPEN old_pen;
    void* bits;
    DWORD* px;
    char* out;
    char* band;
    char tmp[64];
    int view_cols, view_rows, pix_w, pix_h, cell_w, cell_h, ox, oy;
    int x, y, i, n, cap, len, band_i, color, used, run, mark;
    int ok = 0;

    if (!GetConsoleScreenBufferInfo(d->out, &info)) {
        return 0;
    }
    view_cols = info.srWindow.Right - info.srWindow.Left + 1;
    view_rows = info.srWindow.Bottom - info.srWindow.Top + 1;
    if (view_cols < 1 || view_rows < 1 || cols < 1 || rows < 1) {
        return 0;
    }
    if (view_cols > 500) {
        view_cols = 500;
    }
    if (view_rows > 200) {
        view_rows = 200;
    }
    /* Windows Terminal maps a sixel onto a 10x20 cell and scales that
     * grid to the window, so this bitmap fills the viewport exactly. */
    pix_w = view_cols * CON_SIXEL_CELL_W;
    pix_h = view_rows * CON_SIXEL_CELL_H;
    cell_w = pix_w / cols;
    cell_h = pix_h / rows;
    if (cell_w < 1) {
        cell_w = 1;
    }
    if (cell_h < 1) {
        cell_h = 1;
    }
    ox = (pix_w - cell_w * cols) / 2;
    oy = (pix_h - cell_h * rows) / 2;
    if (ox < 0) {
        ox = 0;
    }
    if (oy < 0) {
        oy = 0;
    }

    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth = pix_w;
    /* A top-down DIB (negative height) accepts the opaque fill and then
     * drops the glyphs. Bottom-up keeps both. Row 0 in the buffer is the
     * bottom of the image. */
    bmi.bmiHeader.biHeight = pix_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    dc = CreateCompatibleDC(NULL);
    dib = NULL;
    bits = NULL;
    if (dc != NULL) {
        dib = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    }
    if (dc == NULL || dib == NULL || bits == NULL) {
        if (dib != NULL) {
            DeleteObject(dib);
        }
        if (dc != NULL) {
            DeleteDC(dc);
        }
        return 0;
    }
    memset(bits, 0, (size_t)pix_w * (size_t)pix_h * 4);
    old_bm = (HBITMAP)SelectObject(dc, dib);
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -cell_h;
    lf.lfWidth = cell_w;
    lf.lfWeight = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfOutPrecision = OUT_TT_PRECIS;
    lf.lfQuality = NONANTIALIASED_QUALITY;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;
    strcpy(lf.lfFaceName, "Courier New");
    font = CreateFontIndirect(&lf);
    old_font = (HFONT)SelectObject(dc, font);
    SetTextAlign(dc, TA_TOP | TA_LEFT | TA_NOUPDATECP);
    SetBkMode(dc, OPAQUE);
    old_pen = NULL;
    for (i = 0; i < 8; i++) {
        pens[i] = CreatePen(PS_SOLID, 1, con_palette[i]);
    }

    for (y = 0; y < rows; y++) {
        for (x = 0; x < cols; x++) {
            CHAR_INFO* cell = &cells[y * cols + x];
            RECT rc;
            wchar_t ch;
            int fg = con_attr_index(cell->Attributes & 0x0f);
            int bg = con_attr_index((cell->Attributes >> 4) & 0x0f);
            if (x == cursor_x && y == cursor_y) {
                int swap = fg;
                fg = bg;
                bg = swap;
                if (fg == bg) {
                    fg = (bg == CON_BLACK) ? CON_GREEN : CON_BLACK;
                }
            }
            rc.left = ox + x * cell_w;
            rc.top = oy + y * cell_h;
            rc.right = rc.left + cell_w;
            rc.bottom = rc.top + cell_h;
            ch = cell->Char.UnicodeChar;
            if (ch == 0) {
                ch = L' ';
            }
            SetTextColor(dc, con_palette[fg]);
            SetBkColor(dc, con_palette[bg]);
            ExtTextOutW(dc, rc.left, rc.top, ETO_CLIPPED | ETO_OPAQUE, &rc,
                        &ch, 1, NULL);
            if ((cell->Attributes & COMMON_LVB_UNDERSCORE) != 0 &&
                pens[fg] != NULL) {
                int line_y = rc.bottom - 2;
                if (line_y < rc.top) {
                    line_y = rc.top;
                }
                if (old_pen == NULL) {
                    old_pen = (HPEN)SelectObject(dc, pens[fg]);
                }
                else {
                    SelectObject(dc, pens[fg]);
                }
                MoveToEx(dc, rc.left, line_y, NULL);
                LineTo(dc, rc.right, line_y);
            }
        }
    }
    GdiFlush();

    out = NULL;
    n = 0;
    cap = 0;
    band = (char*)malloc((size_t)pix_w);
    if (band != NULL &&
        con_add(&out, &n, &cap, "\033[?25l\033[H",
                (int)strlen("\033[?25l\033[H"))) {
        if (d->sixel_view_cols != view_cols ||
            d->sixel_view_rows != view_rows) {
            con_add(&out, &n, &cap, "\033[2J\033[H",
                    (int)strlen("\033[2J\033[H"));
        }
        /* Macro 0 is a 2:1 pixel aspect on Windows Terminal, so the image
         * is twice as tall as this bitmap and the bottom of it is clipped.
         * Macro 9 is 1:1, which keeps the grid inside the viewport. */
        len = sprintf(tmp, "\033P9;1;q\"1;1;%d;%d", pix_w, pix_h);
        if (con_add(&out, &n, &cap, tmp, len)) {
            con_add(&out, &n, &cap, "#0;2;0;0;0", 10);
            for (i = 0; i < 8; i++) {
                len = sprintf(tmp, "#%d;2;%d;%d;%d", i + 1,
                              (int)GetRValue(con_palette[i]) * 100 / 255,
                              (int)GetGValue(con_palette[i]) * 100 / 255,
                              (int)GetBValue(con_palette[i]) * 100 / 255);
                if (!con_add(&out, &n, &cap, tmp, len)) {
                    break;
                }
            }
            px = (DWORD*)bits;
            for (band_i = 0; band_i < pix_h; band_i += 6) {
                mark = -1;
                for (color = 0; color < 8; color++) {
                    used = 0;
                    for (x = 0; x < pix_w; x++) {
                        int bits6 = 0;
                        int b;
                        for (b = 0; b < 6; b++) {
                            int yy = band_i + b;
                            int src = pix_h - 1 - yy;
                            if (yy < pix_h &&
                                con_nearest(px[src * pix_w + x]) == color) {
                                bits6 |= 1 << b;
                            }
                        }
                        band[x] = (char)(bits6 + 63);
                        if (bits6 != 0) {
                            used = x + 1;
                        }
                    }
                    if (used == 0) {
                        continue;
                    }
                    if (mark >= 0) {
                        out[mark] = '$';
                    }
                    len = sprintf(tmp, "#%d", color + 1);
                    if (!con_add(&out, &n, &cap, tmp, len)) {
                        used = 0;
                        break;
                    }
                    x = 0;
                    while (x < used) {
                        run = 1;
                        while (x + run < used && band[x + run] == band[x]) {
                            run++;
                        }
                        if (!con_add_run(&out, &n, &cap, band[x], run)) {
                            break;
                        }
                        x += run;
                    }
                    mark = n;
                    if (!con_add(&out, &n, &cap, "-", 1)) {
                        break;
                    }
                }
                if (mark < 0) {
                    con_add(&out, &n, &cap, "-", 1);
                }
            }
            if (con_add(&out, &n, &cap, "\033\\",
                        (int)strlen("\033\\"))) {
                ok = con_write_raw(d->out, out, n);
            }
        }
    }
    if (ok) {
        d->view_cols = view_cols;
        d->view_rows = view_rows;
        d->sixel_view_cols = view_cols;
        d->sixel_view_rows = view_rows;
    }
    free(band);
    free(out);
    if (old_pen != NULL) {
        SelectObject(dc, old_pen);
    }
    for (i = 0; i < 8; i++) {
        if (pens[i] != NULL) {
            DeleteObject(pens[i]);
        }
    }
    SelectObject(dc, old_font);
    SelectObject(dc, old_bm);
    DeleteObject(font);
    DeleteObject(dib);
    DeleteDC(dc);
    return ok;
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
    d->sixel = con_use_sixel();
    if (d->sixel) {
        DWORD om = d->out_mode | ENABLE_PROCESSED_OUTPUT |
                   ENABLE_VIRTUAL_TERMINAL_PROCESSING;
        /* ?80h clamps a full-screen sixel to the page instead of scrolling it. */
        const char* enter = "\033[?1049h\033[?80h\033[?25l\033[2J\033[H";
        SetConsoleMode(d->out, om);
        con_write_raw(d->out, enter, (int)strlen(enter));
    }
    else {
        con_fit(d->out, 80, 25);
    }
}

static void con_restore(struct _Tn5250TerminalPrivate* d) {
    SMALL_RECT win;
    if (d == NULL || !d->active) {
        return;
    }
    if (InterlockedExchange(&d->restored, 1) != 0) {
        return;
    }
    if (d->sixel) {
        const char* leave = "\033[?25h\033[?1049l";
        con_write_raw(d->out, leave, (int)strlen(leave));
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

static void con_terminal_update(Tn5250Terminal* This, Tn5250Display* display) {
    struct _Tn5250TerminalPrivate* d = This->data;
    int rows, cols, y, x, need;
    unsigned char attr = 0x20;
    CHAR_INFO* cells;
    COORD size;
    COORD origin;
    SMALL_RECT rect;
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
        if (!d->sixel) {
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
                        if ((flags & CON_UNDERLINE) != 0 && d->underscores &&
                            w == L' ') {
                            w = L'_';
                            flags &= ~CON_UNDERLINE;
                        }
                    }
                }
            }
            con_put_cell(&cells[y * cols + x], w,
                         con_cell_attr(color, flags, ruler));
        }
    }

    size.X = (SHORT)cols;
    size.Y = (SHORT)rows;
    origin.X = 0;
    origin.Y = 0;
    rect.Left = 0;
    rect.Top = 0;
    rect.Right = (SHORT)(cols - 1);
    rect.Bottom = (SHORT)(rows - 1);
    if (!d->sixel) {
        WriteConsoleOutputW(d->out, cells, size, origin, &rect);
    }
    con_terminal_update_indicators(This, display);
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
    COORD size;
    COORD origin;
    SMALL_RECT rect;
    COORD cursor;
    WORD attr = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE |
                FOREGROUND_INTENSITY | BACKGROUND_BLUE;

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
    if (d->sixel) {
        con_sixel_emit(d, d->cells, cols, row + 1, cursor.X, cursor.Y);
        return;
    }

    size.X = (SHORT)cols;
    size.Y = 1;
    origin.X = 0;
    origin.Y = 0;
    rect.Left = 0;
    rect.Top = (SHORT)row;
    rect.Right = (SHORT)(cols - 1);
    rect.Bottom = (SHORT)row;
    WriteConsoleOutputW(d->out, cells, size, origin, &rect);
    SetConsoleCursorPosition(d->out, cursor);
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
        wr = WaitForMultipleObjects(nwait, wait, FALSE, INFINITE);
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
