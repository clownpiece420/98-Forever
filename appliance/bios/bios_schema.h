/*
 * bios_schema.h - Declarative CMOS configuration schema & persistence API
 *
 * Single source of truth for all ⑨-BIOS (CIRNO-9) tunables backed by
 * /etc/win98-appliance.conf. Adding a new BIOS setting only requires adding
 * one bios_item_spec_t row in bios_config.c — parsing, validation, defaults,
 * safe defaults, UI navigation, help text, and atomic CMOS save all follow
 * automatically.
 */
#ifndef CIRNO_BIOS_SCHEMA_H
#define CIRNO_BIOS_SCHEMA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BIOS_MAX_OPTIONS   16
#define BIOS_MAX_ITEMS     64
#define BIOS_MAX_KEY_LEN   48
#define BIOS_MAX_VAL_LEN   256

typedef enum {
    BIOS_CAT_BOOT = 0,
    BIOS_CAT_CPU_KVM,
    BIOS_CAT_VIDEO,
    BIOS_CAT_INPUT,
    BIOS_CAT_AUDIO,
    BIOS_CAT_PORTAL,
    BIOS_CAT_COUNT
} bios_cat_t;

typedef enum {
    BIOS_KIND_ENUM = 0,     /* Strict whitelisted enum options[] */
    BIOS_KIND_PATH_ISO,     /* Optional validated local .iso path (empty = ejected) */
    BIOS_KIND_PATH_FLOPPY,  /* Optional validated local .img/.ima/.flp path (empty = ejected) */
} bios_item_kind_t;

typedef struct {
    const char *title;        /* Main menu title */
    const char *short_title;  /* Submenu header badge */
    const char *desc_line1;   /* Bottom 2-line main-menu help */
    const char *desc_line2;
} bios_cat_spec_t;

typedef struct {
    const char *value;        /* Exact value written to /etc/win98-appliance.conf */
    const char *label;        /* Human-readable display label in TUI */
} bios_opt_t;

typedef struct {
    const char      *key;          /* Shell var name, e.g. "WIN98_RAM_MB" */
    const char      *label;        /* Submenu row label (<= 24 chars) */
    bios_cat_t       cat;
    bios_item_kind_t kind;
    int              opt_count;    /* Used for BIOS_KIND_ENUM */
    bios_opt_t       opts[BIOS_MAX_OPTIONS];
    int              default_idx;  /* Load Optimized Defaults */
    int              safe_idx;     /* Load Safe (Stage-2) Defaults */
    const char      *help[6];      /* Right-pane Item Help lines (<= 24 chars each, NULL-terminated) */
} bios_item_spec_t;

typedef struct {
    int  val_idx[BIOS_MAX_ITEMS];   /* Currently selected option index (ENUM) */
    bool present[BIOS_MAX_ITEMS];   /* Was key present in loaded config file? */
    bool custom[BIOS_MAX_ITEMS];    /* Untouched custom value (e.g. /dev/sr1) or active PATH value */
    bool sanitized[BIOS_MAX_ITEMS]; /* Invalid on-disk value was sanitized to default on load */
    bool dirty[BIOS_MAX_ITEMS];     /* Modified relative to loaded/saved baseline */
    char custom_raw[BIOS_MAX_ITEMS][BIOS_MAX_VAL_LEN];
    int  orig_val_idx[BIOS_MAX_ITEMS]; /* Baseline value at load or last save */
    bool orig_custom[BIOS_MAX_ITEMS];
    char orig_custom_raw[BIOS_MAX_ITEMS][BIOS_MAX_VAL_LEN];
    int  load_warnings;             /* Count of invalid/out-of-schema values sanitized on load */
} bios_config_t;

typedef struct {
    int  applied_count;
    int  rejected_count;
    char error_msg[160];
} bios_apply_result_t;

/* Schema inspection */
const bios_cat_spec_t  *bios_get_category(bios_cat_t cat);
int                     bios_item_count(void);
const bios_item_spec_t *bios_get_item(int idx);
int                     bios_find_item_by_key(const char *key);
int                     bios_find_opt_by_value(const bios_item_spec_t *item, const char *val);
int                     bios_items_in_category(bios_cat_t cat, int *out_indices, int max_out);

/* Config lifecycle (pure file paths — fully unit-testable without root) */
void bios_config_init_defaults(bios_config_t *cfg);
void bios_config_load_optimized(bios_config_t *cfg);
void bios_config_load_safe(bios_config_t *cfg);
void bios_config_mark_saved(bios_config_t *cfg);
bool bios_config_is_dirty(const bios_config_t *cfg);
int  bios_config_dirty_count(const bios_config_t *cfg);
void bios_config_set_idx(bios_config_t *cfg, int item_idx, int opt_idx);
bool bios_config_set_path(bios_config_t *cfg, int item_idx, const char *path);
void bios_config_cycle(bios_config_t *cfg, int item_idx, int delta);
const char *bios_config_get_value(const bios_config_t *cfg, int item_idx);
const char *bios_config_get_label(const bios_config_t *cfg, int item_idx);

/* Strict line-preserving load & crash-safe atomic save.
 * Returns 0 on success, negative errno on failure. */
int bios_config_load(bios_config_t *cfg, const char *conf_path);
int bios_config_save_atomic(bios_config_t *cfg, const char *conf_path,
                            char *err_buf, size_t err_sz);

/* Unprivileged-to-root staged handoff:
 * - bios_config_write_staged(): writes ONLY modified/whitelisted KEY="VAL" lines to a 0600 file.
 * - bios_config_apply_staged(): root-side validator that verifies staged_path is a regular
 *   non-symlink file (no O_FOLLOW), validates EVERY key/value strictly against k_bios_items,
 *   rejects unknown keys or unsafe chars, and atomically merges into target_conf_path. */
int bios_config_write_staged(const bios_config_t *cfg, const char *staged_path,
                             char *err_buf, size_t err_sz);
int bios_config_apply_staged(const char *staged_path, const char *target_conf_path,
                             bios_apply_result_t *res);

/* Hygiene & security validation helpers (exposed for tests & media scanner) */
bool bios_value_is_safe(const char *val);
bool bios_path_is_valid_media(const char *path, bios_item_kind_t kind);

#endif /* CIRNO_BIOS_SCHEMA_H */
