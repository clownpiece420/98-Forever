/*
 * bios_logs.h - Bounded Log Viewer (64 KB tail, ANSI-stripped) & Virtual Media Scanner
 */
#ifndef CIRNO_BIOS_LOGS_H
#define CIRNO_BIOS_LOGS_H

#include "bios_schema.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BIOS_LOG_TAB_COUNT 5
#define BIOS_MAX_LOG_LINES 512
#define BIOS_LOG_LINE_W    74

#define BIOS_MAX_MEDIA     64

typedef struct {
    char lines[BIOS_MAX_LOG_LINES][BIOS_LOG_LINE_W + 1];
    int  count;
    bool file_found;
    bool truncated;
    char source_path[256];
} bios_log_buf_t;

typedef struct {
    char     path[BIOS_MAX_VAL_LEN];
    char     display[48];   /* Basename for list row */
    uint64_t size_bytes;
} bios_media_entry_t;

typedef struct {
    bios_media_entry_t entries[BIOS_MAX_MEDIA];
    int                count;
} bios_media_list_t;

/* Built-in log tab metadata (0..BIOS_LOG_TAB_COUNT-1) */
const char *bios_log_tab_name(int tab);
const char *bios_log_tab_short_name(int tab);
const char *bios_log_tab_filename(int tab);

/* Read up to last 64 KB of path, strip ANSI escapes/control bytes, wrap to 74 cols */
int bios_log_load_tail(const char *path, bios_log_buf_t *out);

/* Scan regular .iso or .img/.ima/.flp files (max depth 2, no symlinks, strict path check).
 * If roots == NULL or nroots <= 0, scans standard appliance media directories. */
int bios_media_scan(const char *const *roots, int nroots,
                    bios_item_kind_t kind, bios_media_list_t *out);

#endif /* CIRNO_BIOS_LOGS_H */
