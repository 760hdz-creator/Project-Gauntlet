#pragma once
/* Live settings (rsettings.c): rs_set changes a GT_* setting while the game runs and saves it to settings.ini. */
extern int g_rs_gen;   /* bumped by every rs_set: cached readers read their variable again when it changes */
const char *rs_get(const char *key);              /* the current value, "" when unset */
void rs_set(const char *key, const char *val);    /* val "" = default (the key is removed) */
#include <stddef.h>
void rs_ini_get(const char *section, const char *key, char *out, size_t cap);   /* settings.ini [section] key, "" if missing */
