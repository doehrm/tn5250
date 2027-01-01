/* Windows config.h for the Open Watcom build.
 * The makefile copies this to the object directory as config.h.
 * Do not define HAVE_LIBSSL: TLS on Windows is Schannel. */

/* Windows 7 headers: console font APIs and exclusive certificate roots.
 * Open Watcom otherwise defaults to Windows NT 4. */
#ifndef WINVER
#define WINVER 0x0601
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x06010000
#endif

#define VERSION "0.19.0"
#define PACKAGE "tn5250"
#define PACKAGE_BUGREPORT "https://github.com/tn5250/tn5250/issues"
#define SYSCONFDIR "."

#define SOCKET_TYPE int

/* string.h has the underscore names. POSIX strncasecmp is in strings.h. */
#define strncasecmp _strnicmp
#define strcasecmp _stricmp

#define HAVE_FCNTL_H
#define HAVE_SYS_TYPES_H
