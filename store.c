/* SPDX-License-Identifier: MIT
 * pkgSnag - settings and the two lists that make up History:
 *   the links that were entered (links.json)
 *   every download that ended, and how (downloads.json); one caught from a
 *   page (Open in Browser) notes that page in "from"
 * The page shows each link with its downloads. Both live in memory and are
 * written to DATA_DIR whenever they change.
 */
#include "store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"

#define SETTINGS_FILE DATA_DIR "/settings.json"
#define LINKS_FILE DATA_DIR "/links.json"
#define DOWNLOADS_FILE DATA_DIR "/downloads.json"
#define MAX_LINKS 200
#define MAX_DOWNLOADS 300

settings_t g_set;
static cJSON *g_links;     /* newest first */
static cJSON *g_downloads; /* newest first */
static int g_next_dl_id = 1;

static cJSON *load_json(const char *path) {
  size_t len;
  char *s = read_file(path, &len);
  cJSON *j = s ? cJSON_Parse(s) : NULL;
  free(s);
  return j;
}

static void save_json(const char *path, cJSON *j) {
  char *s = cJSON_PrintUnformatted(j);
  if (!s) return;
  if (write_file(path, s, strlen(s)) != 0)
    fprintf(stderr, "[snag] couldn't save %s: %s\n", path, strerror(errno));
  free(s);
}

static int jint(cJSON *o, const char *k, int def) {
  cJSON *v = cJSON_GetObjectItem(o, k);
  return cJSON_IsNumber(v) ? v->valueint : cJSON_IsBool(v) ? cJSON_IsTrue(v) : def;
}

/* ------------------------------------------------------------------ */
/* Settings                                                            */
/* ------------------------------------------------------------------ */

void save_settings(void) {
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "save_dir", g_set.save_dir);
  cJSON_AddNumberToObject(o, "if_exists", g_set.if_exists);
  cJSON_AddNumberToObject(o, "retries", g_set.retries);
  cJSON_AddBoolToObject(o, "notify", g_set.notify);
  cJSON_AddBoolToObject(o, "keep_links", g_set.keep_links);
  cJSON_AddBoolToObject(o, "home_icon", g_set.home_icon);
  cJSON_AddBoolToObject(o, "icon_done", g_set.icon_done);
  cJSON_AddBoolToObject(o, "icon_trying", g_set.icon_trying);
  save_json(SETTINGS_FILE, o);
  cJSON_Delete(o);
}

void store_init(void) {
  mkdirs(DATA_DIR);
  memset(&g_set, 0, sizeof(g_set));
  snprintf(g_set.save_dir, sizeof(g_set.save_dir), "%s", DEFAULT_SAVE_DIR);
  g_set.retries = 3;
  g_set.notify = 1;
  g_set.keep_links = 1;
  g_set.home_icon = 1;

  cJSON *o = load_json(SETTINGS_FILE);
  if (o) {
    cJSON *d = cJSON_GetObjectItem(o, "save_dir");
    if (cJSON_IsString(d) && d->valuestring[0] == '/')
      snprintf(g_set.save_dir, sizeof(g_set.save_dir), "%s", d->valuestring);
    g_set.if_exists = jint(o, "if_exists", g_set.if_exists);
    if (g_set.if_exists < 0 || g_set.if_exists > EXIST_SKIP) g_set.if_exists = 0;
    g_set.retries = jint(o, "retries", g_set.retries);
    if (g_set.retries < 0 || g_set.retries > 20) g_set.retries = 3;
    g_set.notify = jint(o, "notify", g_set.notify);
    g_set.keep_links = jint(o, "keep_links", g_set.keep_links);
    g_set.home_icon = jint(o, "home_icon", g_set.home_icon);
    g_set.icon_done = jint(o, "icon_done", 0);
    g_set.icon_trying = jint(o, "icon_trying", 0);
    cJSON_Delete(o);
  }

  char why[300];
  if (!strncmp(g_set.save_dir, FS_ROOT "/data/", strlen(FS_ROOT "/data/")))
    make_save_dir(g_set.save_dir, why, sizeof(why));

  g_links = load_json(LINKS_FILE);
  if (!cJSON_IsArray(g_links)) {
    cJSON_Delete(g_links);
    g_links = cJSON_CreateArray();
  }
  g_downloads = load_json(DOWNLOADS_FILE);
  if (!cJSON_IsArray(g_downloads)) {
    cJSON_Delete(g_downloads);
    g_downloads = cJSON_CreateArray();
  }
  cJSON *e;
  cJSON_ArrayForEach(e, g_downloads) {
    int id = jint(e, "id", 0);
    if (id >= g_next_dl_id) g_next_dl_id = id + 1;
  }
}

/* ------------------------------------------------------------------ */
/* History: links                                                      */
/* ------------------------------------------------------------------ */

static cJSON *take_link(const char *url) {
  int i = 0;
  cJSON *e;
  cJSON_ArrayForEach(e, g_links) {
    cJSON *u = cJSON_GetObjectItem(e, "url");
    if (cJSON_IsString(u) && !strcmp(u->valuestring, url))
      return cJSON_DetachItemFromArray(g_links, i);
    i++;
  }
  return NULL;
}

void links_add(const char *url, int page) {
  cJSON *e = take_link(url); /* the same link again moves to the top */
  int times = e ? jint(e, "times", 1) + 1 : 1;
  if (e && jint(e, "page", 0)) page = 1; /* once a page, always a page */
  cJSON_Delete(e);
  e = cJSON_CreateObject();
  cJSON_AddStringToObject(e, "url", url);
  cJSON_AddNumberToObject(e, "time", (double)time(NULL));
  cJSON_AddNumberToObject(e, "times", times);
  if (page) cJSON_AddBoolToObject(e, "page", 1);
  cJSON_InsertItemInArray(g_links, 0, e);
  while (cJSON_GetArraySize(g_links) > MAX_LINKS)
    cJSON_DeleteItemFromArray(g_links, cJSON_GetArraySize(g_links) - 1);
  save_json(LINKS_FILE, g_links);
}

int links_remove(const char *url) {
  cJSON *e = take_link(url);
  if (!e) return -1;
  cJSON_Delete(e);
  save_json(LINKS_FILE, g_links);
  return 0;
}

void links_clear(void) {
  cJSON_Delete(g_links);
  g_links = cJSON_CreateArray();
  save_json(LINKS_FILE, g_links);
}

cJSON *links_json(void) { return cJSON_Duplicate(g_links, 1); }

/* ------------------------------------------------------------------ */
/* Download History                                                    */
/* ------------------------------------------------------------------ */

void downloads_add(const char *url, const char *from, const char *name, const char *path,
                   const char *status, const char *error, long long size,
                   time_t added, time_t finished, double secs) {
  cJSON *e = cJSON_CreateObject();
  cJSON_AddNumberToObject(e, "id", g_next_dl_id++);
  cJSON_AddStringToObject(e, "url", url);
  if (from && from[0]) cJSON_AddStringToObject(e, "from", from);
  cJSON_AddStringToObject(e, "name", name);
  cJSON_AddStringToObject(e, "path", path);
  cJSON_AddStringToObject(e, "status", status);
  cJSON_AddStringToObject(e, "error", error);
  cJSON_AddNumberToObject(e, "size", (double)size);
  cJSON_AddNumberToObject(e, "added", (double)added);
  cJSON_AddNumberToObject(e, "finished", (double)finished);
  cJSON_AddNumberToObject(e, "secs", secs);
  cJSON_InsertItemInArray(g_downloads, 0, e);
  while (cJSON_GetArraySize(g_downloads) > MAX_DOWNLOADS)
    cJSON_DeleteItemFromArray(g_downloads, cJSON_GetArraySize(g_downloads) - 1);
  save_json(DOWNLOADS_FILE, g_downloads);
}

static int find_download(int id) {
  int i = 0;
  cJSON *e;
  cJSON_ArrayForEach(e, g_downloads) {
    if (jint(e, "id", 0) == id) return i;
    i++;
  }
  return -1;
}

int downloads_remove(int id) {
  int i = find_download(id);
  if (i < 0) return -1;
  cJSON_DeleteItemFromArray(g_downloads, i);
  save_json(DOWNLOADS_FILE, g_downloads);
  return 0;
}

/* the downloads of url (its own, or caught from it). Returns how many. */
int downloads_remove_link(const char *url) {
  int n = 0;
  for (int i = cJSON_GetArraySize(g_downloads) - 1; i >= 0; i--) {
    cJSON *e = cJSON_GetArrayItem(g_downloads, i);
    cJSON *u = cJSON_GetObjectItem(e, "url"), *f = cJSON_GetObjectItem(e, "from");
    if ((cJSON_IsString(u) && !strcmp(u->valuestring, url)) ||
        (cJSON_IsString(f) && !strcmp(f->valuestring, url))) {
      cJSON_DeleteItemFromArray(g_downloads, i);
      n++;
    }
  }
  if (n) save_json(DOWNLOADS_FILE, g_downloads);
  return n;
}

void downloads_clear(void) {
  cJSON_Delete(g_downloads);
  g_downloads = cJSON_CreateArray();
  save_json(DOWNLOADS_FILE, g_downloads);
}

/* Only a file pkgSnag saved and still lists can be deleted this way. */
int downloads_delete_file(int id, char *msg, size_t msgsz) {
  int i = find_download(id);
  cJSON *e = i < 0 ? NULL : cJSON_GetArrayItem(g_downloads, i);
  cJSON *p = e ? cJSON_GetObjectItem(e, "path") : NULL;
  cJSON *st = e ? cJSON_GetObjectItem(e, "status") : NULL;
  if (!cJSON_IsString(p) || !p->valuestring[0] || !cJSON_IsString(st) ||
      strcmp(st->valuestring, "done")) {
    snprintf(msg, msgsz, "There's no file to delete for that one");
    return -1;
  }
  if (unlink(p->valuestring) != 0 && errno != ENOENT) {
    snprintf(msg, msgsz, "Couldn't delete it (%s)", strerror(errno));
    return -1;
  }
  cJSON_ReplaceItemInObject(e, "status", cJSON_CreateString("deleted"));
  save_json(DOWNLOADS_FILE, g_downloads);
  snprintf(msg, msgsz, "Deleted %s", p->valuestring);
  return 0;
}

cJSON *downloads_json(void) {
  cJSON *a = cJSON_Duplicate(g_downloads, 1), *e;
  cJSON_ArrayForEach(e, a) {
    cJSON *p = cJSON_GetObjectItem(e, "path");
    struct stat st;
    int there = cJSON_IsString(p) && p->valuestring[0] &&
                stat(p->valuestring, &st) == 0 && S_ISREG(st.st_mode);
    cJSON_AddBoolToObject(e, "exists", there);
  }
  return a;
}
