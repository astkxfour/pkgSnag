/* SPDX-License-Identifier: MIT
 * pkgSnag - settings and the History / Download History lists.
 * Everything here except store_init expects the caller to hold g_lock. */
#pragma once
#include <stddef.h>

#include "cJSON.h"

void store_init(void);

cJSON *links_json(void);
int links_remove(const char *url);
void links_clear(void);

cJSON *downloads_json(void);
int downloads_remove(int id);
int downloads_remove_link(const char *url);
void downloads_clear(void);
int downloads_delete_file(int id, char *msg, size_t msgsz);
