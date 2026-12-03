/* SPDX-License-Identifier: MIT
 * pkgSnag - catches a download link that the console's browser was given.
 *
 * Some file sites only hand out the real link after a person solves a
 * captcha in a browser: the page sends the captcha's answer to the site and
 * gets the link back as JSON: {"link":"https:\/\/..."} (ViKiNG FiLE) or
 * {"ok":true,"url":"https://..."} (AkiraBox). The PS5's browser can't save files, so
 * after "Open in Browser" pkgSnag watches the browser's memory (read only) for
 * that reply, and downloads the link itself once the captcha is solved.
 *
 * Gofile needs no captcha: its page gets the links as soon as it loads
 * ({"link":"https://store-....gofile.io/download/web/..."}), but its file
 * servers only give the file to a request carrying the visitor's
 * accountToken cookie. So for a Gofile link pkgSnag also looks for that token
 * in the browser's memory, tries each one it finds on the file, and sends
 * the one that works with the download. Every file of a Gofile folder is
 * taken.
 *
 * Once it has the link, the browser is sent back to pkgSnag's Current Download
 * page.
 *
 * The site may hand out the same link again for the same file, so a link
 * being in memory already doesn't mean it's old. Instead each look counts
 * the copies of every link: a reply from the site adds copies, so a link
 * whose count goes up since the look before is the one just sent. Copies
 * from earlier visits only ever fade away. Everything that happens goes to
 * DATA_DIR/grab.log, which /api/grablog shows.
 *
 * The Mac build reads FS_ROOT/grab-test.bin as if it were the browser's
 * memory, so the rest can be tried there.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "dl.h"
#include "grab.h"
#include "net.h"

#define WATCH_SECS (10 * 60)
#define CHUNK (1024 * 1024)
#define OVERLAP 4096          /* longest link that can cross two reads */
#define MAX_LINK 3000
#define MAX_REGION (1024ULL * 1024 * 1024)
#define MAX_HITS 16           /* files taken from one Gofile folder */
#define MAX_TRIES 8           /* Gofile tokens tried on the file */

static struct {
  int active, stop;
  int ready;           /* the first look is done */
  unsigned gen;        /* each watch gets a number; an old thread quits */
  char page[2048];
  char status[300];
  char found[MAX_LINK];
  time_t started;
  int passes;
  double last_mb, last_secs;
} G;

/* only one watch reads at a time; a newer one makes the older one quit */
static int g_running;
static unsigned g_run_gen;
#define QUIT() (G.stop || G.gen != g_run_gen)

/* how many copies of each link one look found */
#define MAX_TRACK 48
typedef struct {
  int n;
  struct {
    char link[MAX_LINK];
    int copies;
  } c[MAX_TRACK];
} counts_t;
static counts_t g_prev; /* the look before */
static counts_t g_prev_dbg;
static int g_dbg_lines;

/* ------------------------------------------------------------------ */
/* the log                                                             */
/* ------------------------------------------------------------------ */

static FILE *g_log;
static void glog(const char *fmt, ...) {
  if (!g_log) return;
  va_list ap;
  va_start(ap, fmt);
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  fprintf(g_log, "%02d:%02d:%02d ", tm.tm_hour, tm.tm_min, tm.tm_sec);
  vfprintf(g_log, fmt, ap);
  fputc('\n', g_log);
  fflush(g_log);
  va_end(ap);
}

static void set_status(const char *s) {
  pthread_mutex_lock(&g_lock);
  snprintf(G.status, sizeof(G.status), "%s", s);
  pthread_mutex_unlock(&g_lock);
}

/* ------------------------------------------------------------------ */
/* finding {"link":"..."} in a piece of memory                         */
/* ------------------------------------------------------------------ */

static int count_of(const counts_t *t, const char *l) {
  for (int i = 0; i < t->n; i++)
    if (!strcmp(t->c[i].link, l)) return t->c[i].copies;
  return 0;
}
static void count_add(counts_t *t, const char *l) {
  for (int i = 0; i < t->n; i++)
    if (!strcmp(t->c[i].link, l)) {
      t->c[i].copies++;
      return;
    }
  if (t->n == MAX_TRACK) return;
  snprintf(t->c[t->n].link, MAX_LINK, "%s", l);
  t->c[t->n++].copies = 1;
}

/* What a site's reply with the link looks like; the link starts at "http".
 * "url" on its own is everywhere in web pages, so it only counts right
 * after "ok":true. */
static const char *const KEYS[] = {
    "\"link\":\"http",            /* ViKiNG FiLE */
    "\"ok\":true,\"url\":\"http", /* AkiraBox */
};
#define NKEYS (sizeof(KEYS) / sizeof(KEYS[0]))
/* not used to start a download, only written to the log so a site whose
 * reply looks different can be added */
static const char DEBUG_KEY[] = "\"url\":\"http";

/* wide: the text is UTF-16 (2 bytes a letter) instead of 1 byte a letter.
 * Calls found() for each complete link that ends at or after min_end (the
 * ones ending before it were counted with the chunk before). */
/* Gofile's 32-letter token: in its cookie (accountToken=...) and in the
 * account the page keeps ("token":"..."). Counted into t. */
#define ALNUM(c) (((c) >= '0' && (c) <= '9') || ((c) >= 'a' && (c) <= 'z') || \
                  ((c) >= 'A' && (c) <= 'Z'))
static const char *const TOK_KEYS[] = {"accountToken=", "\"token\":\""};
static void find_tokens(const unsigned char *b, size_t n, int wide, size_t min_end,
                        counts_t *t) {
  const size_t step = wide ? 2 : 1;
  for (size_t k = 0; k < 2; k++) {
    const char *key = TOK_KEYS[k];
    const size_t kl = strlen(key);
    for (size_t i = 0; i + (kl + 33) * step <= n; i++) {
      if (b[i] != (unsigned char)key[0]) continue;
      size_t m = 0;
      while (m < kl && b[i + m * step] == (unsigned char)key[m] &&
             (!wide || b[i + m * step + 1] == 0))
        m++;
      if (m < kl) continue;
      char tok[33];
      size_t p = i + kl * step;
      int o = 0;
      while (o < 32 && ALNUM(b[p]) && (!wide || b[p + 1] == 0)) {
        tok[o++] = (char)b[p];
        p += step;
      }
      if (o < 32 || (ALNUM(b[p]) && (!wide || b[p + 1] == 0))) continue;
      tok[32] = 0;
      if (p >= min_end) count_add(t, tok);
    }
  }
}

static void find_links(const unsigned char *b, size_t n, int wide, size_t min_end,
                       const char *key,
                       void (*found)(const char *link, void *ctx), void *ctx) {
  const size_t kl = strlen(key), step = wide ? 2 : 1;
  if (n < kl * step) return;
  for (size_t i = 0; i + kl * step <= n; i++) {
    if (b[i] != '"') continue;
    size_t k = 0;
    while (k < kl && b[i + k * step] == (unsigned char)key[k] &&
           (!wide || b[i + k * step + 1] == 0))
      k++;
    if (k < kl) continue;
    /* the link starts at "http" */
    char link[MAX_LINK];
    size_t o = 0, p = i + (kl - 4) * step;
    int done = 0;
    while (p + step <= n && o < sizeof(link) - 1) {
      unsigned c = b[p];
      if (wide && b[p + 1]) break; /* not plain text */
      if (c == '"') { done = 1; break; }
      if (c < 0x21 || c > 0x7e) break;
      if (c == '\\' && p + 2 * step <= n) {
        unsigned d = b[p + step];
        if (d == '/') { link[o++] = '/'; p += 2 * step; continue; }
        if (d == 'u' && p + 6 * step <= n) { /* & and friends */
          char hex[5];
          for (int h = 0; h < 4; h++) hex[h] = (char)b[p + (2 + h) * step];
          hex[4] = 0;
          unsigned v = (unsigned)strtoul(hex, NULL, 16);
          if (v < 0x21 || v > 0x7e) break;
          link[o++] = (char)v;
          p += 6 * step;
          continue;
        }
        break;
      }
      link[o++] = (char)c;
      p += step;
    }
    if (!done || o < 12) continue;
    link[o] = 0;
    if (p >= min_end) found(link, ctx);
    i = p;
  }
}

/* ------------------------------------------------------------------ */
/* reading the browser's memory                                        */
/* ------------------------------------------------------------------ */

typedef struct {
  counts_t now; /* this look */
  counts_t dbg; /* other "url" links, for the log */
  counts_t tok; /* Gofile tokens, when want_tok */
  int want_tok;
} pass_t;

static void on_link(const char *link, void *ctx) {
  pass_t *ps = ctx;
  count_add(&ps->now, link);
}
static void on_dbg(const char *link, void *ctx) {
  pass_t *ps = ctx;
  count_add(&ps->dbg, link);
}
static void find_all(const unsigned char *b, size_t n, size_t min_end, pass_t *ps) {
  for (int wide = 0; wide < 2; wide++) {
    for (size_t k = 0; k < NKEYS; k++)
      find_links(b, n, wide, min_end, KEYS[k], on_link, ps);
    find_links(b, n, wide, min_end, DEBUG_KEY, on_dbg, ps);
    if (ps->want_tok) find_tokens(b, n, wide, min_end, &ps->tok);
  }
}

/* scans len bytes from read_fn in chunks, keeping an overlap so a link that
 * crosses two chunks is still seen */
typedef int (*read_fn)(void *src, uint64_t addr, void *buf, size_t len);

static unsigned char *g_buf;
static double scan_range(read_fn rd, void *src, uint64_t start, uint64_t end,
                         pass_t *ps) {
  double bytes = 0;
  size_t carry = 0;
  for (uint64_t a = start; a < end;) {
    if (QUIT()) break;
    size_t want = (size_t)((end - a) < CHUNK ? (end - a) : CHUNK);
    if (rd(src, a, g_buf + carry, want) != 0) {
      /* part of this chunk isn't readable: try it a page at a time */
      if (want > 16384) {
        for (uint64_t pa = a; pa < a + want; pa += 16384) {
          size_t pl = 16384;
          if (rd(src, pa, g_buf, pl) == 0) {
            find_all(g_buf, pl, 0, ps);
            bytes += pl;
          }
        }
      }
      carry = 0;
      a += want;
      continue;
    }
    size_t n = carry + want;
    find_all(g_buf, n, carry, ps);
    bytes += want;
    carry = n < OVERLAP ? n : OVERLAP;
    memmove(g_buf, g_buf + n - carry, carry);
    a += want;
  }
  return bytes;
}

#ifdef PS5
#include <sys/types.h>
#include <sys/proc.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <ps5/kernel.h>
#include <ps5/mdbg.h>

static int g_use_mdbg = -1; /* -1 not decided yet */

static int rd_proc(void *src, uint64_t addr, void *buf, size_t len) {
  pid_t pid = (pid_t)(intptr_t)src;
  if (g_use_mdbg != 0) {
    if (mdbg_copyout(pid, (intptr_t)addr, buf, len) == 0) {
      if (g_use_mdbg < 0) {
        g_use_mdbg = 1;
        glog("reading with mdbg");
      }
      return 0;
    }
    if (g_use_mdbg == 1) return -1;
  }
  int r = kernel_proc_copyout(pid, (intptr_t)addr, buf, len);
  if (r == 0 && g_use_mdbg < 0) {
    g_use_mdbg = 0;
    glog("reading with kernel_proc_copyout (mdbg didn't work)");
  }
  return r;
}

/* the browser's page and network processes (SceNKWebProcess,
 * SceNKNetworkProcess) */
static int wanted_proc(const char *comm) {
  return !strncmp(comm, "SceNKWeb", 8) || !strncmp(comm, "SceNKNetwork", 12);
}

/* one look through every browser process. Returns MB read, or -1 */
static double scan_pass(pass_t *ps, int verbose) {
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t sz = 0;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0) != 0) {
    glog("can't list processes: %s", strerror(errno));
    return -1;
  }
  sz += 16 * sizeof(struct kinfo_proc);
  char *pl = malloc(sz);
  if (!pl || sysctl(mib, 4, pl, &sz, NULL, 0) != 0) {
    glog("can't list processes: %s", strerror(errno));
    free(pl);
    return -1;
  }
  double total = 0;
  int nproc = 0;
  for (char *p = pl; p < pl + sz;) {
    struct kinfo_proc *ki = (struct kinfo_proc *)p;
    if (ki->ki_structsize <= 0) break;
    p += ki->ki_structsize;
    if (ki->ki_pid == getpid() || !wanted_proc(ki->ki_comm)) continue;
    nproc++;

    int vm[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, ki->ki_pid};
    size_t vsz = 0;
    if (sysctl(vm, 4, NULL, &vsz, NULL, 0) != 0) {
      glog("can't see the memory map of %s (%d): %s", ki->ki_comm, ki->ki_pid,
           strerror(errno));
      continue;
    }
    vsz = vsz * 5 / 4 + 4096;
    char *vb = malloc(vsz);
    if (!vb || sysctl(vm, 4, vb, &vsz, NULL, 0) != 0) {
      glog("can't read the memory map of %s: %s", ki->ki_comm, strerror(errno));
      free(vb);
      continue;
    }
    int nreg = 0, nused = 0;
    double pb = 0;
    for (char *q = vb; q < vb + vsz;) {
      struct kinfo_vmentry *ve = (struct kinfo_vmentry *)q;
      if (ve->kve_structsize <= 0) break;
      q += ve->kve_structsize;
      nreg++;
      uint64_t len = ve->kve_end - ve->kve_start;
      int prot = ve->kve_protection;
      /* the browser's data: readable and writable, ordinary memory */
      if (!(prot & 1) || !(prot & 2) || prot & 4) continue;
      if (ve->kve_type != KVME_TYPE_DEFAULT && ve->kve_type != KVME_TYPE_SWAP &&
          ve->kve_type != KVME_TYPE_UNKNOWN)
        continue;
      if (ve->kve_resident <= 0 || len > MAX_REGION) continue;
      nused++;
      pb += scan_range(rd_proc, (void *)(intptr_t)ki->ki_pid, ve->kve_start,
                       ve->kve_end, ps);
      if (QUIT()) break;
    }
    free(vb);
    if (verbose)
      glog("  %s (%d): %d memory areas, read %d of them, %.1f MB", ki->ki_comm,
           ki->ki_pid, nreg, nused, pb / 1048576);
    total += pb;
    if (QUIT()) break;
  }
  free(pl);
  if (verbose && !nproc) glog("no browser processes found (looked for SceNKWeb/SceNKNetwork)");
  return total / 1048576;
}

#else /* Mac: a file stands in for the browser's memory */

static int rd_file(void *src, uint64_t addr, void *buf, size_t len) {
  FILE *f = src;
  if (fseeko(f, (off_t)addr, SEEK_SET) != 0) return -1;
  return fread(buf, 1, len, f) == len ? 0 : -1;
}

static double scan_pass(pass_t *ps, int verbose) {
  FILE *f = fopen(FS_ROOT "/grab-test.bin", "rb");
  if (!f) {
    if (verbose) glog("no " FS_ROOT "/grab-test.bin to read");
    return 0;
  }
  fseeko(f, 0, SEEK_END);
  off_t len = ftello(f);
  double b = scan_range(rd_file, f, 0, (uint64_t)len, ps);
  fclose(f);
  return b / 1048576;
}
#endif

/* ------------------------------------------------------------------ */
/* the watch                                                           */
/* ------------------------------------------------------------------ */

/* store-1.gofile.io etc. */
static int is_gofile(const char *link) {
  const char *h = strstr(link, "://");
  if (!h) return 0;
  h += 3;
  size_t hl = strcspn(h, "/:?#");
#ifndef PS5
  if (hl == 9 && !strncmp(h, "localhost", 9)) return 1; /* Mac tests */
#endif
  return hl >= 9 && !strncasecmp(h + hl - 9, "gofile.io", 9) &&
         (hl == 9 || h[hl - 10] == '.');
}

/* finds the Gofile token that the file server takes for link: "" if none */
static void gofile_cookie(const char *link, char *out, size_t outsz) {
  static pass_t tp;
  memset(&tp, 0, sizeof(tp));
  tp.want_tok = 1;
  out[0] = 0;
  double mb = scan_pass(&tp, 0);
  glog("Gofile: %d possible tokens in %.1f MB", tp.tok.n, mb);
  if (!tp.tok.n || QUIT()) return;
  int ord[MAX_TRACK];
  for (int i = 0; i < tp.tok.n; i++) ord[i] = i;
  for (int a = 1; a < tp.tok.n; a++) /* most copies first */
    for (int b = a; b > 0 && tp.tok.c[ord[b]].copies > tp.tok.c[ord[b - 1]].copies; b--) {
      int t = ord[b];
      ord[b] = ord[b - 1];
      ord[b - 1] = t;
    }
  http_resp_t *r = malloc(sizeof(*r));
  if (!r) return;
  for (int i = 0; i < tp.tok.n && i < MAX_TRIES && !QUIT(); i++) {
    const char *tok = tp.tok.c[ord[i]].link;
    char hdr[128], err[300], ct[128] = "";
    snprintf(hdr, sizeof(hdr), "Cookie: accountToken=%s\r\nRange: bytes=0-0\r\n", tok);
    if (http_open(link, hdr, r, err, sizeof(err)) != 0) {
      glog("  token %.4s... (%d copies): %s", tok, tp.tok.c[ord[i]].copies, err);
      continue;
    }
    get_header(r->hdr, "Content-Type", ct, sizeof(ct));
    int ok = (r->status == 200 || r->status == 206) && strncasecmp(ct, "text/html", 9) &&
             strncasecmp(ct, "application/json", 16);
    glog("  token %.4s... (%d copies): the file server answered %d %s%s", tok,
         tp.tok.c[ord[i]].copies, r->status, ct, ok ? " - it works" : "");
    conn_close(&r->c);
    if (ok) {
      snprintf(out, outsz, "accountToken=%s", tok);
      break;
    }
  }
  free(r);
  if (!out[0]) { /* none checked out: the likeliest one is still worth a go */
    snprintf(out, outsz, "accountToken=%s", tp.tok.c[ord[0]].link);
    glog("  no token checked out; trying %.4s... anyway", tp.tok.c[ord[0]].link);
  }
}

static void watch(unsigned gen);
static void *watch_thread(void *arg) {
  unsigned gen = (unsigned)(uintptr_t)arg;
  pthread_mutex_lock(&g_lock);
  while (g_running) { /* the older watch is on its way out */
    pthread_mutex_unlock(&g_lock);
    usleep(100000);
    pthread_mutex_lock(&g_lock);
  }
  if (gen != G.gen) { /* an even newer one was asked for */
    pthread_mutex_unlock(&g_lock);
    return NULL;
  }
  g_running = 1;
  g_run_gen = gen;
  pthread_mutex_unlock(&g_lock);
  watch(gen);
  pthread_mutex_lock(&g_lock);
  g_running = 0;
  pthread_mutex_unlock(&g_lock);
  return NULL;
}

static void watch(unsigned gen) {
  if (!g_buf) g_buf = malloc(CHUNK + OVERLAP);
  if (!g_buf) {
    set_status("Out of memory");
    pthread_mutex_lock(&g_lock);
    G.active = 0;
    pthread_mutex_unlock(&g_lock);
    return;
  }

  /* first look: how many copies of each link are there already */
  static pass_t ps;
  memset(&ps, 0, sizeof(ps));
  double t0 = now_s();
  double mb = scan_pass(&ps, 1);
  glog("first look: %.1f MB in %.1f s", mb, now_s() - t0);
  for (int i = 0; i < ps.now.n; i++)
    glog("already there, %d copies: %.200s", ps.now.c[i].copies, ps.now.c[i].link);
  g_prev = ps.now;
  g_prev_dbg = ps.dbg;
  g_dbg_lines = 0;
  static char hits[MAX_HITS][MAX_LINK];
  int nhits = 0, gf = 0;
  pthread_mutex_lock(&g_lock);
  G.ready = 1;
  pthread_mutex_unlock(&g_lock);
  if (mb < 0) {
    set_status("pkgSnag can't look into the browser on this console. "
               "Copy the download link on a phone instead.");
    notify("pkgSnag can't watch the browser for the link");
    pthread_mutex_lock(&g_lock);
    G.active = 0;
    pthread_mutex_unlock(&g_lock);
    return;
  }
  set_status("Waiting for the download link. Solve the check in the browser; "
             "pkgSnag starts the download by itself.");

  while (!QUIT() && time(NULL) - G.started < WATCH_SECS) {
    t0 = now_s();
    memset(&ps.now, 0, sizeof(ps.now));
    memset(&ps.dbg, 0, sizeof(ps.dbg));
    mb = scan_pass(&ps, 0);
    /* other "url" links that just turned up, for working out new sites */
    if (!QUIT())
      for (int i = 0; i < ps.dbg.n && g_dbg_lines < 60; i++)
        if (ps.dbg.c[i].copies > count_of(&g_prev_dbg, ps.dbg.c[i].link)) {
          glog("(a \"url\" turned up: %.300s)", ps.dbg.c[i].link);
          g_dbg_lines++;
        }
    if (!QUIT()) g_prev_dbg = ps.dbg;
    /* a link with more copies than the look before was just sent. From
     * Gofile every file link of the folder counts; its other "link"s
     * (pages, not files) don't. */
    if (!QUIT())
      for (int i = 0; i < ps.now.n && nhits < MAX_HITS; i++) {
        const char *l = ps.now.c[i].link;
        int before = count_of(&g_prev, l);
        if (ps.now.c[i].copies <= before) continue;
        int g = is_gofile(l);
        if (g && !strstr(l, "/download/")) continue;
        if (nhits && !(gf && g)) continue;
        glog("LINK (%d copies, %d before): %s", ps.now.c[i].copies, before, l);
        snprintf(hits[nhits], MAX_LINK, "%s", l);
        if (nhits++ == 0) gf = g;
      }
    if (!QUIT()) g_prev = ps.now;
    double secs = now_s() - t0;
    pthread_mutex_lock(&g_lock);
    G.passes++;
    G.last_mb = mb;
    G.last_secs = secs;
    pthread_mutex_unlock(&g_lock);
    if (G.passes <= 3 || G.passes % 20 == 0)
      glog("look %d: %.1f MB in %.1f s", G.passes, mb, secs);
    if (nhits || QUIT()) break;
    usleep(secs < 1 ? 1000000 : 500000);
  }

  char cookie[64] = "";
  if (nhits && gf && !QUIT()) {
    set_status("Got the link. Looking for Gofile's visitor token in the browser.");
    gofile_cookie(hits[0], cookie, sizeof(cookie));
  }

  pthread_mutex_lock(&g_lock);
  if (gen != G.gen) { /* a newer watch took over */
    pthread_mutex_unlock(&g_lock);
    return;
  }
  int back = 0;
  if (nhits) {
    char err[300] = "";
    int added = 0;
    snprintf(G.found, sizeof(G.found), "%s", hits[0]);
    for (int i = 0; i < nhits; i++) {
      char e[300];
      int id = dl_add(hits[i], "", cookie, G.page, e, sizeof(e));
      if (id >= 0) added++;
      else snprintf(err, sizeof(err), "%s", e);
      glog("added to the queue: %s", id >= 0 ? "yes" : e);
    }
    if (added) {
      if (nhits > 1)
        snprintf(G.status, sizeof(G.status), "Got %d download links. Downloading.", added);
      else
        snprintf(G.status, sizeof(G.status), "Got the download link. Downloading.");
      if (added > 1)
        notify("pkgSnag got %d download links and is downloading them", added);
      else
        notify("pkgSnag got the download link and is downloading it");
      back = 1;
    } else {
      snprintf(G.status, sizeof(G.status), "Got a link, but: %s", err);
      notify("pkgSnag: %s", err);
    }
  } else if (G.stop) {
    snprintf(G.status, sizeof(G.status), "Stopped watching");
    glog("stopped");
  } else {
    snprintf(G.status, sizeof(G.status),
             "No download link turned up in %d minutes", WATCH_SECS / 60);
    glog("gave up");
  }
  G.active = 0;
  pthread_mutex_unlock(&g_lock);

  /* swap the file site in the browser for pkgSnag's Current Download page.
   * The time in the address makes the browser load it even when pkgSnag's
   * page is already open there. */
  if (back) {
    char url[128], msg[200];
    usleep(1500000); /* time to read the notification */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/?t=%ld#current", SERVER_PORT,
             (long)time(NULL));
    int r = open_browser(url, msg, sizeof(msg));
    glog("back to pkgSnag: %s", r == 0 ? "done" : msg);
  }
}

/* caller holds g_lock */
void grab_start(const char *page) {
  G.gen++;
  G.stop = 0;
  G.active = 1;
  G.ready = 0;
  G.passes = 0;
  G.last_mb = G.last_secs = 0;
  G.found[0] = 0;
  G.started = time(NULL);
  snprintf(G.page, sizeof(G.page), "%s", page);
  snprintf(G.status, sizeof(G.status), "Getting ready to watch the browser");

  if (g_log) fclose(g_log);
  g_log = fopen(DATA_DIR "/grab.log", "w");
  glog("pkgSnag %s watching for the link from %s", APP_VERSION, page);

  pthread_t th;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&at, 2 * 1024 * 1024); /* room for TLS (Gofile) */
  if (pthread_create(&th, &at, watch_thread, (void *)(uintptr_t)G.gen) != 0) {
    G.active = 0;
    snprintf(G.status, sizeof(G.status), "Couldn't start watching");
  }
  pthread_attr_destroy(&at);
}

/* caller holds g_lock */
int grab_ready(void) {
  return G.ready || !G.active;
}

/* caller holds g_lock */
void grab_stop(void) {
  if (G.active) G.stop = 1;
}

/* caller holds g_lock */
cJSON *grab_state_json(void) {
  if (!G.started) return cJSON_CreateNull();
  cJSON *j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j, "active", G.active);
  cJSON_AddStringToObject(j, "page", G.page);
  cJSON_AddStringToObject(j, "status", G.status);
  cJSON_AddStringToObject(j, "found", G.found);
  cJSON_AddNumberToObject(j, "started", (double)G.started);
  cJSON_AddNumberToObject(j, "left", G.active ? WATCH_SECS - (time(NULL) - G.started) : 0);
  cJSON_AddNumberToObject(j, "passes", G.passes);
  cJSON_AddNumberToObject(j, "mb", G.last_mb);
  cJSON_AddNumberToObject(j, "secs", G.last_secs);
  return j;
}
