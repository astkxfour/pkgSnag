/* SPDX-License-Identifier: MIT
 * pkgSnag - the home screen icon.
 *
 * A small "app" folder whose param.json has applicationCategoryType 65536
 * and a deeplinkUri: starting it from the home screen opens the console's
 * browser at pkgSnag's page. The system's app installer library is loaded only
 * when it's needed (not linked), so a firmware without it can't stop pkgSnag
 * from starting; the icon is just left out then.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"

#define TITLE_ID "SNAG00001"
#define ICON_DIR APPS_DIR "/" TITLE_ID

#include "icon0_png.h" /* assets/icon.png, built in by the Makefile */

char g_icon_state[200] = "";

#ifdef PS5
#include <ps5/kernel.h> /* kernel_dynlib_handle / kernel_dynlib_resolve */
int sceKernelLoadStartModule(const char *path, size_t argc, const void *argv,
                             uint32_t flags, void *opt, int *res);
int sceKernelDlsym(int handle, const char *symbol, void **addr);
static struct {
  int tried, ok;
  int (*init)(void);
  int (*term)(void);
  int (*install_dir)(const char *, const char *, void *);
  int (*install_all)(void *);
  int (*uninstall)(const char *);
} g_ai;

static int appinst_load(char *why, size_t whysz) {
  if (g_ai.tried) {
    if (!g_ai.ok) snprintf(why, whysz, "This console's app installer isn't available");
    return g_ai.ok ? 0 : -1;
  }
  g_ai.tried = 1;
  int h = sceKernelLoadStartModule("/system/common/lib/libSceAppInstUtil.sprx",
                                   0, NULL, 0, NULL, NULL);
  if (h < 0) {
    snprintf(why, whysz, "This console's app installer couldn't be loaded (0x%08x)",
             (unsigned)h);
    return -1;
  }
  /* by name, else by NID (the system's hashed name) */
  static const struct {
    const char *name, *nid;
    void **fn;
  } want[] = {
      {"sceAppInstUtilInitialize", "540lotO7oHE", (void **)&g_ai.init},
      {"sceAppInstUtilTerminate", "kLLazhNh6d4", (void **)&g_ai.term},
      {"sceAppInstUtilAppInstallTitleDir", "Wudg3Xe3heE", (void **)&g_ai.install_dir},
      {"sceAppInstUtilAppInstallAll", "+scQA5stvjs", (void **)&g_ai.install_all},
      {"sceAppInstUtilAppUnInstall", "Sx4TTyrQccE", (void **)&g_ai.uninstall},
  };
  uint32_t dh = 0;
  int have_dh = kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &dh) == 0;
  for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
    void *f = NULL;
    if (sceKernelDlsym(h, want[i].name, &f) != 0) f = NULL;
    if (!f && have_dh) f = (void *)kernel_dynlib_resolve(-1, dh, want[i].nid);
    *want[i].fn = f;
  }
  if (!g_ai.init || (!g_ai.install_dir && !g_ai.install_all)) {
    snprintf(why, whysz, "This console's app installer is missing what the icon needs");
    return -1;
  }
  g_ai.ok = 1;
  return 0;
}
static int ai_init(void) { return g_ai.init(); }
static int ai_term(void) { return g_ai.term ? g_ai.term() : 0; }
static int ai_install(const char *t, const char *d) {
  return g_ai.install_dir ? g_ai.install_dir(t, d, NULL) : g_ai.install_all(NULL);
}
static int ai_uninstall(const char *t) { return g_ai.uninstall ? g_ai.uninstall(t) : -1; }
#else
/* stand-ins for trying pkgSnag on a Mac/PC */
static int appinst_load(char *why, size_t whysz) {
  (void)why;
  (void)whysz;
  return 0;
}
static int ai_init(void) { return 0; }
static int ai_term(void) { return 0; }
static int ai_install(const char *t, const char *d) {
  printf("[snag] (would add %s from %s to the home screen)\n", t, d);
  return 0;
}
static int ai_uninstall(const char *t) {
  printf("[snag] (would remove %s from the home screen)\n", t);
  return 0;
}
#endif

/* 1 = written, 0 = already the same, -1 = error */
static int write_if_changed(const char *path, const void *data, size_t len) {
  size_t have = 0;
  char *cur = read_file(path, &have);
  int same = cur && have == len && !memcmp(cur, data, len);
  free(cur);
  if (same) return 0;
  return write_file(path, data, len) == 0 ? 1 : -1;
}

int home_icon_install(char *msg, size_t msgsz, int force) {
  char param[1024];
  mkdirs(ICON_DIR "/sce_sys");
  int n = snprintf(param, sizeof(param),
                   "{\n"
                   "  \"titleId\": \"" TITLE_ID "\",\n"
                   "  \"applicationCategoryType\": 65536,\n"
                   "  \"deeplinkUri\": \"http://127.0.0.1:%d/\",\n"
                   "  \"localizedParameters\": {\n"
                   "    \"defaultLanguage\": \"en-US\",\n"
                   "    \"en-US\": { \"titleName\": \"pkgSnag\" }\n"
                   "  }\n"
                   "}\n",
                   SERVER_PORT);
  int c1 = write_if_changed(ICON_DIR "/sce_sys/param.json", param, (size_t)n);
  int c2 = write_if_changed(ICON_DIR "/sce_sys/icon0.png", icon0_png, icon0_png_len);
  if (c1 < 0 || c2 < 0) {
    snprintf(msg, msgsz, "Couldn't write the icon's files (%s)", strerror(errno));
    return -1;
  }
  if (!force && !c1 && !c2 && g_set.icon_done) {
    snprintf(msg, msgsz, "On the home screen");
    return 0;
  }
  if (appinst_load(msg, msgsz) != 0) return -1;
  /* if this crashes, the next start finds the mark and turns the icon off */
  g_set.icon_trying = 1;
  save_settings();
  int r = ai_init();
  if (r == 0) {
    r = ai_install(TITLE_ID, APPS_DIR "/");
    ai_term();
  }
  g_set.icon_trying = 0;
  if (r != 0) {
    save_settings();
    snprintf(msg, msgsz, "The system didn't add the icon (0x%08x)", (unsigned)r);
    return -1;
  }
  g_set.icon_done = 1;
  save_settings();
  snprintf(msg, msgsz, "On the home screen");
  return 0;
}

int home_icon_remove(char *msg, size_t msgsz) {
  int r = appinst_load(msg, msgsz) == 0 ? ai_init() : -1;
  if (r == 0) {
    r = ai_uninstall(TITLE_ID);
    ai_term();
  }
  unlink(ICON_DIR "/sce_sys/param.json");
  unlink(ICON_DIR "/sce_sys/icon0.png");
  rmdir(ICON_DIR "/sce_sys");
  rmdir(ICON_DIR);
  g_set.icon_done = 0;
  save_settings();
  if (r != 0) {
    snprintf(msg, msgsz, "The system didn't remove the icon (0x%08x)", (unsigned)r);
    return -1;
  }
  snprintf(msg, msgsz, "Removed from the home screen");
  return 0;
}

static void *icon_thread(void *arg) {
  (void)arg;
  char msg[200];
  sleep(8); /* let the console settle after the payload loads */
  pthread_mutex_lock(&g_lock);
  if (g_set.icon_trying) {
    /* the last try never came back: it stopped pkgSnag */
    g_set.icon_trying = 0;
    g_set.home_icon = 0;
    save_settings();
    snprintf(g_icon_state, sizeof(g_icon_state),
             "Turned off: adding the icon stopped pkgSnag on this console");
    pthread_mutex_unlock(&g_lock);
    notify("pkgSnag: the home screen icon couldn't be added on this console, so it was turned off");
    return NULL;
  }
  if (!g_set.home_icon) {
    pthread_mutex_unlock(&g_lock);
    return NULL;
  }
  int was = g_set.icon_done;
  int ok = home_icon_install(msg, sizeof(msg), 0) == 0;
  snprintf(g_icon_state, sizeof(g_icon_state), "%s", msg);
  pthread_mutex_unlock(&g_lock);
  if (!ok)
    notify("pkgSnag: %s", msg);
  else if (!was)
    notify("pkgSnag: added to the home screen");
  return NULL;
}

void home_icon_start(void) {
  pthread_t th;
  pthread_attr_t at;
  pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 512 * 1024);
  pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  pthread_create(&th, &at, icon_thread, NULL);
  pthread_attr_destroy(&at);
}
