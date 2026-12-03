/* SPDX-License-Identifier: MIT
 * pskSnag - the download queue.
 *
 * Links wait in a queue and one worker thread fetches them in turn. A file
 * is written to "<name>.part" and renamed when it is complete. A dropped
 * connection is tried again (from where it stopped, when the server allows
 * that), and so is a pause. The queue is kept on disk, so downloads that
 * were waiting or half done carry on after pskSnag is started again.
 */
#include "dl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#include "app.h"
#include "net.h"

#define MAX_JOBS 64
#define QUEUE_FILE DATA_DIR "/queue.json"
#define BUF_SIZE (1024 * 1024) /* written to disk in pieces of up to this */
#define RETRY_WAIT_S 5
#define SPACE_MARGIN (16LL * 1024 * 1024)

enum { J_QUEUED = 0, J_RUNNING, J_PAUSED, J_DONE, J_FAILED, J_STOPPED, J_SKIPPED };
static const char *STATE_NAMES[] = {"queued", "running", "paused", "done",
                                    "failed", "stopped", "skipped"};
enum { W_NONE = 0, W_PAUSE, W_STOP };

typedef struct {
  int used;
  int id;
  int order; /* the queue runs from the smallest */
  int state; /* J_* */
  int want;  /* W_*: asked for from the page */
  char url[4096];
  char name[256];  /* what the user asked to call it ("" = the server's name) */
  char path[1024]; /* where it is saved, once known */
  long long done, total; /* total -1 = not known */
  double speed;          /* bytes a second */
  int resumable;         /* the server can carry on from the middle */
  char msg[600];
  char real[4096];  /* the file's own link, for a site whose link is a page
                     * that hands it out (1fichier); "" = not fetched yet */
  char from[2048];  /* the page it was caught from (Open in Browser), or "" */
  char cookie[200]; /* sent with each request ("" = none); some sites
                     * (Gofile) only give the file to their own visitors */
  time_t added, started;
  int sock1; /* the connection being read, +1 (0 = none), so Stop and Pause
              * can cut it instead of waiting for a stalled server */
} job_t;

static job_t g_jobs[MAX_JOBS];
static job_t g_last; /* the one that ended most recently */
static int g_have_last;
static int g_next_id = 1, g_next_order = 1;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;

/* ------------------------------------------------------------------ */
/* The queue on disk                                                   */
/* ------------------------------------------------------------------ */

/* caller holds g_lock */
static void save_queue(void) {
  cJSON *arr = cJSON_CreateArray();
  for (int o = 0; o < 2; o++) /* the running one first */
    for (int i = 0; i < MAX_JOBS; i++) {
      job_t *j = &g_jobs[i];
      if (!j->used || (o == 0) != (j->state != J_QUEUED)) continue;
      cJSON *e = cJSON_CreateObject();
      cJSON_AddStringToObject(e, "url", j->url);
      cJSON_AddStringToObject(e, "name", j->name);
      cJSON_AddStringToObject(e, "path", j->path);
      if (j->cookie[0]) cJSON_AddStringToObject(e, "cookie", j->cookie);
      if (j->real[0]) cJSON_AddStringToObject(e, "real", j->real);
      if (j->from[0]) cJSON_AddStringToObject(e, "from", j->from);
      cJSON_AddNumberToObject(e, "order", j->order);
      cJSON_AddNumberToObject(e, "added", (double)j->added);
      if (j->state != J_QUEUED) cJSON_AddBoolToObject(e, "running", 1);
      cJSON_AddItemToArray(arr, e);
    }
  char *s = cJSON_PrintUnformatted(arr);
  cJSON_Delete(arr);
  if (s) {
    write_file(QUEUE_FILE, s, strlen(s));
    free(s);
  }
}

static job_t *new_job(void) {
  for (int i = 0; i < MAX_JOBS; i++)
    if (!g_jobs[i].used) {
      memset(&g_jobs[i], 0, sizeof(g_jobs[i]));
      g_jobs[i].used = 1;
      g_jobs[i].id = g_next_id++;
      g_jobs[i].order = g_next_order++;
      g_jobs[i].total = -1;
      g_jobs[i].state = J_QUEUED;
      snprintf(g_jobs[i].msg, sizeof(g_jobs[i].msg), "Waiting");
      return &g_jobs[i];
    }
  return NULL;
}

static job_t *find_job(int id) {
  for (int i = 0; i < MAX_JOBS; i++)
    if (g_jobs[i].used && g_jobs[i].id == id) return &g_jobs[i];
  return NULL;
}

/* ------------------------------------------------------------------ */
/* Talking to the page while a download runs                           */
/* ------------------------------------------------------------------ */

static void set_msg(job_t *j, const char *fmt, ...) {
  va_list ap;
  pthread_mutex_lock(&g_lock);
  va_start(ap, fmt);
  vsnprintf(j->msg, sizeof(j->msg), fmt, ap);
  va_end(ap);
  pthread_mutex_unlock(&g_lock);
}

static int wanted(job_t *j) {
  pthread_mutex_lock(&g_lock);
  int w = j->want;
  pthread_mutex_unlock(&g_lock);
  return w;
}

/* Stays paused until Resume (0) or Stop (W_STOP). */
static int wait_paused(job_t *j) {
  pthread_mutex_lock(&g_lock);
  j->state = J_PAUSED;
  j->speed = 0;
  snprintf(j->msg, sizeof(j->msg), "Paused");
  while (j->want == W_PAUSE) pthread_cond_wait(&g_cv, &g_lock);
  int w = j->want;
  if (w != W_STOP) {
    j->state = J_RUNNING;
    j->want = W_NONE;
  }
  pthread_mutex_unlock(&g_lock);
  return w == W_STOP ? W_STOP : 0;
}

/* Waits secs, but a pause or a stop cuts in. Returns W_STOP or 0. */
static int wait_or_stop(job_t *j, int secs) {
  for (int i = 0; i < secs * 4; i++) {
    int w = wanted(j);
    if (w == W_STOP) return W_STOP;
    if (w == W_PAUSE) return wait_paused(j);
    usleep(250000);
  }
  return 0;
}

/* ------------------------------------------------------------------ */
/* File names                                                          */
/* ------------------------------------------------------------------ */

/* From Content-Disposition: filename*=UTF-8''... or filename="..." */
static void name_from_disposition(const char *cd, char *out, size_t outsz) {
  out[0] = 0;
  const char *p = strcasestr(cd, "filename*=");
  if (p) {
    p += 10;
    const char *q = strstr(p, "''"); /* after the character set */
    if (q && q < p + strcspn(p, ";")) p = q + 2;
    size_t n = strcspn(p, ";");
    if (n >= outsz) n = outsz - 1;
    memcpy(out, p, n);
    out[n] = 0;
    url_decode(out, 0);
  } else if ((p = strcasestr(cd, "filename="))) {
    p += 9;
    while (*p == ' ') p++;
    size_t n;
    if (*p == '"') {
      p++;
      n = strcspn(p, "\"");
    } else {
      n = strcspn(p, ";");
    }
    if (n >= outsz) n = outsz - 1;
    memcpy(out, p, n);
    out[n] = 0;
  }
  /* no folders */
  char *s = strrchr(out, '/');
  if (!s) s = strrchr(out, '\\');
  if (s) memmove(out, s + 1, strlen(s));
  while (out[0] && out[strlen(out) - 1] == ' ') out[strlen(out) - 1] = 0;
}

/* The last part of the address's path */
static void name_from_url(const char *url, char *out, size_t outsz) {
  out[0] = 0;
  const char *p = strstr(url, "://");
  p = p ? strchr(p + 3, '/') : NULL;
  if (!p) return;
  size_t n = strcspn(p, "?#");
  const char *end = p + n, *s = end;
  while (s > p && s[-1] != '/') s--;
  n = (size_t)(end - s);
  if (n >= outsz) n = outsz - 1;
  memcpy(out, s, n);
  out[n] = 0;
  url_decode(out, 0);
}

static int ends_with_html(const char *s) {
  size_t n = strlen(s);
  return (n > 4 && !strcasecmp(s + n - 4, ".htm")) ||
         (n > 5 && !strcasecmp(s + n - 5, ".html"));
}

/* dir/name, following the "file already there" setting. Returns 1 if the
 * download should be skipped. */
static int pick_path(const char *dir, const char *name, int mode, char *out,
                     size_t outsz) {
  struct stat st;
  snprintf(out, outsz, "%s/%s", dir, name);
  if (stat(out, &st) != 0 || mode == EXIST_OVERWRITE) return 0;
  if (mode == EXIST_SKIP) return 1;
  char base[512], ext[64] = "";
  snprintf(base, sizeof(base), "%s", name);
  char *dot = strrchr(base, '.');
  if (dot && dot != base && strlen(dot) < sizeof(ext)) {
    snprintf(ext, sizeof(ext), "%s", dot);
    *dot = 0;
  }
  /* "name.tar.gz" -> "name (1).tar.gz" */
  dot = strrchr(base, '.');
  if (dot && !strcasecmp(dot, ".tar")) {
    char e2[64];
    snprintf(e2, sizeof(e2), ".tar%s", ext);
    snprintf(ext, sizeof(ext), "%s", e2);
    *dot = 0;
  }
  for (int i = 1; i < 10000; i++) {
    snprintf(out, outsz, "%s/%s (%d)%s", dir, base, i, ext);
    if (stat(out, &st) != 0) return 0;
  }
  return 0;
}

static void fmt_size(long long b, char *out, size_t outsz) {
  const char *u[] = {"B", "KB", "MB", "GB", "TB"};
  double v = (double)b;
  int i = 0;
  while (v >= 1024 && i < 4) {
    v /= 1024;
    i++;
  }
  snprintf(out, outsz, i ? "%.1f %s" : "%.0f %s", v, u[i]);
}

/* ------------------------------------------------------------------ */
/* One download                                                        */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* 1fichier                                                            */
/* ------------------------------------------------------------------ */

/* 1fichier's link (1fichier.com/?abc123) is a page. For a free download it
 * counts down (60 s), then its button posts a form, and the answer holds
 * the file's link (https://a-7.1fichier.com/c123...). pskSnag does the same:
 * it waits the time the page asks for, posts the form, and takes the link.
 * Between free downloads 1fichier may ask for a wait of some minutes;
 * pskSnag waits that out too. */
static int is_1fichier_page(const char *url) {
  url_t u;
  char e[8];
  if (parse_url(url, &u, e, sizeof(e)) != 0) return 0;
#ifndef PS5
  if (!strcmp(u.host, "localhost") && !strncmp(u.path, "/1f", 3)) return 1; /* tests */
#endif
  return (!strcasecmp(u.host, "1fichier.com") || !strcasecmp(u.host, "www.1fichier.com")) &&
         u.path[0] == '/' && u.path[1] == '?';
}

/* the file's link in the answer: an href to one of 1fichier's file servers
 * (a-7.1fichier.com, o-3.1fichier.com) */
static int find_1fichier_link(const char *page, char *out, size_t outsz) {
  for (const char *p = page; (p = strcasestr(p, "href=")) != NULL;) {
    p += 5;
    char q = *p;
    if (q != '"' && q != '\'') continue;
    const char *s = ++p, *e = strchr(s, q);
    if (!e || e - s >= (long)outsz || e - s < 12) continue;
    char link[4096];
    memcpy(link, s, (size_t)(e - s));
    link[e - s] = 0;
    url_t u;
    char err[8];
    if (parse_url(link, &u, err, sizeof(err)) != 0) continue;
    size_t hl = strlen(u.host);
    int ok = hl > 13 && !strcasecmp(u.host + hl - 13, ".1fichier.com") &&
             strchr(u.host, '-') && strchr(u.host, '-') < u.host + hl - 13;
#ifndef PS5
    if (!strcmp(u.host, "127.0.0.1")) ok = 1; /* tests */
#endif
    if (!ok) continue;
    for (char *a; (a = strstr(link, "&amp;")) != NULL;) memmove(a + 1, a + 5, strlen(a + 5) + 1);
    snprintf(out, outsz, "%s", link);
    return 0;
  }
  return -1;
}

/* "You must wait 12 minutes ..." -> 12; 0 if the page doesn't ask */
static int wait_minutes(const char *page) {
  const char *p = strcasestr(page, "must wait");
  if (!p) p = strcasestr(page, "devez attendre");
  if (!p) return 0;
  for (const char *q = p; *q && q < p + 120; q++)
    if (*q >= '0' && *q <= '9') {
      int m = atoi(q);
      return m > 0 ? m : 1;
    }
  return 1;
}

/* the hidden fields of the download form, url-encoded */
static void form_fields(const char *form, const char *end, char *out, size_t outsz) {
  out[0] = 0;
  for (const char *p = form; (p = strcasestr(p, "<input")) != NULL && p < end; p++) {
    const char *gt = strchr(p, '>');
    if (!gt || gt > end) break;
    char tag[2048];
    size_t n = (size_t)(gt - p) < sizeof(tag) - 1 ? (size_t)(gt - p) : sizeof(tag) - 1;
    memcpy(tag, p, n);
    tag[n] = 0;
    if (!strcasestr(tag, "type=\"hidden\"") && !strcasestr(tag, "type='hidden'") &&
        !strcasestr(tag, "type=hidden"))
      continue;
    char name[128] = "", val[1024] = "";
    const char *a;
    if ((a = strcasestr(tag, "name=\"")) != NULL) sscanf(a + 6, "%127[^\"]", name);
    if ((a = strcasestr(tag, "value=\"")) != NULL) sscanf(a + 7, "%1023[^\"]", val);
    if (!name[0]) continue;
    size_t o = strlen(out);
    if (o) o += (size_t)snprintf(out + o, outsz - o, "&");
    const char *parts[2] = {name, val};
    for (int k = 0; k < 2 && o < outsz - 4; k++) {
      if (k) out[o++] = '=';
      for (const unsigned char *c = (const unsigned char *)parts[k]; *c && o < outsz - 4; c++)
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
            *c == '-' || *c == '_' || *c == '.' || *c == '~')
          out[o++] = (char)*c;
        else
          o += (size_t)snprintf(out + o, outsz - o, "%%%02X", *c);
      out[o] = 0;
    }
  }
}

/* Fills j->real. 0, -1 (err set; worth trying again), -2 (err set; it
 * won't work), or W_STOP. */
static int get_1fichier_link(job_t *j, http_resp_t *r, char *err, size_t errsz) {
  /* only "?<file id>": with more after it ("&af=..."), 1fichier shows its
   * home page instead of the file's */
  char pg[4096];
  snprintf(pg, sizeof(pg), "%s", j->url);
  pg[strcspn(pg, "&#")] = 0;
  for (int round = 0; round < 6; round++) {
    char *page = NULL, *ans = NULL;
    size_t len;
    set_msg(j, "Opening the 1fichier page");
    if (http_open(pg, NULL, r, err, errsz) != 0) return -1;
    if (r->status != 200) {
      snprintf(err, errsz, "1fichier answered %d", r->status);
      conn_close(&r->c);
      return r->status == 404 ? -2 : -1;
    }
    if (http_read_all(r, &page, &len, 4 << 20, err, errsz) != 0) return -1;

    int mins = wait_minutes(page);
    char *form = strcasestr(page, "<form id=\"f1\"");
    if (!mins && !form) {
      int gone = strcasestr(page, "not found") || strcasestr(page, "deleted") ||
                 strcasestr(page, "introuvable");
      snprintf(err, errsz, gone ? "1fichier says the file doesn't exist (any more)"
                                : "1fichier's page didn't have a download button");
      free(page);
      return gone ? -2 : -1;
    }
    if (form && strcasestr(form, "name=\"pass\"")) {
      snprintf(err, errsz, "The 1fichier file has a password, which pskSnag can't enter");
      free(page);
      return -2;
    }
    char action[4096], fields[4096] = "";
    snprintf(action, sizeof(action), "%s", pg);
    int secs = 60;
    if (form) {
      char *fend = strcasestr(form, "</form>");
      if (!fend) fend = form + strlen(form);
      char *ac = strcasestr(form, "action=\"");
      if (ac && ac < fend) {
        sscanf(ac + 8, "%4095[^\"]", action);
        for (char *a; (a = strstr(action, "&amp;")) != NULL;)
          memmove(a + 1, a + 5, strlen(a + 5) + 1);
      }
      form_fields(form, fend, fields, sizeof(fields));
      char *ct = strstr(page, "var ct = ");
      if (ct) secs = atoi(ct + 9);
      if (secs < 0 || secs > 3600) secs = 60;
    }
    free(page);

    if (mins) { /* a wait between free downloads */
      for (int left = mins * 60 + 5; left > 0; left -= 5) {
        set_msg(j, "1fichier asks for a wait between free downloads: %d:%02d left",
                left / 60, left % 60);
        if (wait_or_stop(j, 5) == W_STOP) return W_STOP;
      }
      continue;
    }
    for (int left = secs + 2; left > 0; left--) { /* the page's own countdown */
      set_msg(j, "1fichier's free download wait: %d s", left);
      if (wait_or_stop(j, 1) == W_STOP) return W_STOP;
    }

    set_msg(j, "Asking 1fichier for the file's link");
    if (http_post(action, NULL, fields, r, err, errsz) != 0) return -1;
    if (http_read_all(r, &ans, &len, 4 << 20, err, errsz) != 0) return -1;
    char link[4096];
    if (find_1fichier_link(ans, link, sizeof(link)) == 0) {
      free(ans);
      pthread_mutex_lock(&g_lock);
      snprintf(j->real, sizeof(j->real), "%s", link);
      save_queue();
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    int again = wait_minutes(ans) || strcasestr(ans, "<form id=\"f1\"") != NULL;
    free(ans);
    if (!again) {
      snprintf(err, errsz, "1fichier didn't give the file's link");
      return -1;
    }
  }
  snprintf(err, errsz, "1fichier kept asking to wait");
  return -1;
}

/* Fetches j. Returns its final state (J_DONE etc.), with j->msg saying
 * how it went. */
static int run_job(job_t *j, http_resp_t *r, char *buf) {
  char dir[512], err[600] = "", part[1100] = "";
  int mode, retries, tries = 0;
  pthread_mutex_lock(&g_lock);
  snprintf(dir, sizeof(dir), "%s", g_set.save_dir);
  mode = g_set.if_exists;
  retries = g_set.retries;
  pthread_mutex_unlock(&g_lock);

  if (j->path[0]) { /* brought back from the last time: carry on */
    snprintf(part, sizeof(part), "%s.part", j->path);
  } else if (make_save_dir(dir, err, sizeof(err)) != 0) {
    set_msg(j, "%s", err);
    return J_FAILED;
  }

  for (;;) {
    int w = wanted(j);
    if (w == W_PAUSE) w = wait_paused(j);
    if (w == W_STOP) goto stopped;

    long long have = 0;
    struct stat st;
    if (part[0] && stat(part, &st) == 0) have = st.st_size;
    if (is_1fichier_page(j->url) && !j->real[0]) {
      int g = get_1fichier_link(j, r, err, sizeof(err));
      if (g == W_STOP) goto stopped;
      if (g == -2) {
        set_msg(j, "%s", err);
        if (part[0]) unlink(part);
        return J_FAILED;
      }
      if (g != 0) goto retry;
    }
    const char *src = j->real[0] ? j->real : j->url;
    char hdrs[320] = "";
    if (j->cookie[0]) snprintf(hdrs, sizeof(hdrs), "Cookie: %s\r\n", j->cookie);
    if (have > 0)
      snprintf(hdrs + strlen(hdrs), sizeof(hdrs) - strlen(hdrs),
               "Range: bytes=%lld-\r\n", have);
    set_msg(j, have > 0 ? "Reconnecting" : "Connecting");

    if (http_open(src, hdrs[0] ? hdrs : NULL, r, err, sizeof(err)) != 0)
      goto retry;
    int s = r->status;

    if (s == 416 && have > 0) {
      /* nothing past what we have: it was complete, or the file changed */
      conn_close(&r->c);
      if (j->total > 0 && have >= j->total) goto complete;
      unlink(part);
      snprintf(err, sizeof(err), "The file on the server changed");
      goto retry;
    }
    if (s != 200 && s != 206 && j->real[0] && s >= 400 && s < 500 && tries < retries) {
      /* the file's link ran out: get a new one from the page */
      conn_close(&r->c);
      snprintf(err, sizeof(err), "The file's link stopped working (%d)", s);
      pthread_mutex_lock(&g_lock);
      j->real[0] = 0;
      pthread_mutex_unlock(&g_lock);
      goto retry;
    }
    if (s != 200 && s != 206) {
      char reason[80] = "";
      sscanf(r->hdr, "HTTP/%*s %*d %79[^\r\n]", reason);
      conn_close(&r->c);
      snprintf(err, sizeof(err), "The server answered %d%s%s%s", s,
               reason[0] ? " (" : "", reason, reason[0] ? ")" : "");
      if (s == 404 || s == 410)
        snprintf(err + strlen(err), sizeof(err) - strlen(err),
                 " - the link is wrong or the file was removed");
      else if (s == 401 || s == 403)
        snprintf(err + strlen(err), sizeof(err) - strlen(err),
                 " - the site won't give this file to pskSnag");
      if (s >= 500 || s == 408 || s == 429) goto retry;
      set_msg(j, "%s", err);
      return J_FAILED;
    }
    if (s == 200 && have > 0) have = 0; /* it can't carry on: start over */

    char ctype[128] = "", ranges[32] = "";
    get_header(r->hdr, "Content-Type", ctype, sizeof(ctype));
    get_header(r->hdr, "Accept-Ranges", ranges, sizeof(ranges));

    /* the name, from the first answer */
    if (!j->path[0]) {
      char name[256] = "", cd[1024], from_url[256];
      name_from_url(r->url, from_url, sizeof(from_url));
      if (!strncasecmp(ctype, "text/html", 9) && !ends_with_html(j->name) &&
          !ends_with_html(from_url)) {
        conn_close(&r->c);
        if (strcasestr(j->url, "fileditch"))
          /* its check needs WebAssembly, which the PS5's browser lacks */
          set_msg(j, "FileDitch showed its visitor check, which the PS5's "
                     "browser can't pass. Start the download on a computer "
                     "or phone, copy the link from its downloads list, and "
                     "paste that here.");
        else
          set_msg(j, "That link opened a web page, not a file. Use the file's "
                     "direct download link (the one the page's Download button "
                     "leads to), or Open in Browser for a site that checks "
                     "visitors first.");
        return J_FAILED;
      }
      if (j->name[0])
        snprintf(name, sizeof(name), "%s", j->name);
      else if (get_header(r->hdr, "Content-Disposition", cd, sizeof(cd)) == 0)
        name_from_disposition(cd, name, sizeof(name));
      if (!name[0]) snprintf(name, sizeof(name), "%s", from_url);
      if (!name[0]) name_from_url(j->url, name, sizeof(name));
      if (!name[0]) snprintf(name, sizeof(name), "download");
      sanitize_filename(name);

      char path[1024];
      int skip = pick_path(dir, name, mode, path, sizeof(path));
      pthread_mutex_lock(&g_lock);
      snprintf(j->path, sizeof(j->path), "%s", path);
      if (!skip) save_queue();
      pthread_mutex_unlock(&g_lock);
      if (skip) {
        conn_close(&r->c);
        set_msg(j, "Skipped: %s is already in the folder", name);
        return J_SKIPPED;
      }
      snprintf(part, sizeof(part), "%s.part", j->path);
    }

    long long total = -1;
    if (s == 206) {
      char cr[128];
      const char *sl;
      if (get_header(r->hdr, "Content-Range", cr, sizeof(cr)) == 0 &&
          (sl = strchr(cr, '/')) && sl[1] != '*')
        total = atoll(sl + 1);
      else if (r->length >= 0)
        total = have + r->length;
    } else {
      total = r->length;
    }
    pthread_mutex_lock(&g_lock);
    j->total = total;
    j->done = have;
    j->resumable = s == 206 || !strcasecmp(ranges, "bytes");
    snprintf(j->msg, sizeof(j->msg), "Downloading");
    pthread_mutex_unlock(&g_lock);

    if (total > 0) {
      long long freeb = free_space(dir);
      if (freeb >= 0 && freeb < total - have + SPACE_MARGIN) {
        char need[32], got[32];
        conn_close(&r->c);
        fmt_size(total - have, need, sizeof(need));
        fmt_size(freeb, got, sizeof(got));
        set_msg(j, "Not enough space: the file needs %s and %s is free", need, got);
        unlink(part);
        return J_FAILED;
      }
    }

    int fd = open(part, O_WRONLY | O_CREAT | (have > 0 ? O_APPEND : O_TRUNC), 0666);
    if (fd < 0) {
      conn_close(&r->c);
      set_msg(j, "Couldn't create %s (%s)", part, strerror(errno));
      return J_FAILED;
    }

    pthread_mutex_lock(&g_lock);
    j->sock1 = r->c.fd + 1;
    int cut = j->want != W_NONE; /* asked for while connecting */
    pthread_mutex_unlock(&g_lock);
    if (cut) shutdown(r->c.fd, SHUT_RDWR);

    long long done = have, last_done = have;
    double last_t = now_s();
    size_t fill = 0;
    int ended = 0; /* 1 = end of file, -1 = connection trouble, 2 = asked */
    for (;;) {
      ssize_t n = http_read(r, buf + fill, BUF_SIZE - fill);
      if (n > 0) {
        fill += (size_t)n;
        done += n;
        tries = 0; /* it's moving again */
      } else {
        ended = n == 0 ? 1 : -1;
        if (n == -2)
          snprintf(err, sizeof(err), "The server stopped sending");
        else if (n < 0)
          snprintf(err, sizeof(err), "The connection dropped");
      }
      if (fill && (fill >= BUF_SIZE - 64 * 1024 || ended)) {
        if (write_all(fd, buf, fill) != 0) {
          int e = errno;
          close(fd);
          conn_close(&r->c);
          set_msg(j, e == ENOSPC ? "The disk is full" : "Couldn't write the file (%s)",
                  strerror(e));
          unlink(part);
          return J_FAILED;
        }
        fill = 0;
      }
      double t = now_s();
      int w = W_NONE;
      if (t - last_t >= 0.5 || ended) {
        pthread_mutex_lock(&g_lock);
        double inst = (double)(done - last_done) / (t - last_t > 0 ? t - last_t : 1);
        j->speed = j->speed > 0 ? j->speed * 0.6 + inst * 0.4 : inst;
        j->done = done;
        w = j->want;
        pthread_mutex_unlock(&g_lock);
        last_t = t;
        last_done = done;
      }
      if (ended) break;
      if (w != W_NONE) {
        /* a short write here only means resuming from a little earlier:
         * the next request asks from the .part file's real size */
        if (fill) write_all(fd, buf, fill);
        fill = 0;
        ended = 2;
        break;
      }
    }
    close(fd);
    pthread_mutex_lock(&g_lock);
    j->sock1 = 0;
    /* Stop or Pause cut the connection: that isn't the end of the file */
    if (j->want != W_NONE) ended = 2;
    pthread_mutex_unlock(&g_lock);
    conn_close(&r->c);

    if (ended == 2) continue; /* paused or stopped: see the top */
    if (ended == 1) {
      if (total >= 0 && done < total) {
        snprintf(err, sizeof(err), "The connection closed early");
        goto retry;
      }
      goto complete;
    }
  retry:
    tries++;
    if (tries > retries) {
      set_msg(j, "%s", err);
      unlink(part);
      return J_FAILED;
    }
    set_msg(j, "%s - trying again in %d s (try %d of %d)", err, RETRY_WAIT_S,
            tries, retries);
    pthread_mutex_lock(&g_lock);
    j->speed = 0;
    pthread_mutex_unlock(&g_lock);
    if (wait_or_stop(j, RETRY_WAIT_S) == W_STOP) goto stopped;
  }

complete:
  if (rename(part, j->path) != 0) {
    set_msg(j, "Couldn't finish the file (%s)", strerror(errno));
    unlink(part);
    return J_FAILED;
  }
  {
    struct stat st;
    pthread_mutex_lock(&g_lock);
    if (stat(j->path, &st) == 0) j->done = st.st_size;
    if (j->total < 0) j->total = j->done;
    j->speed = 0;
    snprintf(j->msg, sizeof(j->msg), "Saved to %s", j->path);
    pthread_mutex_unlock(&g_lock);
  }
  return J_DONE;

stopped:
  if (part[0]) unlink(part);
  set_msg(j, "Stopped (the unfinished file was deleted)");
  return J_STOPPED;
}

/* ------------------------------------------------------------------ */
/* The worker                                                          */
/* ------------------------------------------------------------------ */

static job_t *next_job(void) {
  job_t *best = NULL;
  for (int i = 0; i < MAX_JOBS; i++) {
    job_t *j = &g_jobs[i];
    if (j->used && j->state == J_QUEUED && (!best || j->order < best->order))
      best = j;
  }
  return best;
}

static const char *base_name(const char *path) {
  const char *s = strrchr(path, '/');
  return s ? s + 1 : path;
}

static void *worker(void *arg) {
  (void)arg;
  http_resp_t *r = malloc(sizeof(*r));
  char *buf = malloc(BUF_SIZE);
  if (!r || !buf) {
    notify("pskSnag: not enough memory to download");
    return NULL;
  }
  pthread_mutex_lock(&g_lock);
  for (;;) {
    job_t *j;
    while (!(j = next_job())) pthread_cond_wait(&g_cv, &g_lock);
    j->state = J_RUNNING;
    j->want = W_NONE;
    j->started = time(NULL);
    j->speed = 0;
    pthread_mutex_unlock(&g_lock);

    double t0 = now_s();
    int st = run_job(j, r, buf);
    double secs = now_s() - t0;

    pthread_mutex_lock(&g_lock);
    j->state = st;
    j->speed = 0;
    char from_url[256];
    name_from_url(j->url, from_url, sizeof(from_url));
    const char *name = j->path[0] ? base_name(j->path) : j->name[0] ? j->name
                       : from_url[0] ? from_url : j->url;
    downloads_add(j->url, j->from, name, j->path, STATE_NAMES[st],
                  st == J_DONE ? "" : j->msg, st == J_DONE ? j->done : -1,
                  j->added, time(NULL), secs);
    int tell = g_set.notify;
    char note[1400] = "";
    if (st == J_DONE)
      snprintf(note, sizeof(note), "pskSnag: downloaded %s", name);
    else if (st == J_FAILED)
      snprintf(note, sizeof(note), "pskSnag: %s failed\n%s", name, j->msg);
    g_last = *j;
    g_have_last = 1;
    j->used = 0;
    save_queue();
    pthread_mutex_unlock(&g_lock);
    if (tell && note[0]) notify("%s", note);
    pthread_mutex_lock(&g_lock);
  }
  return NULL;
}

void dl_init(void) {
  size_t len;
  char *s = read_file(QUEUE_FILE, &len);
  cJSON *arr = s ? cJSON_Parse(s) : NULL;
  free(s);
  int n = 0;
  pthread_mutex_lock(&g_lock);
  cJSON *e = NULL;
  cJSON_ArrayForEach(e, arr) {
    cJSON *u = cJSON_GetObjectItem(e, "url");
    if (!cJSON_IsString(u)) continue;
    job_t *j = new_job();
    if (!j) break;
    cJSON *nm = cJSON_GetObjectItem(e, "name"), *p = cJSON_GetObjectItem(e, "path"),
          *ad = cJSON_GetObjectItem(e, "added"), *od = cJSON_GetObjectItem(e, "order");
    snprintf(j->url, sizeof(j->url), "%s", u->valuestring);
    if (cJSON_IsString(nm)) snprintf(j->name, sizeof(j->name), "%s", nm->valuestring);
    if (cJSON_IsString(p)) snprintf(j->path, sizeof(j->path), "%s", p->valuestring);
    cJSON *fr = cJSON_GetObjectItem(e, "from");
    if (cJSON_IsString(fr)) snprintf(j->from, sizeof(j->from), "%s", fr->valuestring);
    cJSON *rl = cJSON_GetObjectItem(e, "real");
    if (cJSON_IsString(rl)) snprintf(j->real, sizeof(j->real), "%s", rl->valuestring);
    cJSON *ck = cJSON_GetObjectItem(e, "cookie");
    if (cJSON_IsString(ck)) snprintf(j->cookie, sizeof(j->cookie), "%s", ck->valuestring);
    j->added = cJSON_IsNumber(ad) ? (time_t)ad->valuedouble : time(NULL);
    if (cJSON_IsNumber(od)) j->order = od->valueint; /* Go Next kept */
    if (j->order >= g_next_order) g_next_order = j->order + 1;
    if (cJSON_IsTrue(cJSON_GetObjectItem(e, "running"))) j->want = 1; /* marks it */
    n++;
  }
  /* the one that was running carries on first */
  int lo = 0;
  for (int i = 0; i < MAX_JOBS; i++)
    if (g_jobs[i].used && g_jobs[i].order < lo) lo = g_jobs[i].order;
  for (int i = 0; i < MAX_JOBS; i++)
    if (g_jobs[i].used && g_jobs[i].want) {
      g_jobs[i].order = lo - 1;
      g_jobs[i].want = W_NONE;
    }
  cJSON_Delete(arr);
  pthread_mutex_unlock(&g_lock);
  if (n) notify("pskSnag: carrying on with %d download%s", n, n == 1 ? "" : "s");

  pthread_t th;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 2 * 1024 * 1024); /* room for TLS */
  pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  pthread_create(&th, &at, worker, NULL);
  pthread_attr_destroy(&at);
}

/* ------------------------------------------------------------------ */
/* From the page                                                       */
/* ------------------------------------------------------------------ */

int dl_add(const char *url_in, const char *name_in, const char *cookie,
           const char *from, char *err, size_t errsz) {
  char url[4096], name[256];
  url_t u;
  snprintf(url, sizeof(url), "%s", url_in);
  if (!strstr(url, "://")) snprintf(url, sizeof(url), "https://%s", url_in);
  for (char *c = url; *c; c++) /* line breaks can't go into a request */
    if (*c == '\r' || *c == '\n') *c = ' ';
  if (parse_url(url, &u, err, errsz) != 0) return -1;
  if (!strchr(u.host, '.') && strcasecmp(u.host, "localhost")) {
    snprintf(err, errsz, "\"%s\" doesn't look like a web address", url_in);
    return -1;
  }
  for (int i = 0; i < MAX_JOBS; i++)
    if (g_jobs[i].used && !strcmp(g_jobs[i].url, url)) {
      snprintf(err, errsz, "That link is already in the queue");
      return -1;
    }
  snprintf(name, sizeof(name), "%s", name_in ? name_in : "");
  if (name[0]) sanitize_filename(name);

  job_t *j = new_job();
  if (!j) {
    snprintf(err, errsz, "The queue is full (%d downloads)", MAX_JOBS);
    return -1;
  }
  snprintf(j->url, sizeof(j->url), "%s", url);
  snprintf(j->name, sizeof(j->name), "%s", name);
  snprintf(j->cookie, sizeof(j->cookie), "%s", cookie ? cookie : "");
  snprintf(j->from, sizeof(j->from), "%s", from ? from : "");
  for (char *c = j->cookie; *c; c++)
    if (*c == '\r' || *c == '\n') *c = ' ';
  j->added = time(NULL);
  /* a link caught from a page goes under that page in History */
  if (g_set.keep_links && !j->from[0]) links_add(url, 0);
  save_queue();
  pthread_cond_broadcast(&g_cv);
  return j->id;
}

int dl_control(int id, const char *action, char *msg, size_t msgsz) {
  if (!strcmp(action, "dismiss")) { /* clears the card of the one that ended */
    g_have_last = 0;
    snprintf(msg, msgsz, "Removed");
    return 0;
  }
  job_t *j = find_job(id);
  if (!j) {
    snprintf(msg, msgsz, "That download has already ended");
    return -1;
  }
  int active = j->state == J_RUNNING || j->state == J_PAUSED;
  if (!strcmp(action, "pause")) {
    if (j->state != J_RUNNING || j->want) {
      snprintf(msg, msgsz, "It isn't downloading right now");
      return -1;
    }
    j->want = W_PAUSE;
    if (j->sock1) shutdown(j->sock1 - 1, SHUT_RDWR);
    snprintf(j->msg, sizeof(j->msg), "Pausing");
    snprintf(msg, msgsz, "Paused");
  } else if (!strcmp(action, "resume")) {
    if (j->want != W_PAUSE) {
      snprintf(msg, msgsz, "It isn't paused");
      return -1;
    }
    j->want = W_NONE;
    pthread_cond_broadcast(&g_cv);
    snprintf(msg, msgsz, "Resumed");
  } else if (!strcmp(action, "stop") || !strcmp(action, "remove")) {
    if (active) {
      j->want = W_STOP;
      if (j->sock1) shutdown(j->sock1 - 1, SHUT_RDWR);
      snprintf(j->msg, sizeof(j->msg), "Stopping");
      pthread_cond_broadcast(&g_cv);
      snprintf(msg, msgsz, "Stopped");
    } else {
      /* waiting: it may have a half file from before pskSnag was restarted */
      if (j->path[0]) {
        char part[1100];
        snprintf(part, sizeof(part), "%s.part", j->path);
        unlink(part);
      }
      j->used = 0;
      save_queue();
      snprintf(msg, msgsz, "Taken out of the queue");
    }
  } else if (!strcmp(action, "top")) {
    if (j->state != J_QUEUED) {
      snprintf(msg, msgsz, "It has already started");
      return -1;
    }
    int lo = j->order;
    for (int i = 0; i < MAX_JOBS; i++)
      if (g_jobs[i].used && g_jobs[i].order < lo) lo = g_jobs[i].order;
    j->order = lo - 1;
    save_queue();
    snprintf(msg, msgsz, "It will go next");
  } else {
    snprintf(msg, msgsz, "Unknown action");
    return -1;
  }
  return 0;
}

static cJSON *job_json(const job_t *j) {
  cJSON *o = cJSON_CreateObject();
  char from_url[256];
  const char *name = j->path[0] ? base_name(j->path) : j->name;
  if (!name[0]) {
    name_from_url(j->url, from_url, sizeof(from_url));
    name = from_url[0] ? from_url : j->url;
  }
  cJSON_AddNumberToObject(o, "id", j->id);
  cJSON_AddStringToObject(o, "url", j->url);
  cJSON_AddStringToObject(o, "name", name);
  cJSON_AddStringToObject(o, "path", j->path);
  cJSON_AddStringToObject(o, "state", STATE_NAMES[j->state]);
  cJSON_AddBoolToObject(o, "pausing", j->want == W_PAUSE && j->state == J_RUNNING);
  cJSON_AddBoolToObject(o, "stopping", j->want == W_STOP);
  cJSON_AddNumberToObject(o, "done", (double)j->done);
  cJSON_AddNumberToObject(o, "total", (double)j->total);
  cJSON_AddNumberToObject(o, "speed", j->speed);
  cJSON_AddBoolToObject(o, "resumable", j->resumable);
  cJSON_AddStringToObject(o, "msg", j->msg);
  cJSON_AddNumberToObject(o, "added", (double)j->added);
  cJSON_AddNumberToObject(o, "started", (double)j->started);
  return o;
}

cJSON *dl_state_json(void) {
  cJSON *o = cJSON_CreateObject(), *q = cJSON_CreateArray();
  job_t *cur = NULL, *order[MAX_JOBS];
  int n = 0;
  for (int i = 0; i < MAX_JOBS; i++) {
    job_t *j = &g_jobs[i];
    if (!j->used) continue;
    if (j->state == J_QUEUED)
      order[n++] = j;
    else
      cur = j;
  }
  for (int a = 1; a < n; a++) /* by place in the queue */
    for (int b = a; b > 0 && order[b]->order < order[b - 1]->order; b--) {
      job_t *t = order[b];
      order[b] = order[b - 1];
      order[b - 1] = t;
    }
  for (int i = 0; i < n; i++) cJSON_AddItemToArray(q, job_json(order[i]));
  cJSON_AddItemToObject(o, "current", cur ? job_json(cur) : cJSON_CreateNull());
  cJSON_AddItemToObject(o, "queue", q);
  cJSON_AddItemToObject(o, "last", g_have_last ? job_json(&g_last) : cJSON_CreateNull());
  return o;
}

int dl_busy(void) {
  for (int i = 0; i < MAX_JOBS; i++)
    if (g_jobs[i].used) return 1;
  return 0;
}
