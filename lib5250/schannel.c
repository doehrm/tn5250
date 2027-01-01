/* TN5250 - Windows TLS transport using Schannel.
 *
 * Replaces the OpenSSL stream on Windows. Certificates come from CryptoAPI:
 * PEM (unencrypted) or PFX/PKCS#12 for the client certificate, and a PEM
 * bundle of trust anchors for ssl_ca_file.
 */
#ifdef _WIN32

#include "tn5250-private.h"

#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>
#include <ncrypt.h>

#ifndef PKCS12_NO_PERSIST_KEY
#define PKCS12_NO_PERSIST_KEY 0x00008000
#endif

#ifndef CERT_NCRYPT_KEY_SPEC
#define CERT_NCRYPT_KEY_SPEC 0xFFFFFFFF
#endif

typedef struct _Tn5250Schannel {
    CredHandle cred;
    CtxtHandle ctxt;
    int cred_valid;
    int ctxt_valid;
    SecPkgContext_StreamSizes sizes;

    unsigned char* io;
    int io_len;
    int io_cap;

    unsigned char* plain;
    int plain_len;
    int plain_off;

    PCCERT_CONTEXT client_cert;
    HCERTSTORE client_store;
    HCERTSTORE ca_store;

    HCRYPTPROV capi_prov;
    char capi_container[64];
    NCRYPT_PROV_HANDLE cng_prov;
    NCRYPT_KEY_HANDLE cng_key;
    int key_caller_free;
} Tn5250Schannel;

static char schannel_err[512];

static void set_tls_error(const char* what, SECURITY_STATUS st) {
    if (st == 0) {
        snprintf(schannel_err, sizeof(schannel_err), "%s", what);
    }
    else {
        snprintf(schannel_err, sizeof(schannel_err), "%s (0x%08lx)", what,
                 (unsigned long)st);
    }
    _tn5250_set_error(TN5250_ERROR_SSL, (int)st);
    TN5250_LOG(("Schannel: %s\n", schannel_err));
}

static void set_win_error(const char* what) {
    set_tls_error(what, (SECURITY_STATUS)GetLastError());
}

const char* tn5250_schannel_last_error(void) { return schannel_err; }

static int buf_reserve(unsigned char** buf, int* cap, int need) {
    unsigned char* grown;
    int ncap;

    if (need <= *cap) {
        return 0;
    }
    ncap = (*cap > 0) ? *cap : 4096;
    while (ncap < need) {
        ncap *= 2;
    }
    grown = (unsigned char*)realloc(*buf, (size_t)ncap);
    if (grown == NULL) {
        return -1;
    }
    *buf = grown;
    *cap = ncap;
    return 0;
}

static int read_whole_file(const char* path, unsigned char** out, DWORD* out_len) {
    FILE* f;
    long len;
    unsigned char* buf;

    f = fopen(path, "rb");
    if (f == NULL) {
        set_win_error("Unable to open certificate file");
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        set_tls_error("Unable to read certificate file", 0);
        return -1;
    }
    len = ftell(f);
    if (len < 0) {
        fclose(f);
        set_tls_error("Unable to read certificate file", 0);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        set_tls_error("Unable to read certificate file", 0);
        return -1;
    }
    buf = (unsigned char*)malloc((size_t)len + 1);
    if (buf == NULL) {
        fclose(f);
        set_tls_error("Out of memory reading certificate file", 0);
        return -1;
    }
    if (len > 0 && fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        set_tls_error("Unable to read certificate file", 0);
        return -1;
    }
    buf[len] = '\0';
    fclose(f);
    *out = buf;
    *out_len = (DWORD)len;
    return 0;
}

static wchar_t* widen_utf8(const char* text) {
    int n;
    wchar_t* wide;

    if (text == NULL) {
        return NULL;
    }
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, text, -1, NULL, 0);
    }
    if (n <= 0) {
        return NULL;
    }
    wide = (wchar_t*)calloc((size_t)n, sizeof(wchar_t));
    if (wide == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, n) <=
        0) {
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide, n);
    }
    return wide;
}

static int pem_block(const char* data, const char* begin, const char** start,
                     const char** end) {
    const char* s;
    const char* e;
    size_t end_len;

    s = strstr(data, begin);
    if (s == NULL) {
        return 0;
    }
    e = strstr(s, "-----END ");
    if (e == NULL) {
        return 0;
    }
    e = strchr(e, '\n');
    if (e == NULL) {
        end_len = strlen(s);
        e = s + end_len;
    }
    else {
        e++;
    }
    *start = s;
    *end = e;
    return 1;
}

static int pem_to_der(const char* start, const char* end, unsigned char** der,
                      DWORD* der_len) {
    DWORD flags = CRYPT_STRING_BASE64HEADER;
    DWORD cb = 0;
    unsigned char* buf;

    if (!CryptStringToBinaryA(start, (DWORD)(end - start), flags, NULL, &cb,
                              NULL, NULL)) {
        return -1;
    }
    buf = (unsigned char*)malloc(cb);
    if (buf == NULL) {
        return -1;
    }
    if (!CryptStringToBinaryA(start, (DWORD)(end - start), flags, buf, &cb, NULL,
                              NULL)) {
        free(buf);
        return -1;
    }
    *der = buf;
    *der_len = cb;
    return 0;
}

static int import_pkcs1_key(Tn5250Schannel* s, const unsigned char* der,
                            DWORD der_len, PCCERT_CONTEXT cert) {
    static unsigned seq = 0;
    BYTE* blob = NULL;
    DWORD blob_len = 0;
    HCRYPTPROV prov = 0;
    CERT_KEY_CONTEXT keyctx;

    if (!CryptDecodeObjectEx(X509_ASN_ENCODING | PKCS_7_ASN_ENCODING,
                             PKCS_RSA_PRIVATE_KEY, der, der_len,
                             CRYPT_DECODE_ALLOC_FLAG, NULL, &blob, &blob_len)) {
        set_win_error("Unable to decode RSA private key");
        return -1;
    }

    snprintf(s->capi_container, sizeof(s->capi_container), "tn5250-%lu-%u",
             GetCurrentProcessId(), ++seq);
    if (!CryptAcquireContextA(&prov, s->capi_container, MS_ENHANCED_PROV_A,
                              PROV_RSA_FULL, CRYPT_NEWKEYSET)) {
        if (GetLastError() == NTE_EXISTS) {
            CryptAcquireContextA(&prov, s->capi_container, MS_ENHANCED_PROV_A,
                                 PROV_RSA_FULL, CRYPT_DELETEKEYSET);
            prov = 0;
            if (!CryptAcquireContextA(&prov, s->capi_container,
                                      MS_ENHANCED_PROV_A, PROV_RSA_FULL,
                                      CRYPT_NEWKEYSET)) {
                LocalFree(blob);
                set_win_error("Unable to create key container");
                return -1;
            }
        }
        else {
            LocalFree(blob);
            set_win_error("Unable to create key container");
            return -1;
        }
    }

    {
        HCRYPTKEY imported = 0;
        if (!CryptImportKey(prov, blob, blob_len, 0, 0, &imported)) {
            LocalFree(blob);
            CryptReleaseContext(prov, 0);
            set_win_error("Unable to import RSA private key");
            return -1;
        }
        CryptDestroyKey(imported);
    }
    LocalFree(blob);

    memset(&keyctx, 0, sizeof(keyctx));
    keyctx.cbSize = sizeof(keyctx);
    keyctx.hCryptProv = prov;
    keyctx.dwKeySpec = AT_KEYEXCHANGE;
    if (!CertSetCertificateContextProperty(cert, CERT_KEY_CONTEXT_PROP_ID, 0,
                                           &keyctx)) {
        CryptReleaseContext(prov, 0);
        set_win_error("Unable to attach private key to certificate");
        return -1;
    }
    s->capi_prov = prov;
    return 0;
}

static int import_pkcs8_key(Tn5250Schannel* s, const unsigned char* der,
                            DWORD der_len, PCCERT_CONTEXT cert) {
    SECURITY_STATUS st;
    CERT_KEY_CONTEXT keyctx;

    st = NCryptOpenStorageProvider(&s->cng_prov, MS_KEY_STORAGE_PROVIDER, 0);
    if (st != ERROR_SUCCESS) {
        set_tls_error("Unable to open key storage provider", st);
        return -1;
    }
    st = NCryptImportKey(s->cng_prov, 0, NCRYPT_PKCS8_PRIVATE_KEY_BLOB, NULL,
                         &s->cng_key, (PBYTE)der, der_len, 0);
    if (st != ERROR_SUCCESS) {
        set_tls_error("Unable to import PKCS#8 private key", st);
        return -1;
    }

    memset(&keyctx, 0, sizeof(keyctx));
    keyctx.cbSize = sizeof(keyctx);
    keyctx.hNCryptKey = s->cng_key;
    keyctx.dwKeySpec = CERT_NCRYPT_KEY_SPEC;
    if (!CertSetCertificateContextProperty(cert, CERT_KEY_CONTEXT_PROP_ID, 0,
                                           &keyctx)) {
        set_win_error("Unable to attach private key to certificate");
        return -1;
    }
    return 0;
}

static int key_is_encrypted(const char* start, const char* end) {
    const char* line_end = strchr(start, '\n');
    size_t n;

    if (line_end == NULL || line_end > end) {
        line_end = end;
    }
    n = (size_t)(line_end - start);
    if (n >= 20 && memcmp(start, "-----BEGIN ENCRYPTED", 20) == 0) {
        return 1;
    }
    if (strstr(start, "Proc-Type:") != NULL && strstr(start, "ENCRYPTED") != NULL) {
        const char* proc = strstr(start, "Proc-Type:");
        if (proc != NULL && proc < end) {
            return 1;
        }
    }
    return 0;
}

static int load_pem_client(Tn5250Schannel* s, const char* text) {
    const char* cursor = text;
    const char* start;
    const char* end;
    unsigned char* der = NULL;
    DWORD der_len = 0;
    const unsigned char* key_der = NULL;
    DWORD key_len = 0;
    int key_pkcs8 = 0;
    PCCERT_CONTEXT leaf = NULL;

    s->client_store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    if (s->client_store == NULL) {
        set_win_error("Unable to create certificate store");
        return -1;
    }

    while (pem_block(cursor, "-----BEGIN CERTIFICATE-----", &start, &end)) {
        PCCERT_CONTEXT added = NULL;
        if (pem_to_der(start, end, &der, &der_len) != 0) {
            set_win_error("Unable to decode certificate");
            return -1;
        }
        if (!CertAddEncodedCertificateToStore(
                s->client_store, X509_ASN_ENCODING, der, der_len,
                CERT_STORE_ADD_ALWAYS, leaf == NULL ? &added : NULL)) {
            free(der);
            set_win_error("Unable to store certificate");
            return -1;
        }
        free(der);
        der = NULL;
        if (leaf == NULL) {
            leaf = added;
        }
        cursor = end;
    }

    if (leaf == NULL) {
        set_tls_error("Client certificate file has no certificate", 0);
        return -1;
    }
    s->client_cert = leaf;

    cursor = text;
    if (pem_block(cursor, "-----BEGIN ENCRYPTED PRIVATE KEY-----", &start,
                  &end)) {
        set_tls_error(
            "Encrypted PEM keys are not supported. Use a .pfx file or an "
            "unencrypted PEM key",
            0);
        return -1;
    }
    if (pem_block(cursor, "-----BEGIN PRIVATE KEY-----", &start, &end) ||
        pem_block(cursor, "-----BEGIN RSA PRIVATE KEY-----", &start, &end)) {
        if (key_is_encrypted(start, end)) {
            set_tls_error(
                "Encrypted PEM keys are not supported. Use a .pfx file or an "
                "unencrypted PEM key",
                0);
            return -1;
        }
        key_pkcs8 = (strncmp(start, "-----BEGIN PRIVATE KEY-----", 27) == 0);
        if (pem_to_der(start, end, &der, &der_len) != 0) {
            set_win_error("Unable to decode private key");
            return -1;
        }
        key_der = der;
        key_len = der_len;
    }

    if (key_der == NULL) {
        set_tls_error("Client certificate file has no private key", 0);
        return -1;
    }

    if (key_pkcs8) {
        if (import_pkcs8_key(s, key_der, key_len, leaf) != 0) {
            free(der);
            return -1;
        }
    }
    else if (import_pkcs1_key(s, key_der, key_len, leaf) != 0) {
        free(der);
        return -1;
    }
    free(der);
    return 0;
}

static int load_pfx_client(Tn5250Schannel* s, const unsigned char* bytes,
                           DWORD len, const char* password) {
    CRYPT_DATA_BLOB blob;
    wchar_t* wide_pass;
    PCCERT_CONTEXT cert = NULL;
    HCRYPTPROV_OR_NCRYPT_KEY_HANDLE key = 0;
    DWORD keyspec = 0;
    BOOL caller_free = FALSE;

    blob.cbData = len;
    blob.pbData = (BYTE*)bytes;
    wide_pass = (password != NULL) ? widen_utf8(password) : NULL;
    s->client_store = PFXImportCertStore(
        &blob, wide_pass != NULL ? wide_pass : L"",
        PKCS12_NO_PERSIST_KEY | CRYPT_EXPORTABLE);
    free(wide_pass);
    if (s->client_store == NULL && password == NULL) {
        s->client_store =
            PFXImportCertStore(&blob, NULL, PKCS12_NO_PERSIST_KEY);
    }
    if (s->client_store == NULL) {
        set_win_error("Unable to import PFX certificate");
        return -1;
    }

    while ((cert = CertEnumCertificatesInStore(s->client_store, cert)) !=
           NULL) {
        /* Open Watcom's prototype is missing the pointer on argument 4.
         * crypt32 still expects HCRYPTPROV_OR_NCRYPT_KEY_HANDLE *. */
        if (CryptAcquireCertificatePrivateKey(
                cert,
                CRYPT_ACQUIRE_CACHE_FLAG | CRYPT_ACQUIRE_SILENT_FLAG |
                    CRYPT_ACQUIRE_ALLOW_NCRYPT_KEY_FLAG,
                NULL, &key, &keyspec, &caller_free)) {
            s->client_cert = CertDuplicateCertificateContext(cert);
            s->key_caller_free = caller_free ? 1 : 0;
            if (keyspec == CERT_NCRYPT_KEY_SPEC) {
                s->cng_key = (NCRYPT_KEY_HANDLE)key;
            }
            else {
                s->capi_prov = (HCRYPTPROV)key;
            }
            CertFreeCertificateContext(cert);
            return 0;
        }
    }

    set_tls_error("PFX file has no certificate with a private key", 0);
    return -1;
}

static int ends_with_ci(const char* path, const char* suffix) {
    size_t n = strlen(path);
    size_t m = strlen(suffix);
    size_t i;
    if (n < m) {
        return 0;
    }
    for (i = 0; i < m; i++) {
        char a = path[n - m + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') {
            a = (char)(a - 'A' + 'a');
        }
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

static int load_client_cert(Tn5250Schannel* s, Tn5250Config* config) {
    const char* path;
    const char* pass;
    unsigned char* bytes = NULL;
    DWORD len = 0;
    int rc;

    path = tn5250_config_get(config, "ssl_cert_file");
    if (path == NULL) {
        return 0;
    }
    pass = tn5250_config_get(config, "ssl_pem_pass");
    if (read_whole_file(path, &bytes, &len) != 0) {
        return -1;
    }

    if (ends_with_ci(path, ".pfx") || ends_with_ci(path, ".p12") ||
        (len > 0 && bytes[0] != '-')) {
        rc = load_pfx_client(s, bytes, len, pass);
    }
    else {
        rc = load_pem_client(s, (const char*)bytes);
    }
    free(bytes);
    return rc;
}

static int load_ca_certs(Tn5250Schannel* s, const char* path) {
    unsigned char* bytes = NULL;
    DWORD len = 0;
    const char* cursor;
    const char* start;
    const char* end;
    int count = 0;

    if (read_whole_file(path, &bytes, &len) != 0) {
        return -1;
    }
    s->ca_store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    if (s->ca_store == NULL) {
        free(bytes);
        set_win_error("Unable to create CA certificate store");
        return -1;
    }
    cursor = (const char*)bytes;
    while (pem_block(cursor, "-----BEGIN CERTIFICATE-----", &start, &end)) {
        unsigned char* der = NULL;
        DWORD der_len = 0;
        if (pem_to_der(start, end, &der, &der_len) != 0 ||
            !CertAddEncodedCertificateToStore(s->ca_store, X509_ASN_ENCODING,
                                              der, der_len,
                                              CERT_STORE_ADD_ALWAYS, NULL)) {
            free(der);
            free(bytes);
            set_win_error("Unable to load CA certificate");
            return -1;
        }
        free(der);
        count++;
        cursor = end;
    }
    free(bytes);
    if (count == 0) {
        set_tls_error("CA file has no certificates", 0);
        return -1;
    }
    return 0;
}

static int cert_expires_before(PCCERT_CONTEXT cert, int extra_seconds) {
    FILETIME now;
    ULARGE_INTEGER when;
    FILETIME deadline;

    GetSystemTimeAsFileTime(&now);
    when.LowPart = now.dwLowDateTime;
    when.HighPart = now.dwHighDateTime;
    if (extra_seconds > 0) {
        when.QuadPart += (ULONGLONG)extra_seconds * 10000000ULL;
    }
    deadline.dwLowDateTime = when.LowPart;
    deadline.dwHighDateTime = when.HighPart;
    return CompareFileTime(&cert->pCertInfo->NotAfter, &deadline) < 0;
}

static int send_all(SOCKET sock, const char* data, int len) {
    while (len > 0) {
        int sent = send(sock, data, len, 0);
        if (sent == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
                fd_set writefds;
                FD_ZERO(&writefds);
                FD_SET(sock, &writefds);
                if (select(0, NULL, &writefds, NULL, NULL) == SOCKET_ERROR) {
                    return -1;
                }
                continue;
            }
            return -1;
        }
        if (sent == 0) {
            return -1;
        }
        data += sent;
        len -= sent;
    }
    return 0;
}

static int recv_more(SOCKET sock, unsigned char** buf, int* len, int* cap) {
    int got;
    if (buf_reserve(buf, cap, *len + 4096) != 0) {
        return -1;
    }
    got = recv(sock, (char*)(*buf + *len), *cap - *len, 0);
    if (got <= 0) {
        return -1;
    }
    *len += got;
    return 0;
}

static int drive_handshake(Tn5250Schannel* s, SOCKET sock, const char* target,
                           const unsigned char* initial, int initial_len) {
    DWORD req = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |
                ISC_REQ_STREAM;
    unsigned char* inbuf = NULL;
    int inlen = 0;
    int incap = 0;
    int spins = 0;
    int cred_retry = 0;
    int have_ctxt = s->ctxt_valid;

    if (s->client_cert != NULL) {
        req |= ISC_REQ_USE_SUPPLIED_CREDS;
    }
    if (initial_len > 0) {
        if (buf_reserve(&inbuf, &incap, initial_len) != 0) {
            set_tls_error("Out of memory during TLS handshake", 0);
            return -1;
        }
        memcpy(inbuf, initial, (size_t)initial_len);
        inlen = initial_len;
    }

    while (spins++ < 64) {
        SecBuffer inbufs[2];
        SecBuffer outbuf;
        SecBufferDesc indesc;
        SecBufferDesc outdesc;
        DWORD outflags = 0;
        SECURITY_STATUS st;
        int first = !have_ctxt;

        inbufs[0].BufferType = SECBUFFER_TOKEN;
        inbufs[0].pvBuffer = inbuf;
        inbufs[0].cbBuffer = (unsigned long)inlen;
        inbufs[1].BufferType = SECBUFFER_EMPTY;
        inbufs[1].pvBuffer = NULL;
        inbufs[1].cbBuffer = 0;

        indesc.ulVersion = SECBUFFER_VERSION;
        indesc.cBuffers = 2;
        indesc.pBuffers = inbufs;

        outbuf.BufferType = SECBUFFER_TOKEN;
        outbuf.pvBuffer = NULL;
        outbuf.cbBuffer = 0;
        outdesc.ulVersion = SECBUFFER_VERSION;
        outdesc.cBuffers = 1;
        outdesc.pBuffers = &outbuf;

        st = InitializeSecurityContextA(
            &s->cred, first ? NULL : &s->ctxt,
            first ? (SEC_CHAR*)target : NULL, req, 0, 0,
            (first && inlen == 0) ? NULL : &indesc, 0,
            first ? &s->ctxt : NULL, &outdesc, &outflags, NULL);

        if (st == SEC_E_OK || st == SEC_I_CONTINUE_NEEDED ||
            st == SEC_E_INCOMPLETE_MESSAGE ||
            st == SEC_I_INCOMPLETE_CREDENTIALS) {
            if (first) {
                s->ctxt_valid = 1;
                have_ctxt = 1;
            }
        }

        if (outbuf.pvBuffer != NULL) {
            int send_rc = 0;
            if (outbuf.cbBuffer > 0) {
                send_rc = send_all(sock, (char*)outbuf.pvBuffer,
                                   (int)outbuf.cbBuffer);
            }
            FreeContextBuffer(outbuf.pvBuffer);
            if (send_rc != 0) {
                set_tls_error("Unable to send TLS handshake",
                              (SECURITY_STATUS)WSAGetLastError());
                free(inbuf);
                return -1;
            }
        }

        if (st == SEC_E_OK) {
            if (inbufs[1].BufferType == SECBUFFER_EXTRA &&
                inbufs[1].cbBuffer > 0) {
                int extra = (int)inbufs[1].cbBuffer;
                if (buf_reserve(&s->io, &s->io_cap, extra) != 0) {
                    free(inbuf);
                    set_tls_error("Out of memory during TLS handshake", 0);
                    return -1;
                }
                memmove(s->io, inbuf + (inlen - extra), (size_t)extra);
                s->io_len = extra;
            }
            free(inbuf);
            return 0;
        }

        if (st == SEC_E_INCOMPLETE_MESSAGE) {
            if (recv_more(sock, &inbuf, &inlen, &incap) != 0) {
                free(inbuf);
                set_tls_error("TLS handshake failed while reading",
                              (SECURITY_STATUS)WSAGetLastError());
                return -1;
            }
            continue;
        }

        if (st == SEC_I_INCOMPLETE_CREDENTIALS) {
            if (cred_retry++) {
                free(inbuf);
                set_tls_error("Server requested a client certificate", st);
                return -1;
            }
            continue;
        }

        if (st == SEC_I_CONTINUE_NEEDED) {
            if (inbufs[1].BufferType == SECBUFFER_EXTRA &&
                inbufs[1].cbBuffer > 0) {
                int extra = (int)inbufs[1].cbBuffer;
                memmove(inbuf, inbuf + (inlen - extra), (size_t)extra);
                inlen = extra;
            }
            else {
                inlen = 0;
            }
            if (inlen == 0 &&
                recv_more(sock, &inbuf, &inlen, &incap) != 0) {
                free(inbuf);
                set_tls_error("TLS handshake failed while reading",
                              (SECURITY_STATUS)WSAGetLastError());
                return -1;
            }
            continue;
        }

        free(inbuf);
        set_tls_error("TLS handshake failed", st);
        return -1;
    }

    free(inbuf);
    set_tls_error("TLS handshake did not finish", 0);
    return -1;
}

static int verify_server_cert(Tn5250Schannel* s, Tn5250Stream* This,
                              const char* host) {
    PCCERT_CONTEXT remote = NULL;
    SECURITY_STATUS st;
    CERT_CHAIN_PARA chain_para;
    CERT_CHAIN_POLICY_PARA policy_para;
    CERT_CHAIN_POLICY_STATUS policy_status;
    HTTPSPolicyCallbackData https;
    PCCERT_CHAIN_CONTEXT chain = NULL;
    HCERTCHAINENGINE engine = NULL;
    int required = 0;
    int extra = 0;
    char issuer[512];
    (void)host;

    st = QueryContextAttributesA(&s->ctxt, SECPKG_ATTR_REMOTE_CERT_CONTEXT,
                                 &remote);
    if (st != SEC_E_OK || remote == NULL) {
        set_tls_error("Server did not present a certificate", st);
        _tn5250_set_error(TN5250_ERROR_INTERNAL,
                          TN5250_INTERNALERROR_INVALIDCERT);
        return -1;
    }

    issuer[0] = '\0';
    CertNameToStrA(X509_ASN_ENCODING, &remote->pCertInfo->Issuer,
                   CERT_X500_NAME_STR, issuer, sizeof(issuer));
    TN5250_LOG(("SSL Certificate issued by: %s\n", issuer));

    if (This->config != NULL &&
        tn5250_config_get_bool(This->config, "ssl_verify_server")) {
        required = 1;
    }

    memset(&chain_para, 0, sizeof(chain_para));
    chain_para.cbSize = sizeof(chain_para);

    if (s->ca_store != NULL) {
        CERT_CHAIN_ENGINE_CONFIG cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.cbSize = sizeof(cfg);
        cfg.hExclusiveRoot = s->ca_store;
        if (!CertCreateCertificateChainEngine(&cfg, &engine)) {
            CertFreeCertificateContext(remote);
            set_win_error("Unable to create certificate chain engine");
            return -1;
        }
    }

    if (!CertGetCertificateChain(engine, remote, NULL, s->ca_store, &chain_para,
                                 0, NULL, &chain)) {
        if (engine != NULL) {
            CertFreeCertificateChainEngine(engine);
        }
        CertFreeCertificateContext(remote);
        set_win_error("Unable to build server certificate chain");
        if (required) {
            return -1;
        }
        TN5250_LOG(("SSL certificate chain build failed; continuing\n"));
        return 0;
    }

    memset(&https, 0, sizeof(https));
    https.cbSize = sizeof(https);
    https.dwAuthType = AUTHTYPE_SERVER;
    /* IBM i certificates are often issued to a name other than the host
     * the user typed. The OpenSSL build does not pin the hostname either. */
    https.pwszServerName = NULL;

    memset(&policy_para, 0, sizeof(policy_para));
    policy_para.cbSize = sizeof(policy_para);
    policy_para.pvExtraPolicyPara = &https;
    memset(&policy_status, 0, sizeof(policy_status));
    policy_status.cbSize = sizeof(policy_status);

    if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain,
                                          &policy_para, &policy_status)) {
        policy_status.dwError = GetLastError();
    }

    if (policy_status.dwError == 0) {
        TN5250_LOG(("SSL Certificate successfully verified!\n"));
    }
    else {
        TN5250_LOG(("SSL Certificate verification failed, reason: 0x%08lx\n",
                    (unsigned long)policy_status.dwError));
        if (required) {
            set_tls_error("Server certificate verification failed",
                          (SECURITY_STATUS)policy_status.dwError);
            _tn5250_set_error(TN5250_ERROR_INTERNAL,
                              TN5250_INTERNALERROR_INVALIDCERT);
            CertFreeCertificateChain(chain);
            if (engine != NULL) {
                CertFreeCertificateChainEngine(engine);
            }
            CertFreeCertificateContext(remote);
            return -1;
        }
    }

    if (This->config != NULL &&
        tn5250_config_get(This->config, "ssl_check_exp") != NULL) {
        extra = tn5250_config_get_int(This->config, "ssl_check_exp");
        if (cert_expires_before(remote, extra)) {
            set_tls_error(extra > 1 ? "Server certificate will be expired"
                                    : "Server certificate has expired",
                          0);
            CertFreeCertificateChain(chain);
            if (engine != NULL) {
                CertFreeCertificateChainEngine(engine);
            }
            CertFreeCertificateContext(remote);
            return -1;
        }
    }

    CertFreeCertificateChain(chain);
    if (engine != NULL) {
        CertFreeCertificateChainEngine(engine);
    }
    CertFreeCertificateContext(remote);
    return 0;
}

static void schannel_release(Tn5250Schannel* s) {
    HCRYPTPROV doomed;

    if (s == NULL) {
        return;
    }
    if (s->ctxt_valid) {
        DeleteSecurityContext(&s->ctxt);
        s->ctxt_valid = 0;
    }
    if (s->cred_valid) {
        FreeCredentialsHandle(&s->cred);
        s->cred_valid = 0;
    }
    if (s->client_cert != NULL) {
        CertFreeCertificateContext(s->client_cert);
        s->client_cert = NULL;
    }
    if (s->client_store != NULL) {
        CertCloseStore(s->client_store, 0);
        s->client_store = NULL;
    }
    if (s->ca_store != NULL) {
        CertCloseStore(s->ca_store, 0);
        s->ca_store = NULL;
    }
    if (s->cng_key != 0) {
        if (s->key_caller_free || s->cng_prov != 0) {
            NCryptFreeObject(s->cng_key);
        }
        s->cng_key = 0;
    }
    if (s->cng_prov != 0) {
        NCryptFreeObject(s->cng_prov);
        s->cng_prov = 0;
    }
    if (s->capi_prov != 0) {
        CryptReleaseContext(s->capi_prov, 0);
        s->capi_prov = 0;
        if (s->capi_container[0] != '\0') {
            doomed = 0;
            CryptAcquireContextA(&doomed, s->capi_container, MS_ENHANCED_PROV_A,
                                 PROV_RSA_FULL, CRYPT_DELETEKEYSET);
        }
    }
    free(s->io);
    free(s->plain);
    free(s);
}

int tn5250_schannel_handshake(Tn5250Stream* This, const char* host) {
    Tn5250Schannel* s;
    SCHANNEL_CRED cred;
    SECURITY_STATUS st;
    const char* ca_file;
    SecPkgContext_ConnectionInfo info;

    s = (Tn5250Schannel*)calloc(1, sizeof(Tn5250Schannel));
    if (s == NULL) {
        set_tls_error("Out of memory", 0);
        return -1;
    }
    This->secure = s;

    if (This->config != NULL) {
        if (load_client_cert(s, This->config) != 0) {
            schannel_release(s);
            This->secure = NULL;
            return -1;
        }
        if (s->client_cert != NULL &&
            tn5250_config_get(This->config, "ssl_check_exp") != NULL) {
            int extra = tn5250_config_get_int(This->config, "ssl_check_exp");
            if (cert_expires_before(s->client_cert, extra)) {
                set_tls_error(extra > 1 ? "Client certificate will be expired"
                                        : "Client certificate has expired",
                              0);
                schannel_release(s);
                This->secure = NULL;
                return -1;
            }
        }
        ca_file = tn5250_config_get(This->config, "ssl_ca_file");
        if (ca_file != NULL && load_ca_certs(s, ca_file) != 0) {
            schannel_release(s);
            This->secure = NULL;
            return -1;
        }
    }

    memset(&cred, 0, sizeof(cred));
    cred.dwVersion = SCHANNEL_CRED_VERSION;
    cred.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;
    if (s->client_cert != NULL) {
        cred.cCreds = 1;
        cred.paCred = &s->client_cert;
    }

    st = AcquireCredentialsHandleA(NULL, UNISP_NAME_A, SECPKG_CRED_OUTBOUND,
                                   NULL, &cred, NULL, NULL, &s->cred, NULL);
    if (st != SEC_E_OK) {
        set_tls_error("AcquireCredentialsHandle failed", st);
        schannel_release(s);
        This->secure = NULL;
        return -1;
    }
    s->cred_valid = 1;

    if (drive_handshake(s, (SOCKET)This->sockfd, host, NULL, 0) != 0) {
        schannel_release(s);
        This->secure = NULL;
        return -1;
    }

    st = QueryContextAttributesA(&s->ctxt, SECPKG_ATTR_STREAM_SIZES, &s->sizes);
    if (st != SEC_E_OK || s->sizes.cbMaximumMessage == 0) {
        set_tls_error("Unable to query TLS stream sizes", st);
        schannel_release(s);
        This->secure = NULL;
        return -1;
    }

    if (QueryContextAttributesA(&s->ctxt, SECPKG_ATTR_CONNECTION_INFO, &info) ==
        SEC_E_OK) {
        /* Open Watcom's schannel.h names this field dwProtocols. */
#ifdef __WATCOMC__
        TN5250_LOG(("Connected with Schannel, protocol 0x%x, cipher 0x%x, "
                    "%lu-bit key\n",
                    info.dwProtocols, info.aiCipher,
                    (unsigned long)info.dwCipherStrength));
#else
        TN5250_LOG(("Connected with Schannel, protocol 0x%x, cipher 0x%x, "
                    "%lu-bit key\n",
                    info.dwProtocol, info.aiCipher,
                    (unsigned long)info.dwCipherStrength));
#endif
    }

    if (verify_server_cert(s, This, host) != 0) {
        schannel_release(s);
        This->secure = NULL;
        return -1;
    }
    return 0;
}

void tn5250_schannel_shutdown(Tn5250Stream* This) {
    Tn5250Schannel* s = This->secure;
    DWORD shutdown = SCHANNEL_SHUTDOWN;
    SecBuffer token;
    SecBufferDesc desc;
    SecBuffer outbuf;
    SecBufferDesc outdesc;
    DWORD flags = 0;

    if (s == NULL || !s->ctxt_valid) {
        return;
    }

    token.BufferType = SECBUFFER_TOKEN;
    token.pvBuffer = &shutdown;
    token.cbBuffer = sizeof(shutdown);
    desc.ulVersion = SECBUFFER_VERSION;
    desc.cBuffers = 1;
    desc.pBuffers = &token;
    ApplyControlToken(&s->ctxt, &desc);

    outbuf.BufferType = SECBUFFER_TOKEN;
    outbuf.pvBuffer = NULL;
    outbuf.cbBuffer = 0;
    outdesc.ulVersion = SECBUFFER_VERSION;
    outdesc.cBuffers = 1;
    outdesc.pBuffers = &outbuf;
    if (InitializeSecurityContextA(&s->cred, &s->ctxt, NULL,
                                   ISC_REQ_ALLOCATE_MEMORY, 0, 0, NULL, 0, NULL,
                                   &outdesc, &flags, NULL) == SEC_E_OK &&
        outbuf.pvBuffer != NULL) {
        if (outbuf.cbBuffer > 0 && !WAS_INVAL_SOCK(This->sockfd)) {
            send_all((SOCKET)This->sockfd, (char*)outbuf.pvBuffer,
                     (int)outbuf.cbBuffer);
        }
        FreeContextBuffer(outbuf.pvBuffer);
    }
    else if (outbuf.pvBuffer != NULL) {
        FreeContextBuffer(outbuf.pvBuffer);
    }
}

void tn5250_schannel_free(Tn5250Stream* This) {
    if (This->secure == NULL) {
        return;
    }
    schannel_release(This->secure);
    This->secure = NULL;
}

int tn5250_schannel_pending(Tn5250Stream* This) {
    Tn5250Schannel* s = This->secure;
    if (s == NULL) {
        return 0;
    }
    return (s->plain_off < s->plain_len) || (s->io_len > 0);
}

int tn5250_schannel_send(Tn5250Stream* This, const char* data, int len) {
    Tn5250Schannel* s = This->secure;
    int sent = 0;

    if (s == NULL || !s->ctxt_valid) {
        set_tls_error("TLS is not connected", 0);
        return SOCKET_ERROR;
    }

    while (sent < len) {
        int chunk = len - sent;
        unsigned char* buf;
        int total;
        SecBuffer bufs[4];
        SecBufferDesc desc;
        SECURITY_STATUS st;

        if ((unsigned)chunk > s->sizes.cbMaximumMessage) {
            chunk = (int)s->sizes.cbMaximumMessage;
        }
        total = (int)(s->sizes.cbHeader + (unsigned)chunk + s->sizes.cbTrailer);
        buf = (unsigned char*)malloc((size_t)total);
        if (buf == NULL) {
            set_tls_error("Out of memory encrypting TLS data", 0);
            return SOCKET_ERROR;
        }
        memcpy(buf + s->sizes.cbHeader, data + sent, (size_t)chunk);

        bufs[0].BufferType = SECBUFFER_STREAM_HEADER;
        bufs[0].pvBuffer = buf;
        bufs[0].cbBuffer = s->sizes.cbHeader;
        bufs[1].BufferType = SECBUFFER_DATA;
        bufs[1].pvBuffer = buf + s->sizes.cbHeader;
        bufs[1].cbBuffer = (unsigned long)chunk;
        bufs[2].BufferType = SECBUFFER_STREAM_TRAILER;
        bufs[2].pvBuffer = buf + s->sizes.cbHeader + chunk;
        bufs[2].cbBuffer = s->sizes.cbTrailer;
        bufs[3].BufferType = SECBUFFER_EMPTY;
        bufs[3].pvBuffer = NULL;
        bufs[3].cbBuffer = 0;
        desc.ulVersion = SECBUFFER_VERSION;
        desc.cBuffers = 4;
        desc.pBuffers = bufs;

        st = EncryptMessage(&s->ctxt, 0, &desc, 0);
        if (st != SEC_E_OK) {
            free(buf);
            set_tls_error("EncryptMessage failed", st);
            return SOCKET_ERROR;
        }
        total = (int)(bufs[0].cbBuffer + bufs[1].cbBuffer + bufs[2].cbBuffer);
        if (send_all((SOCKET)This->sockfd, (char*)buf, total) != 0) {
            free(buf);
            set_tls_error("Unable to send TLS data",
                          (SECURITY_STATUS)WSAGetLastError());
            return SOCKET_ERROR;
        }
        free(buf);
        sent += chunk;
    }
    return sent;
}

int tn5250_schannel_recv(Tn5250Stream* This, char* out, int outlen) {
    Tn5250Schannel* s = This->secure;

    if (s == NULL || outlen <= 0) {
        return -2;
    }

    for (;;) {
        if (s->plain_off < s->plain_len) {
            int n = s->plain_len - s->plain_off;
            if (n > outlen) {
                n = outlen;
            }
            memcpy(out, s->plain + s->plain_off, (size_t)n);
            s->plain_off += n;
            if (s->plain_off >= s->plain_len) {
                s->plain_off = 0;
                s->plain_len = 0;
            }
            return n;
        }

        if (s->io_len == 0) {
            int got;
            if (buf_reserve(&s->io, &s->io_cap, 4096) != 0) {
                return -2;
            }
            got = recv((SOCKET)This->sockfd, (char*)s->io, s->io_cap, 0);
            if (got == 0) {
                return -2;
            }
            if (got < 0) {
                int err = WSAGetLastError();
                if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
                    return -1;
                }
                return -2;
            }
            s->io_len = got;
        }

        {
            SecBuffer dec[4];
            SecBufferDesc desc;
            SECURITY_STATUS st;
            unsigned char* data_ptr = NULL;
            int data_len = 0;
            unsigned char* extra_ptr = NULL;
            int extra_len = 0;
            int i;

            dec[0].BufferType = SECBUFFER_DATA;
            dec[0].pvBuffer = s->io;
            dec[0].cbBuffer = (unsigned long)s->io_len;
            for (i = 1; i < 4; i++) {
                dec[i].BufferType = SECBUFFER_EMPTY;
                dec[i].pvBuffer = NULL;
                dec[i].cbBuffer = 0;
            }
            desc.ulVersion = SECBUFFER_VERSION;
            desc.cBuffers = 4;
            desc.pBuffers = dec;

            st = DecryptMessage(&s->ctxt, &desc, 0, NULL);
            if (st == SEC_E_INCOMPLETE_MESSAGE) {
                int got;
                if (buf_reserve(&s->io, &s->io_cap, s->io_len + 4096) != 0) {
                    return -2;
                }
                got = recv((SOCKET)This->sockfd, (char*)s->io + s->io_len,
                           s->io_cap - s->io_len, 0);
                if (got == 0) {
                    return -2;
                }
                if (got < 0) {
                    int err = WSAGetLastError();
                    if (err == WSAEWOULDBLOCK || err == WSAEINTR) {
                        return -1;
                    }
                    return -2;
                }
                s->io_len += got;
                continue;
            }
            if (st == SEC_I_CONTEXT_EXPIRED) {
                return -2;
            }
            if (st == SEC_I_RENEGOTIATE) {
                set_tls_error("TLS renegotiation is not supported", st);
                return -2;
            }
            if (st != SEC_E_OK) {
                set_tls_error("DecryptMessage failed", st);
                return -2;
            }

            for (i = 0; i < 4; i++) {
                if (dec[i].BufferType == SECBUFFER_DATA && dec[i].cbBuffer > 0) {
                    data_ptr = (unsigned char*)dec[i].pvBuffer;
                    data_len = (int)dec[i].cbBuffer;
                }
                else if (dec[i].BufferType == SECBUFFER_EXTRA &&
                         dec[i].cbBuffer > 0) {
                    extra_ptr = (unsigned char*)dec[i].pvBuffer;
                    extra_len = (int)dec[i].cbBuffer;
                }
            }

            if (data_len > 0) {
                unsigned char* plain =
                    (unsigned char*)malloc((size_t)data_len);
                if (plain == NULL) {
                    return -2;
                }
                memcpy(plain, data_ptr, (size_t)data_len);
                free(s->plain);
                s->plain = plain;
                s->plain_len = data_len;
                s->plain_off = 0;
            }
            if (extra_len > 0) {
                memmove(s->io, extra_ptr, (size_t)extra_len);
                s->io_len = extra_len;
            }
            else {
                s->io_len = 0;
            }
            if (data_len == 0) {
                continue;
            }
        }
    }
}

static int schannel_stream_connect(Tn5250Stream* This, const char* to) {
    char host[256];
    u_long nonblock = 1;
    int rc;

    host[0] = '\0';
    rc = tn5250_stream_connect_tcp(This, to, "telnets", "992", host,
                                   (int)sizeof(host));
    if (rc != 0) {
        return rc;
    }
    if (tn5250_schannel_handshake(This, host) != 0) {
        if (!WAS_INVAL_SOCK(This->sockfd)) {
            TN_CLOSE(This->sockfd);
            This->sockfd = (SOCKET_TYPE)-1;
        }
        return -1;
    }
    TN_IOCTL(This->sockfd, FIONBIO, &nonblock);
    /* Same value as TN5250_STREAM_STATE_DATA in telnetstr.c. */
    This->state = 1;
    TN5250_LOG(("tn5250_schannel_connect() success.\n"));
    return 0;
}

int tn5250_ssl_stream_init(Tn5250Stream* This) {
    int rc = tn5250_telnet_stream_init(This);
    if (rc != 0) {
        return rc;
    }
    This->connect = schannel_stream_connect;
    return 0;
}

#endif /* _WIN32 */
