/* SPDX-License-Identifier: MIT
 * pkgSnag - catches a download link the console's browser was given */
#pragma once
#include "cJSON.h"

/* starts watching the browser for a download link (stops an older watch).
 * Caller holds g_lock. */
void grab_start(const char *page);
/* Caller holds g_lock. */
void grab_stop(void);
/* the watch has had its first look (or isn't running), so the page can be
 * opened now. Caller holds g_lock. */
int grab_ready(void);
/* {"active","status","found",...} or null. Caller holds g_lock. */
cJSON *grab_state_json(void);
