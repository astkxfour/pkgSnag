/* SPDX-License-Identifier: MIT
 * pkgSnag - HTTP(S) client */
#pragma once
#include <stddef.h>
#include <sys/types.h>

#include "mbedtls/ssl.h"

/* HTTP(S) client: TLS via mbedTLS, checked against the Mozilla CA bundle. */

#define IDLE_TIMEOUT_S 30

/* the receive buffer the system gave the last connection, -1 = none yet */
extern int g_rcvbuf;

/* A connection that is either plain TCP or TLS over TCP. */
typedef struct {
  int fd;
  int tls;
  mbedtls_ssl_context ssl;
} conn_t;

typedef struct {
  int tls;
  char host[256];
  char port[8];
  char path[4096];
} url_t;

/* Sets up TLS. Returns 0, or -1 (net_tls_error() says why). Plain http://
 * still works without it. */
int net_init(void);
const char *net_tls_error(void);

int parse_url(const char *url, url_t *u, char *err, size_t errsz);

int send_all(int fd, const void *buf, size_t len);
int write_all(int fd, const void *buf, size_t len);

void conn_close(conn_t *c);
int conn_send_all(conn_t *c, const char *buf, size_t len);
/* >0 bytes read, 0 = end of stream, -1 = error, -2 = timed out */
ssize_t conn_recv(conn_t *c, void *buf, size_t len);

/* Find a header's value (name is case-insensitive). Returns 0 if found. */
int get_header(const char *hdrs, const char *name, char *out, size_t outsz);

/* An open response, after redirects have been followed. */
typedef struct {
  conn_t c;
  int status;
  char url[4096];   /* final address */
  char hdr[16384];  /* response headers, and maybe some body bytes */
  int hl;           /* length of the header block in hdr */
  size_t got;       /* bytes in hdr (hl + early body bytes) */
  long long length; /* Content-Length, -1 if not given */
} http_resp_t;

/*
 * GET url, following redirects. extra_hdrs ("Name: value
" lines, may be
 * NULL) is sent to every server on the way (e.g. Range when resuming).
 * Returns 0 with r->c open (the caller reads the body with http_read and then
 * calls conn_close), or -1 with err set.
 */
int http_open(const char *url, const char *extra_hdrs, http_resp_t *r,
              char *err, size_t errsz);

/* The same, but POSTs form (url-encoded, may be "") to the first address. */
int http_post(const char *url, const char *extra_hdrs, const char *form,
              http_resp_t *r, char *err, size_t errsz);

/* Body bytes: first those already in r->hdr, then from the connection.
 * Same return values as conn_recv. */
ssize_t http_read(http_resp_t *r, void *buf, size_t len);

/* Whole body into a malloc'd, NUL-terminated buffer (at most max bytes).
 * Closes the connection. Returns 0, or -1 with err set. */
int http_read_all(http_resp_t *r, char **body, size_t *len, size_t max,
                  char *err, size_t errsz);
