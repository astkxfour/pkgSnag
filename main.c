/* SPDX-License-Identifier: MIT
 *
 * pskSnag - downloads files from the internet onto a PS5.
 *
 * A payload that serves a web page on port 8892. Open it from the console's
 * browser (the home screen icon does that), or from a phone or PC at
 * http://<PS5 address>:8892, enter links, and the PS5 fetches them.
 *
 *   main.c   the web server and its API
 *   dl.c     the download queue
 *   store.c  settings, History and Download History
 *   icon.c   the home screen icon
 *   grab.c   catches a download link from the console's browser
 *   net.c    HTTP and HTTPS (mbedTLS)
 *
 * Build for PS5:  make          (needs PS5_PAYLOAD_SDK)
 * Try on a Mac:   make host     (files go to ./test-data)
 */
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "app.h"
#include "cJSON.h"
#include "dl.h"
#include "grab.h"
#include "net.h"
#include "store.h"

#include "ui_html.h" /* ui.html, built in by the Makefile */
extern unsigned char icon0_png[];
extern unsigned int icon0_png_len;

#define REQ_MAX (64 * 1024)

/* ------------------------------------------------------------------ */
/* Replies                                                             */
/* ------------------------------------------------------------------ */

static void reply(int fd, const char *status, const char *ctype,
                  const void *body, size_t len) {
  char h[400];
  int n = snprintf(h, sizeof(h),
                   "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                   "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                   status, ctype, len);
  send_all(fd, h, (size_t)n);
  if (len) send_all(fd, body, len);
}

/* sends j and frees it */
static void reply_json(int fd, cJSON *j) {
  char *s = cJSON_PrintUnformatted(j);
  cJSON_Delete(j);
  if (!s) {
    reply(fd, "500 Internal Server Error", "text/plain", "Out of memory", 13);
    return;
  }
  reply(fd, "200 OK", "application/json", s, strlen(s));
  free(s);
}

static void reply_msg(int fd, int ok, const char *msg) {
  cJSON *j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j, "ok", ok);
  cJSON_AddStringToObject(j, "msg", msg);
  reply_json(fd, j);
}

/* A form field (URL-decoded). Returns 0 if it is there. */
static int param(const char *qs, const char *key, char *out, size_t outsz) {
  size_t kl = strlen(key);
  const char *p = qs;
  while (p && *p) {
    if (!strncmp(p, key, kl) && p[kl] == '=') {
      size_t n = strcspn(p + kl + 1, "&");
      if (n >= outsz) n = outsz - 1;
      memcpy(out, p + kl + 1, n);
      out[n] = 0;
      url_decode(out, 1);
      return 0;
    }
    p = strchr(p, '&');
    if (p) p++;
  }
  out[0] = 0;
  return -1;
}

static void trim(char *s) {
  size_t n = strlen(s), i = 0;
  while (n && (unsigned char)s[n - 1] <= ' ') s[--n] = 0;
  while (s[i] && (unsigned char)s[i] <= ' ') i++;
  if (i) memmove(s, s + i, n - i + 1);
}

/* ------------------------------------------------------------------ */
/* Download, Current Download                                          */
/* ------------------------------------------------------------------ */

/* url: one link, or several (one a line, or with spaces between). name is
 * only used when there is one link. */
static void api_add(int fd, const char *body) {
  char *urls = malloc(REQ_MAX), name[256], err[300], msg[600] = "";
  if (!urls) return;
  param(body, "url", urls, REQ_MAX);
  param(body, "name", name, sizeof(name));
  trim(name);

  char *list[64];
  int n = 0;
  char *save = NULL;
  for (char *t = strtok_r(urls, " \t\r\n", &save); t && n < 64;
       t = strtok_r(NULL, " \t\r\n", &save))
    list[n++] = t;
  if (!n) {
    free(urls);
    reply_msg(fd, 0, "Enter a link first");
    return;
  }
  int added = 0, first_id = -1;
  pthread_mutex_lock(&g_lock);
  int was_busy = dl_busy();
  for (int i = 0; i < n; i++) {
    int id = dl_add(list[i], n == 1 ? name : "", NULL, NULL, err, sizeof(err));
    if (id < 0) {
      if (!msg[0]) snprintf(msg, sizeof(msg), "%s", err);
      continue;
    }
    if (first_id < 0) first_id = id;
    added++;
  }
  pthread_mutex_unlock(&g_lock);
  free(urls);

  cJSON *j = cJSON_CreateObject();
  cJSON_AddBoolToObject(j, "ok", added > 0);
  cJSON_AddNumberToObject(j, "added", added);
  cJSON_AddNumberToObject(j, "id", first_id);
  if (added && n > added)
    snprintf(msg + strlen(msg), sizeof(msg) - strlen(msg),
             " - %d of %d links were added", added, n);
  else if (added)
    snprintf(msg, sizeof(msg), "%s",
             added > 1 ? "Added to the queue"
             : was_busy ? "Added to the queue: it starts after the current one"
                        : "Downloading");
  cJSON_AddStringToObject(j, "msg", msg);
  reply_json(fd, j);
}

/* opens the first link in the console's own web browser */
static void api_open(int fd, const char *body) {
  char url[4096], msg[200];
  param(body, "url", url, sizeof(url));
  trim(url);
  url[strcspn(url, " \t\r\n")] = 0; /* only the first link */
  if (!url[0]) {
    reply_msg(fd, 0, "Enter a link first");
    return;
  }
  if (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8)) {
    reply_msg(fd, 0, "Only http:// and https:// links can be opened");
    return;
  }
  char watch[8], launch[8];
  param(body, "watch", watch, sizeof(watch));    /* on unless watch=0 */
  /* launch=0: the page is in the console's browser and goes to the link
   * itself. Asking the system to open the browser from inside the browser
   * leaves a blank page. */
  param(body, "launch", launch, sizeof(launch));
  /* The watch takes its first look before the page opens: a site that
   * sends the link as soon as it loads (Gofile) would otherwise send it
   * during that look, and it would count as one that was already there. */
  int watching = watch[0] != '0';
  pthread_mutex_lock(&g_lock);
  if (g_set.keep_links) links_add(url, 1);
  if (watching) grab_start(url);
  for (int i = 0; watching && i < 600 && !grab_ready(); i++) { /* 60 s at most */
    pthread_mutex_unlock(&g_lock);
    usleep(100000);
    pthread_mutex_lock(&g_lock);
  }
  pthread_mutex_unlock(&g_lock);

  int ok = 1;
  if (launch[0] == '0')
    snprintf(msg, sizeof(msg), "Opening the link");
  else
    ok = open_browser(url, msg, sizeof(msg)) == 0;
  pthread_mutex_lock(&g_lock);
  if (!ok && watching) grab_stop();
  if (ok && watching)
    snprintf(msg, sizeof(msg), "%s. pskSnag is watching for the download link.",
             launch[0] == '0' ? "Opening the link" : "Opened in the console's browser");
  pthread_mutex_unlock(&g_lock);
  reply_msg(fd, ok, msg);
}

/* for working out problems: the programs running on the console, and the
 * last requests to open the browser */
#ifdef PS5
#include <sys/sysctl.h>
#include <sys/user.h>
typedef struct {
  uint32_t app_id;
  uint64_t unknown1;
  uint32_t app_type;
  char title_id[10];
  char unknown2[0x3c];
} app_info_t;
int sceKernelGetAppInfo(pid_t pid, app_info_t *info);
#endif
static void api_diag(int fd) {
  size_t cap = 256 * 1024, o = 0;
  char *t = malloc(cap);
  if (!t) return;
  o += (size_t)snprintf(t + o, cap - o,
                        "pskSnag %s\n\nReceive buffer of the last connection: %d KB\n\n"
                        "Requests to open the browser:\n",
                        APP_VERSION, g_rcvbuf < 0 ? -1 : g_rcvbuf / 1024);
  open_log_text(t + o, cap - o);
  o = strlen(t);
  o += (size_t)snprintf(t + o, cap - o, "\nPrograms running:\n  pid    app id    title      name\n");
#ifdef PS5
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t sz = 0;
  char *pl = NULL;
  if (sysctl(mib, 4, NULL, &sz, NULL, 0) == 0 && (sz += 16 * sizeof(struct kinfo_proc)) &&
      (pl = malloc(sz)) && sysctl(mib, 4, pl, &sz, NULL, 0) == 0) {
    for (char *p = pl; p < pl + sz && o < cap - 200;) {
      struct kinfo_proc *ki = (struct kinfo_proc *)p;
      if (ki->ki_structsize <= 0) break;
      p += ki->ki_structsize;
      app_info_t ai;
      memset(&ai, 0, sizeof(ai));
      sceKernelGetAppInfo(ki->ki_pid, &ai);
      char tid[11];
      memcpy(tid, ai.title_id, 10);
      tid[10] = 0;
      o += (size_t)snprintf(t + o, cap - o, "  %-6d %08x  %-10s %s\n", ki->ki_pid,
                            ai.app_id, tid, ki->ki_comm);
    }
  } else {
    o += (size_t)snprintf(t + o, cap - o, "  (couldn't list them)\n");
  }
  free(pl);
#else
  o += (size_t)snprintf(t + o, cap - o, "  (only on the PS5)\n");
#endif
  reply(fd, "200 OK", "text/plain; charset=utf-8", t, strlen(t));
  free(t);
}

/* what the link watch did, for working out problems */
static void api_grablog(int fd) {
  size_t len = 0;
  char *t = read_file(DATA_DIR "/grab.log", &len);
  if (!t) {
    reply(fd, "200 OK", "text/plain; charset=utf-8", "Nothing yet\n", 12);
    return;
  }
  reply(fd, "200 OK", "text/plain; charset=utf-8", t, len);
  free(t);
}

static void api_state(int fd) {
  pthread_mutex_lock(&g_lock);
  cJSON *j = dl_state_json();
  cJSON_AddItemToObject(j, "grab", grab_state_json());
  pthread_mutex_unlock(&g_lock);
  cJSON_AddStringToObject(j, "version", APP_VERSION);
  cJSON_AddNumberToObject(j, "now", (double)time(NULL));
  reply_json(fd, j);
}

static void api_job(int fd, const char *body) {
  char id[16], action[16], msg[200];
  param(body, "id", id, sizeof(id));
  param(body, "action", action, sizeof(action));
  pthread_mutex_lock(&g_lock);
  int ok = dl_control(atoi(id), action, msg, sizeof(msg)) == 0;
  pthread_mutex_unlock(&g_lock);
  reply_msg(fd, ok, msg);
}

/* ------------------------------------------------------------------ */
/* History, Download History                                           */
/* ------------------------------------------------------------------ */

static void api_list(int fd, int downloads) {
  pthread_mutex_lock(&g_lock);
  cJSON *a = downloads ? downloads_json() : links_json();
  int keep = g_set.keep_links;
  pthread_mutex_unlock(&g_lock);
  cJSON *j = cJSON_CreateObject();
  cJSON_AddItemToObject(j, "items", a);
  cJSON_AddBoolToObject(j, "keep_links", keep);
  cJSON_AddNumberToObject(j, "now", (double)time(NULL));
  reply_json(fd, j);
}

static void api_history(int fd, const char *body) {
  char action[16], url[4200];
  param(body, "action", action, sizeof(action));
  param(body, "url", url, sizeof(url));
  int ok = 1;
  const char *msg = "";
  pthread_mutex_lock(&g_lock);
  /* a link and what it downloaded go together */
  if (!strcmp(action, "remove")) {
    int a = links_remove(url) == 0, b = downloads_remove_link(url) > 0;
    ok = a || b;
    msg = ok ? "Removed" : "It's not in the list";
  } else if (!strcmp(action, "clear")) {
    links_clear();
    downloads_clear();
    msg = "History cleared (the files are kept)";
  } else {
    ok = 0;
    msg = "Unknown action";
  }
  pthread_mutex_unlock(&g_lock);
  reply_msg(fd, ok, msg);
}

static void api_downloads(int fd, const char *body) {
  char action[16], id[16], msg[1200] = "";
  param(body, "action", action, sizeof(action));
  param(body, "id", id, sizeof(id));
  int ok = 1;
  pthread_mutex_lock(&g_lock);
  if (!strcmp(action, "remove")) {
    ok = downloads_remove(atoi(id)) == 0;
    snprintf(msg, sizeof(msg), ok ? "Removed from the list" : "It's not in the list");
  } else if (!strcmp(action, "delete")) {
    ok = downloads_delete_file(atoi(id), msg, sizeof(msg)) == 0;
  } else if (!strcmp(action, "clear")) {
    downloads_clear();
    snprintf(msg, sizeof(msg), "Download History cleared (the files are kept)");
  } else {
    ok = 0;
    snprintf(msg, sizeof(msg), "Unknown action");
  }
  pthread_mutex_unlock(&g_lock);
  reply_msg(fd, ok, msg);
}

/* ------------------------------------------------------------------ */
/* Settings                                                            */
/* ------------------------------------------------------------------ */

/* Folders offered in Settings. The USB ones only show when a drive is in. */
static const struct {
  const char *path, *needs, *label;
} PRESETS[] = {
    {FS_ROOT "/data/snag/downloads", NULL, "Internal storage (pskSnag's folder)"},
    {FS_ROOT "/data/downloads", NULL, "Internal storage (/data/downloads)"},
    {FS_ROOT "/mnt/usb0/Snag", FS_ROOT "/mnt/usb0", "USB drive 1"},
    {FS_ROOT "/mnt/usb1/Snag", FS_ROOT "/mnt/usb1", "USB drive 2"},
    {FS_ROOT "/mnt/ext0/Snag", FS_ROOT "/mnt/ext0", "Extended storage"},
};

static void api_settings_get(int fd) {
  cJSON *j = cJSON_CreateObject(), *p = cJSON_CreateArray();
  pthread_mutex_lock(&g_lock);
  settings_t s = g_set;
  cJSON_AddStringToObject(j, "icon_state", g_icon_state);
  pthread_mutex_unlock(&g_lock);
  cJSON_AddStringToObject(j, "save_dir", s.save_dir);
  cJSON_AddNumberToObject(j, "if_exists", s.if_exists);
  cJSON_AddNumberToObject(j, "retries", s.retries);
  cJSON_AddBoolToObject(j, "notify", s.notify);
  cJSON_AddBoolToObject(j, "keep_links", s.keep_links);
  cJSON_AddBoolToObject(j, "home_icon", s.home_icon);
  cJSON_AddNumberToObject(j, "free", (double)free_space(s.save_dir));
  for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
    struct stat st;
    if (PRESETS[i].needs && stat(PRESETS[i].needs, &st) != 0) continue;
    cJSON *e = cJSON_CreateObject();
    cJSON_AddStringToObject(e, "path", PRESETS[i].path);
    cJSON_AddStringToObject(e, "label", PRESETS[i].label);
    cJSON_AddItemToArray(p, e);
  }
  cJSON_AddItemToObject(j, "presets", p);
  cJSON_AddStringToObject(j, "version", APP_VERSION);
  cJSON_AddNumberToObject(j, "port", SERVER_PORT);
  cJSON_AddStringToObject(j, "data_dir", DATA_DIR);
  reply_json(fd, j);
}

/* Can files be made in dir? Makes it if needed. 0, or -1 with msg set. */
static int check_folder(const char *dir, char *msg, size_t msgsz) {
  if (dir[0] != '/' && strncmp(dir, FS_ROOT "/", strlen(FS_ROOT) + 1)) {
    snprintf(msg, msgsz, "The folder must be a full path, starting with /");
    return -1;
  }
  if (strstr(dir, "/../") || strstr(dir, "/./") ||
      (strlen(dir) >= 3 && !strcmp(dir + strlen(dir) - 3, "/.."))) {
    snprintf(msg, msgsz, "The folder can't contain . or ..");
    return -1;
  }
  if (make_save_dir(dir, msg, msgsz) != 0) return -1;
  char test[600];
  snprintf(test, sizeof(test), "%s/.snag-write-test", dir);
  if (write_file(test, "ok", 2) != 0) {
    snprintf(msg, msgsz, "Files can't be saved in %s (%s)", dir, strerror(errno));
    return -1;
  }
  unlink(test);
  return 0;
}

static void api_settings_set(int fd, const char *body) {
  char v[600], msg[300] = "Saved";
  int ok = 1;
  pthread_mutex_lock(&g_lock);
  if (param(body, "save_dir", v, sizeof(v)) == 0) {
    trim(v);
    size_t n = strlen(v);
    while (n > 1 && v[n - 1] == '/') v[--n] = 0;
    if (check_folder(v, msg, sizeof(msg)) == 0) {
      snprintf(g_set.save_dir, sizeof(g_set.save_dir), "%s", v);
      snprintf(msg, sizeof(msg), "New downloads go to %s", v);
    } else {
      ok = 0;
    }
  }
  if (param(body, "if_exists", v, sizeof(v)) == 0) {
    int x = atoi(v);
    if (x >= 0 && x <= EXIST_SKIP) g_set.if_exists = x;
  }
  if (param(body, "retries", v, sizeof(v)) == 0) {
    int x = atoi(v);
    if (x >= 0 && x <= 20) g_set.retries = x;
  }
  if (param(body, "notify", v, sizeof(v)) == 0) g_set.notify = atoi(v) != 0;
  if (param(body, "keep_links", v, sizeof(v)) == 0) g_set.keep_links = atoi(v) != 0;
  if (param(body, "home_icon", v, sizeof(v)) == 0) {
    int on = atoi(v) != 0;
    g_set.home_icon = on;
    ok = (on ? home_icon_install(msg, sizeof(msg), 1)
             : home_icon_remove(msg, sizeof(msg))) == 0;
    snprintf(g_icon_state, sizeof(g_icon_state), "%s", ok ? msg : "");
  }
  save_settings();
  pthread_mutex_unlock(&g_lock);
  reply_msg(fd, ok, msg);
}

/* ------------------------------------------------------------------ */
/* The server                                                          */
/* ------------------------------------------------------------------ */

static void handle_client(int fd) {
  char *req = malloc(REQ_MAX + 1);
  if (!req) return;
  struct timeval tv = {10, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

  /* the headers, then a POST's body */
  size_t len = 0;
  int hl = -1;
  while (len < REQ_MAX) {
    ssize_t n = recv(fd, req + len, REQ_MAX - len, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    len += (size_t)n;
    req[len] = 0;
    char *e = strstr(req, "\r\n\r\n");
    if (e) {
      hl = (int)(e - req) + 4;
      break;
    }
  }
  if (hl < 0) {
    free(req);
    return;
  }
  char method[8] = "", target[2048] = "";
  sscanf(req, "%7s %2047s", method, target);
  if (!strcmp(method, "POST")) {
    char cl[24];
    size_t want = get_header(req, "Content-Length", cl, sizeof(cl)) == 0 ? (size_t)atol(cl) : 0;
    if (want > REQ_MAX - (size_t)hl) want = REQ_MAX - (size_t)hl;
    while (len - (size_t)hl < want) {
      ssize_t n = recv(fd, req + len, (size_t)hl + want - len, 0);
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) break;
      len += (size_t)n;
    }
    req[len] = 0;
  }
  const char *body = req + hl;
  char *q = strchr(target, '?');
  if (q) *q++ = 0;

  if (!strcmp(method, "GET")) {
    if (!strcmp(target, "/") || !strcmp(target, "/index.html"))
      reply(fd, "200 OK", "text/html; charset=utf-8", ui_html, ui_html_len);
    else if (!strcmp(target, "/icon.png") || !strcmp(target, "/favicon.ico"))
      reply(fd, "200 OK", "image/png", icon0_png, icon0_png_len);
    else if (!strcmp(target, "/api/state"))
      api_state(fd);
    else if (!strcmp(target, "/api/history"))
      api_list(fd, 0);
    else if (!strcmp(target, "/api/downloads"))
      api_list(fd, 1);
    else if (!strcmp(target, "/api/settings"))
      api_settings_get(fd);
    else if (!strcmp(target, "/api/grablog"))
      api_grablog(fd);
    else if (!strcmp(target, "/api/diag"))
      api_diag(fd);
    else if (!strcmp(target, "/add") && q) { /* handy for bookmarks */
      api_add(fd, q);
    } else
      reply(fd, "404 Not Found", "text/plain", "Not found\n", 10);
  } else if (!strcmp(method, "POST")) {
    if (!strcmp(target, "/api/add"))
      api_add(fd, body);
    else if (!strcmp(target, "/api/open"))
      api_open(fd, body);
    else if (!strcmp(target, "/api/grab/stop")) {
      pthread_mutex_lock(&g_lock);
      grab_stop();
      pthread_mutex_unlock(&g_lock);
      reply_msg(fd, 1, "Stopped watching");
    }
    else if (!strcmp(target, "/api/job"))
      api_job(fd, body);
    else if (!strcmp(target, "/api/history"))
      api_history(fd, body);
    else if (!strcmp(target, "/api/downloads"))
      api_downloads(fd, body);
    else if (!strcmp(target, "/api/settings"))
      api_settings_set(fd, body);
    else if (!strcmp(target, "/api/quit")) {
      reply_msg(fd, 1, "pskSnag has stopped. Load the payload again to start it.");
      shutdown(fd, SHUT_WR);
      notify("pskSnag stopped");
      usleep(300000);
      exit(0);
    } else
      reply(fd, "404 Not Found", "text/plain", "Not found\n", 10);
  } else {
    reply(fd, "405 Method Not Allowed", "text/plain", "", 0);
  }
  free(req);
}

static void *client_thread(void *arg) {
  int fd = (int)(intptr_t)arg;
  handle_client(fd);
  close(fd);
  return NULL;
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  store_init();

  int srv = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_addr.s_addr = htonl(INADDR_ANY);
  sa.sin_port = htons(SERVER_PORT);
  if (srv < 0 || bind(srv, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
      listen(srv, 16) != 0) {
    notify("pskSnag: port %d is in use - is pskSnag already running?", SERVER_PORT);
    return 1;
  }

  if (net_init() != 0) notify("pskSnag: %s (http:// links still work)", net_tls_error());
  dl_init();
  notify("pskSnag v%s is ready\nOpen it from the home screen, or http://<PS5 address>:%d",
         APP_VERSION, SERVER_PORT);
  home_icon_start();

  for (;;) {
    int c = accept(srv, NULL, NULL);
    if (c < 0) {
      if (errno != EINTR) usleep(100000);
      continue;
    }
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, client_thread, (void *)(intptr_t)c) != 0) {
      handle_client(c);
      close(c);
    }
    pthread_attr_destroy(&at);
  }
}
