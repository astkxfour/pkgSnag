/* SPDX-License-Identifier: MIT
 * pkgSnag - things every part of the app shares */
#pragma once
#include <pthread.h>
#include <stddef.h>
#include <time.h>

#ifndef APP_VERSION
#define APP_VERSION "0.0.0-dev" /* the Makefile passes the VERSION file */
#endif
#ifndef SERVER_PORT
#define SERVER_PORT 8892
#endif
/* pkgSnag's own files: settings, the lists, the waiting downloads */
#ifndef DATA_DIR
#define DATA_DIR "/data/snag"
#endif
/* where files go until another folder is picked in Settings */
#ifndef DEFAULT_SAVE_DIR
#define DEFAULT_SAVE_DIR "/data/snag/downloads"
#endif
/* the console's file system as pkgSnag sees it ("" on the PS5) */
#ifndef FS_ROOT
#define FS_ROOT ""
#endif
#ifndef APPS_DIR
#define APPS_DIR "/user/app"
#endif

/* when a file with the same name is already in the folder */
enum { EXIST_RENAME = 0, EXIST_OVERWRITE, EXIST_SKIP };

typedef struct {
  char save_dir[512];
  int if_exists;   /* EXIST_* */
  int retries;     /* tries again after a dropped connection */
  int notify;      /* console notifications when a download ends */
  int keep_links;  /* remember the links entered (History) */
  int home_icon;   /* keep an icon on the home screen */
  int icon_done;   /* the system has the icon */
  int icon_trying; /* set while the system is asked; still set = it crashed */
} settings_t;

/* g_lock guards g_set, the download queue and both history lists */
extern pthread_mutex_t g_lock;
extern settings_t g_set;

void notify(const char *fmt, ...);
void save_settings(void); /* caller holds g_lock */

double now_s(void);
int mkdirs(const char *path);
/* the download folder: made if needed (all of it only under /data). 0, or
 * -1 with msg set */
int make_save_dir(const char *dir, char *msg, size_t msgsz);
/* whole file, NUL-terminated, malloc'd; NULL if it can't be read */
char *read_file(const char *path, size_t *len);
/* written to a temporary file first, so a crash never leaves half a file */
int write_file(const char *path, const void *data, size_t len);
/* free bytes where path is, or -1 */
long long free_space(const char *path);
void sanitize_filename(char *name);
/* opens url in the console's web browser: 0, or -1 with msg set */
int open_browser(const char *url, char *msg, size_t msgsz);
/* the last requests to open the browser and what the console said */
void open_log_text(char *out, size_t sz);
void url_decode(char *s, int form);

/* lists (store.c); callers hold g_lock */
/* page: a web page that was opened in the browser, not a file link */
void links_add(const char *url, int page);
/* from: the page the link was caught from, or "" */
void downloads_add(const char *url, const char *from, const char *name, const char *path,
                   const char *status, const char *error, long long size,
                   time_t added, time_t finished, double secs);

/* home screen icon (icon.c); caller holds g_lock */
int home_icon_install(char *msg, size_t msgsz, int force);
int home_icon_remove(char *msg, size_t msgsz);
void home_icon_start(void);
extern char g_icon_state[200];
