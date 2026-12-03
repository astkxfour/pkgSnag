/* SPDX-License-Identifier: MIT
 * pskSnag - small helpers */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "app.h"
#include "net.h"

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

#ifdef PS5
typedef struct notify_request {
  char useless1[45];
  char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);
#endif

void notify(const char *fmt, ...) {
  char buf[3000];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  printf("[snag] %s\n", buf);
  fflush(stdout);
#ifdef PS5
  notify_request_t req;
  memset(&req, 0, sizeof(req));
  strncpy(req.message, buf, sizeof(req.message) - 1);
  sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
#endif
}

/* opens url in the console's web browser. 0, or -1 with msg set */
#ifdef PS5
int sceUserServiceInitialize(void *);
int sceSystemServiceLaunchWebBrowser(const char *uri, void *param);
#endif
/* the last few requests to open the browser, for /api/diag */
#define OPEN_LOG 20
static struct {
  time_t t;
  int r;
  char url[200];
} g_open_log[OPEN_LOG];
static int g_open_n;
static pthread_mutex_t g_open_lock = PTHREAD_MUTEX_INITIALIZER;

static void log_open(const char *url, int r) {
  pthread_mutex_lock(&g_open_lock);
  int i = g_open_n++ % OPEN_LOG;
  g_open_log[i].t = time(NULL);
  g_open_log[i].r = r;
  snprintf(g_open_log[i].url, sizeof(g_open_log[i].url), "%s", url);
  pthread_mutex_unlock(&g_open_lock);
}

void open_log_text(char *out, size_t sz) {
  size_t o = 0;
  out[0] = 0;
  pthread_mutex_lock(&g_open_lock);
  int first = g_open_n > OPEN_LOG ? g_open_n - OPEN_LOG : 0;
  for (int k = first; k < g_open_n && o < sz; k++) {
    int i = k % OPEN_LOG;
    struct tm tm;
    localtime_r(&g_open_log[i].t, &tm);
    o += (size_t)snprintf(out + o, sz - o, "%02d:%02d:%02d  result 0x%08x  %s\n",
                          tm.tm_hour, tm.tm_min, tm.tm_sec,
                          (unsigned)g_open_log[i].r, g_open_log[i].url);
  }
  pthread_mutex_unlock(&g_open_lock);
  if (!g_open_n) snprintf(out, sz, "(none yet)\n");
}

int open_browser(const char *url, char *msg, size_t msgsz) {
#ifdef PS5
  static int user_ready;
  if (!user_ready) {
    sceUserServiceInitialize(0); /* fails harmlessly if already done */
    user_ready = 1;
  }
  int r = sceSystemServiceLaunchWebBrowser(url, 0);
  log_open(url, r);
  if (r != 0) {
    snprintf(msg, msgsz, "The console's browser didn't open (error 0x%08x)",
             (unsigned)r);
    return -1;
  }
#else
  log_open(url, 0);
  printf("[snag] would open in the browser: %s\n", url);
  fflush(stdout);
#endif
  snprintf(msg, msgsz, "Opened in the console's browser");
  return 0;
}

double now_s(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

int mkdirs(const char *path) {
  char tmp[1024];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 1; *p; p++)
    if (*p == '/') {
      *p = 0;
      mkdir(tmp, 0777);
      *p = '/';
    }
  if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return -1;
  struct stat st;
  return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : -1;
}

int make_save_dir(const char *dir, char *msg, size_t msgsz) {
  struct stat st;
  if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
  /* the whole path only inside /data: a drive that isn't plugged in must
   * not turn into a folder of that name on the console's own storage */
  const char *data = FS_ROOT "/data/";
  if (!strncmp(dir, data, strlen(data))) {
    if (mkdirs(dir) == 0) return 0;
  } else {
    char parent[600];
    snprintf(parent, sizeof(parent), "%s", dir);
    char *sl = strrchr(parent, '/');
    if (sl && sl != parent) *sl = 0;
    if (stat(parent, &st) != 0 || !S_ISDIR(st.st_mode)) {
      snprintf(msg, msgsz, "%s isn't there - is the drive plugged in?", parent);
      return -1;
    }
    if (mkdir(dir, 0777) == 0 || errno == EEXIST) return 0;
  }
  snprintf(msg, msgsz, "Couldn't make the folder %s (%s)", dir, strerror(errno));
  return -1;
}

char *read_file(const char *path, size_t *len) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return NULL;
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size > 64 * 1024 * 1024) {
    close(fd);
    return NULL;
  }
  char *b = malloc((size_t)st.st_size + 1);
  size_t n = 0;
  while (b && n < (size_t)st.st_size) {
    ssize_t r = read(fd, b + n, (size_t)st.st_size - n);
    if (r <= 0) break;
    n += (size_t)r;
  }
  close(fd);
  if (!b) return NULL;
  b[n] = 0;
  if (len) *len = n;
  return b;
}

int write_file(const char *path, const void *data, size_t len) {
  char tmp[1100];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) return -1;
  int ok = write_all(fd, data, len) == 0;
  if (close(fd) != 0) ok = 0;
  if (!ok || rename(tmp, path) != 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}

long long free_space(const char *path) {
  struct statfs s;
  if (statfs(path, &s) != 0) return -1;
  return (long long)s.f_bavail * (long long)s.f_bsize;
}

void sanitize_filename(char *name) {
  for (char *p = name; *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
        c == '"' || c == '<' || c == '>' || c == '|' || c < 32)
      *p = '_';
  }
  /* no leading dots or spaces (hidden or odd names), no trailing spaces */
  size_t lead = strspn(name, ". ");
  if (lead) memmove(name, name + lead, strlen(name + lead) + 1);
  size_t n = strlen(name);
  while (n && (name[n - 1] == ' ' || name[n - 1] == '.')) name[--n] = 0;
  if (!name[0]) strcpy(name, "download");
  /* room for " (99).part" on a 255-byte file system name */
  if (strlen(name) > 200) {
    char *dot = strrchr(name, '.');
    size_t el = dot ? strlen(dot) : 0;
    if (el > 20) el = 0;
    memmove(name + 200 - el, dot && el ? dot : name + 200, el + 1);
    name[200] = 0;
  }
}

static int hexval(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

void url_decode(char *s, int form) {
  char *o = s;
  while (*s) {
    if (*s == '%' && hexval(s[1]) >= 0 && hexval(s[2]) >= 0) {
      *o++ = (char)(hexval(s[1]) * 16 + hexval(s[2]));
      s += 3;
    } else if (form && *s == '+') {
      *o++ = ' ';
      s++;
    } else {
      *o++ = *s++;
    }
  }
  *o = 0;
}
