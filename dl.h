/* SPDX-License-Identifier: MIT
 * pkgSnag - the download queue */
#pragma once
#include <stddef.h>

#include "cJSON.h"

/* Starts the worker and brings back downloads that were waiting when pkgSnag
 * last stopped. */
void dl_init(void);

/* Adds a link to the queue. name may be "" (the server's name is used).
 * cookie (NULL or "" = none) is sent with each request for it. from (NULL
 * or "") is the page the link was caught from; History lists it there.
 * Returns the download's number, or -1 with err set. Caller holds g_lock. */
int dl_add(const char *url, const char *name, const char *cookie,
           const char *from, char *err, size_t errsz);

/* pause / resume / stop (a running one) / remove (a waiting one) / top
 * (a waiting one goes next) / dismiss (clears the card of the one that
 * ended; id is ignored). Returns 0, or -1 with msg set. Caller holds
 * g_lock. */
int dl_control(int id, const char *action, char *msg, size_t msgsz);

/* {"current":..., "queue":[...], "last":...} Caller holds g_lock. */
cJSON *dl_state_json(void);

/* a download is running or waiting */
int dl_busy(void);
