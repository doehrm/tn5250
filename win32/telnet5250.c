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

#include "tn5250-private.h"

Tn5250Terminal* tn5250_console_terminal_new(void);

static Tn5250Session* sess = NULL;
static Tn5250Stream* stream = NULL;
static Tn5250Terminal* term = NULL;
static Tn5250Display* display = NULL;
static Tn5250Config* config = NULL;
static Tn5250Macro* macro = NULL;

static const struct valid_term {
    const char* const name;
    const char* const descr;
} valid_terms[] = {
    { "IBM-3477-FC", "27x132 color"      },
    { "IBM-3477-FG", "27x132 monochrome" },
    { "IBM-3180-2",  "27x132 monochrome" },
    { "IBM-3179-2",  "24x80 color"       },
    { "IBM-3196-A1", "24x80 monochrome"  },
    { "IBM-5292-2",  "24x80 color"       },
    { "IBM-5291-1",  "24x80 monochrome"  },
    { "IBM-5251-11", "24x80 monochrome"  },
    { NULL,          NULL                }
};

static void syntax(void);

int main(int argc, char* argv[]) {
    WSADATA wsa;
    int rc = 0;
#ifndef NDEBUG
    const char* tracefile;
#endif

    setlocale(LC_ALL, "");
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0 || LOBYTE(wsa.wVersion) < 2) {
        fprintf(stderr, "telnet5250: WinSock 2.2 is required.\n");
        return 1;
    }

    config = tn5250_config_new();
    if (tn5250_config_load_default(config) == -1) {
        tn5250_config_unref(config);
        WSACleanup();
        return 1;
    }
    if (tn5250_config_parse_argv(config, argc, argv) == -1) {
        tn5250_config_unref(config);
        syntax();
    }

    if (tn5250_config_get(config, "help")) {
        syntax();
    }
    else if (tn5250_config_get(config, "version")) {
        printf("telnet5250 %s\n", VERSION);
        tn5250_config_unref(config);
        WSACleanup();
        return 0;
    }
    else if (!tn5250_config_get(config, "host")) {
        syntax();
    }

#ifndef NDEBUG
    tracefile = tn5250_config_get(config, "trace");
    if (tracefile != NULL) {
        tn5250_log_open(tracefile);
    }
#endif

    stream = tn5250_stream_open(tn5250_config_get(config, "host"), config);
    if (stream == NULL) {
        goto bomb_out;
    }

    display = tn5250_display_new();
    if (tn5250_display_config(display, config) == -1) {
        goto bomb_out;
    }

    term = tn5250_console_terminal_new();
    if (term == NULL) {
        goto bomb_out;
    }
    if (tn5250_terminal_config(term, config) == -1) {
        goto bomb_out;
    }

#ifndef NDEBUG
    {
        const char* remotehost = tn5250_config_get(config, "host");
        if (strlen(remotehost) >= 6 && !memcmp(remotehost, "debug:", 6)) {
            Tn5250Terminal* dbgterm = tn5250_debug_terminal_new(term, stream);
            if (dbgterm == NULL) {
                tn5250_terminal_destroy(term);
                term = NULL;
                goto bomb_out;
            }
            term = dbgterm;
            if (tn5250_terminal_config(term, config) == -1) {
                goto bomb_out;
            }
        }
    }
#endif

    tn5250_terminal_init(term);
    tn5250_display_set_terminal(display, term);

    sess = tn5250_session_new();
    tn5250_display_set_session(display, sess);
    term->conn_fd = tn5250_stream_socket_handle(stream);
    tn5250_session_set_stream(sess, stream);
    if (tn5250_session_config(sess, config) == -1) {
        goto bomb_out;
    }

    macro = tn5250_macro_init();
    tn5250_macro_attach(display, macro);
    tn5250_session_main_loop(sess);

bomb_out:
    if (tn5250_has_error()) {
        fprintf(stderr, "Could not start session: %s\n", tn5250_strerror());
        rc = 1;
    }
    if (macro != NULL) {
        tn5250_macro_exit(macro);
    }
    if (term != NULL) {
        tn5250_terminal_term(term);
    }
    if (sess != NULL) {
        tn5250_session_destroy(sess);
    }
    else if (stream != NULL) {
        tn5250_stream_destroy(stream);
    }
    if (display != NULL) {
        tn5250_display_destroy(display);
    }
    if (config != NULL) {
        tn5250_config_unref(config);
    }
#ifndef NDEBUG
    tn5250_log_close();
#endif
    WSACleanup();
    return rc;
}

static void syntax(void) {
    const struct valid_term* p;
    Tn5250CharMap* m;
    int i = 0;

    printf("telnet5250 - 5250 terminal for the Windows console\n"
           "Syntax:\n"
           "  telnet5250 [options] HOST[:PORT]\n"
           "  telnet5250 ssl:HOST[:PORT]\n"
           "\n"
           "Options:\n"
           "  map=NAME                Character map (default is '37'):");
    m = tn5250_transmaps;
    while (m->name != NULL) {
        if (i % 5 == 0) {
            printf("\n                            ");
        }
        printf("%s, ", m->name);
        m++;
        i++;
    }
    printf("\n"
           "  env.DEVNAME=NAME        Use NAME as the session device name\n"
           "  env.TERM=TYPE           Emulate an IBM terminal type");
    p = valid_terms;
    while (p->name != NULL) {
        printf("\n                            %s (%s)", p->name, p->descr);
        p++;
    }
    printf("\n"
           "  +/-ssl_verify_server    Verify the server certificate\n"
           "  ssl_ca_file=FILE        Trust only the PEM CAs in FILE\n"
           "  ssl_cert_file=FILE      Client certificate, unencrypted PEM "
           "or PFX/P12\n"
           "  ssl_pem_pass=PHRASE     Password for a PFX/P12 client "
           "certificate\n"
           "  ssl_check_exp[=SECS]    Fail if the certificate expires within "
           "SECS\n"
           "  +/-ruler                Draw a ruler through the cursor\n"
           "  +/-underscores          Show underscores in underlined blanks\n"
           "  +/-version              Show the version and exit\n"
           "  +/-help                 Show this help and exit\n"
#ifndef NDEBUG
           "  trace=FILE              Log the session to FILE\n"
#endif
           "\n"
           "Keys:\n"
           "  F1-F12, Shift+F1-F12    Function keys F1-F24\n"
           "  Enter                   Enter\n"
           "  Keypad Enter, Right Ctrl, Ctrl+K\n"
           "                          Field Exit\n"
           "  Left Ctrl               Error Reset\n"
           "  Esc                     Attention\n"
           "  Page Up / Page Down     Roll down / Roll up\n"
           "  + / -                   Field+ / Field-\n"
           "  Ctrl+S, then F1-F4      Record a macro\n"
           "  Ctrl+W, then F1-F4      Run a macro\n"
           "  Drag                    Select text\n"
           "  Ctrl+C, right click     Copy the selection, or the whole screen\n"
           "  Ctrl+V, Shift+Insert    Paste\n"
           "  Click                   Move the cursor\n"
           "  Ctrl+Q                  Quit\n"
           "\n");
    exit(255);
}
