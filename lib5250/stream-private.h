/* TN5250 - An implementation of the 5250 telnet protocol.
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
#ifndef STREAM_PRIVATE_H
#define STREAM_PRIVATE_H

#include "stream.h"

#ifdef HAVE_LIBSSL
#include <openssl/ssl.h>
#endif

#ifdef _WIN32
struct _Tn5250Schannel;
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define TN5250_RBSIZE 8192
struct _Tn5250Stream {
    int (*connect)(struct _Tn5250Stream* This, const char* to);
    void (*disconnect)(struct _Tn5250Stream* This);
    int (*handle_receive)(struct _Tn5250Stream* This);
    void (*send_packet)(struct _Tn5250Stream* This, int length,
                        StreamHeader header, unsigned char* data);
    void(/*@null@*/ *destroy)(struct _Tn5250Stream /*@only@*/* This);

    struct _Tn5250Config* config;

    Tn5250Record /*@null@*/* records;
    Tn5250Record /*@dependent@*/ /*@null@*/* current_record;
    int record_count;

    Tn5250Buffer sb_buf;

    SOCKET_TYPE sockfd;
    int status;
    int state;
    long msec_wait;
    unsigned char options;

    unsigned char rcvbuf[TN5250_RBSIZE];
    int rcvbufpos;
    int rcvbuflen;

#ifdef _WIN32
    struct _Tn5250Schannel* secure;
#endif

#ifdef HAVE_LIBSSL
    SSL* ssl_handle;
    SSL_CTX* ssl_context;
    void* userdata;
#endif

#ifndef NDEBUG
    FILE* debugfile;
#endif
};

int tn5250_stream_connect_tcp(Tn5250Stream* This, const char* to,
                              const char* service_name,
                              const char* numeric_port, char* host_out,
                              int host_out_len);

#ifdef _WIN32
int tn5250_schannel_handshake(Tn5250Stream* This, const char* host);
void tn5250_schannel_shutdown(Tn5250Stream* This);
void tn5250_schannel_free(Tn5250Stream* This);
int tn5250_schannel_pending(Tn5250Stream* This);
int tn5250_schannel_send(Tn5250Stream* This, const char* buf, int len);
int tn5250_schannel_recv(Tn5250Stream* This, char* buf, int len);
const char* tn5250_schannel_last_error(void);
#endif

#ifdef __cplusplus
}
#endif

#endif
