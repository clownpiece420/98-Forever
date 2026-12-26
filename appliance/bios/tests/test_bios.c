/*
 * test_bios.c - Comprehensive ASan/UBSan unit test suite for CIRNO-9 (⑨-BIOS)
 *
 * Covers:
 *   1. Schema integrity & shell-safety invariants
 *   2. Line-preserving config parser (quotes, CRLF, comments, duplicates, custom cdrom)
 *   3. Corrupt / shell-injection value sanitization
 *   4. Crash-safe atomic save round-trip & comment/unmanaged-var preservation
 *   5. Optimized & Safe preset persistence
 *   6. Non-destructive error handling on unwritable paths
 *   7. Security hardening of --apply-staged (whitelist, symlink, size, injection)
 *   8. Pure UI state machine navigation, F5/F7, dirty-exit guard, modals, POST delay
 *   9. Escape sequence decoder (DEL/F2/F5/F7/F9/F10/F12/arrows/PgUp/PgDn)
 *  10. 80x25 Award screen layout, 720x400 VGA rasterizer, EPA/emblem sprites & scalers
 */
#define _POSIX_C_SOURCE 200809L

#include "bios_io.h"
#include "bios_schema.h"
#include "bios_sysinfo.h"
#include "bios_ui.h"
#include "bios_vga.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_tests_failed++; \
        return; \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    int before = g_tests_failed; \
    g_tests_run++; \
    fn(); \
    if (g_tests_failed == before) { \
        printf("  [PASS] %s\n", #fn); \
    } else { \
        printf("  [FAIL] %s\n", #fn); \
    } \
} while (0)

static void make_temp_dir(char *out, size_t sz) {
    snprintf(out, sz, "/tmp/cirno-bios-test.XXXXXX");
    char *d = mkdtemp(out);
    if (!d) {
        perror("mkdtemp");
        exit(1);
    }
}

static void write_text(const char *path, const char *txt) {
    FILE *fp = fopen(path, "w");
    if (!fp) { perror(path); exit(1); }
    fputs(txt, fp);
    fclose(fp);
}

static char *read_text(const char *path) {
    FILE *fp = fopen(path, "r");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) { fclose(fp); return NULL; }
    char *buf = calloc((size_t)sz + 1, 1);
    if (!buf) { fclose(fp); return NULL; }
    if (sz > 0) {
        size_t n = fread(buf, 1, (size_t)sz, fp);
        buf[n] = '\0';
    }
    fclose(fp);
    return buf;
}

static bool grid_contains(const bios_grid_t *g, const char *needle) {
    size_t nlen = strlen(needle);
    for (int r = 0; r < BIOS_ROWS; r++) {
        char row[BIOS_COLS + 1];
        for (int c = 0; c < BIOS_COLS; c++) row[c] = (char)g->cells[r][c].ch;
        row[BIOS_COLS] = '\0';
        if (nlen > 0 && strstr(row, needle) != NULL) return true;
    }
    return false;
}

/* ==================== 1. Schema Integrity ==================== */
static void test_schema_integrity(void) {
    int n = bios_item_count();
    CHECK(n >= 20 && n <= BIOS_MAX_ITEMS);

    int cat_totals = 0;
    for (int c = 0; c < BIOS_CAT_COUNT; c++) {
        const bios_cat_spec_t *cs = bios_get_category((bios_cat_t)c);
        CHECK(cs != NULL && cs->title && cs->title[0] != '\0');
        CHECK(cs->short_title && cs->short_title[0] != '\0');
        int idxs[BIOS_MAX_ITEMS];
        int cn = bios_items_in_category((bios_cat_t)c, idxs, BIOS_MAX_ITEMS);
        CHECK(cn >= 1 && cn <= 12); /* Must fit inside 12-row submenu viewport */
        cat_totals += cn;
    }
    CHECK(cat_totals == n);

    for (int i = 0; i < n; i++) {
        const bios_item_spec_t *it = bios_get_item(i);
        CHECK(it != NULL);
        CHECK(it->key && it->key[0] != '\0' && strlen(it->key) < BIOS_MAX_KEY_LEN);
        CHECK(it->label && it->label[0] != '\0' && strlen(it->label) <= 28);
        CHECK(it->opt_count >= 2 && it->opt_count <= BIOS_MAX_OPTIONS);
        CHECK(it->default_idx >= 0 && it->default_idx < it->opt_count);
        CHECK(it->safe_idx >= 0 && it->safe_idx < it->opt_count);
        CHECK(it->help[0] != NULL && it->help[0][0] != '\0');

        /* Unique keys */
        for (int j = i + 1; j < n; j++) {
            CHECK(strcmp(it->key, bios_get_item(j)->key) != 0);
        }
        /* Every option value must be strictly shell-safe */
        for (int oi = 0; oi < it->opt_count; oi++) {
            CHECK(it->opts[oi].value && bios_value_is_safe(it->opts[oi].value));
            CHECK(it->opts[oi].label && it->opts[oi].label[0] != '\0');
        }
    }
}

/* ==================== 2. Parser Formats & Missing File ==================== */
static void test_config_load_missing_and_formats(void) {
    char dir[128], path[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/missing.conf", dir);

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 0);
    CHECK(!bios_config_is_dirty(&cfg));
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "3072") == 0);

    snprintf(path, sizeof(path), "%s/varied.conf", dir);
    write_text(path,
        "# Leading comment\r\n"
        "  WIN98_RAM_MB=\"2048\"  \r\n"
        "WIN98_HPET='on'\n"
        "export WIN98_CPU_MODEL=host-invtsc # inline comment\n"
        "WIN98_DISK_MODE=snapshot\n"
        "WIN98_DISK_MODE=\"persist\"\n"
        "WIN98_HOST_CDROM=\"/dev/sr1\"\n"
        "WIN98_USER=\"test\"\n");

    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HPET")), "on") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_CPU_MODEL")), "host-invtsc") == 0);
    /* Duplicate key: last wins */
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_DISK_MODE")), "persist") == 0);
    /* Custom /dev/sr1 optical path preserved */
    int cd_idx = bios_find_item_by_key("WIN98_HOST_CDROM");
    CHECK(cfg.custom[cd_idx]);
    CHECK(strcmp(bios_config_get_value(&cfg, cd_idx), "/dev/sr1") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 3. Corrupt / Injection Sanitization ==================== */
static void test_config_sanitizes_corrupt_values(void) {
    char dir[128], path[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/bad.conf", dir);

    write_text(path,
        "WIN98_RAM_MB=\"999999\"\n"
        "WIN98_CPU_MODEL=\"$(rm -rf /)\"\n"
        "WIN98_HPET=\"maybe\"\n"
        "WIN98_HOST_CDROM=\"/etc/passwd\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 4);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "3072") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_CPU_MODEL")), "host") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HPET")), "off") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HOST_CDROM")), "auto") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 4. Atomic Save Round-Trip & Preservation ==================== */
static void test_config_save_roundtrip_and_preservation(void) {
    char dir[128], path[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/appliance.conf", dir);

    write_text(path,
        "# User comment must survive\n"
        "WIN98_USER=\"test\"\n"
        "WIN98_RAM_MB=\"3072\"\n"
        "WIN98_RAM_MB=\"1024\"\n"
        "WIN98_HOST_CDROM=\"/dev/sr2\"\n"
        "WIN98_EXTRA_QEMU_ARGS=\"-device foo,bar=1\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "1024") == 0);

    /* Modify keys across all 5 categories, leaving WIN98_HOST_CDROM untouched */
    int i_delay = bios_find_item_by_key("WIN98_BIOS_POST_DELAY");
    int i_ram   = bios_find_item_by_key("WIN98_RAM_MB");
    int i_scsi  = bios_find_item_by_key("WIN98_SCSI_IOTHREAD");
    int i_hz    = bios_find_item_by_key("WIN98_MAX_HOST_HZ");
    int i_spd   = bios_find_item_by_key("WIN98_MOUSE_SPEED");
    int i_dbg   = bios_find_item_by_key("WIN98_DEBUG");

    bios_config_set_idx(&cfg, i_delay, bios_find_opt_by_value(bios_get_item(i_delay), "5"));
    bios_config_set_idx(&cfg, i_ram,   bios_find_opt_by_value(bios_get_item(i_ram),   "2048"));
    bios_config_set_idx(&cfg, i_scsi,  bios_find_opt_by_value(bios_get_item(i_scsi),  "on"));
    bios_config_set_idx(&cfg, i_hz,    bios_find_opt_by_value(bios_get_item(i_hz),    "60"));
    bios_config_set_idx(&cfg, i_spd,   bios_find_opt_by_value(bios_get_item(i_spd),   "-0.30"));
    bios_config_set_idx(&cfg, i_dbg,   bios_find_opt_by_value(bios_get_item(i_dbg),   "1"));
    CHECK(bios_config_dirty_count(&cfg) == 6);

    char err[160] = { 0 };
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);
    CHECK(!bios_config_is_dirty(&cfg));

    char *saved_txt = read_text(path);
    CHECK(saved_txt != NULL);
    CHECK(strstr(saved_txt, "# User comment must survive") != NULL);
    CHECK(strstr(saved_txt, "WIN98_USER=\"test\"") != NULL);
    CHECK(strstr(saved_txt, "WIN98_EXTRA_QEMU_ARGS=\"-device foo,bar=1\"") != NULL);
    CHECK(strstr(saved_txt, "WIN98_HOST_CDROM=\"/dev/sr2\"") != NULL);
    /* Verify WIN98_RAM_MB was deduplicated (only 1 occurrence) */
    char *first = strstr(saved_txt, "WIN98_RAM_MB=");
    CHECK(first != NULL && strstr(first + 1, "WIN98_RAM_MB=") == NULL);
    free(saved_txt);

    /* Reload and verify every setting stuck */
    bios_config_t reloaded;
    CHECK(bios_config_load(&reloaded, path) == 0);
    CHECK(reloaded.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_delay), "5") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_ram),   "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_scsi),  "on") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_hz),    "60") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_spd),   "-0.30") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_dbg),   "1") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, bios_find_item_by_key("WIN98_HOST_CDROM")), "/dev/sr2") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 5. Safe & Optimized Presets ==================== */
static void test_presets_save_and_reload(void) {
    char dir[128], path[256], err[160];
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/presets.conf", dir);

    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_config_load_safe(&cfg);
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);

    bios_config_t r;
    CHECK(bios_config_load(&r, path) == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_RAM_MB")), "512") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_GL_MODE")), "off") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_STAGE3")), "0") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_CPU_MODEL")), "pentium3") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_DEBUG")), "1") == 0);

    bios_config_load_optimized(&r);
    CHECK(bios_config_save_atomic(&r, path, err, sizeof(err)) == 0);
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "3072") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_STAGE3")), "auto") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_MOUSE_ACCEL")), "flat") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 6. Non-Destructive Error Handling ==================== */
static void test_save_error_non_destructive(void) {
    if (geteuid() == 0) return; /* root bypasses 0555 dir perms */
    char dir[128], path[256], err[160] = { 0 };
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/ro.conf", dir);
    write_text(path, "WIN98_RAM_MB=\"3072\"\n");
    CHECK(chmod(dir, 0555) == 0);

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    bios_config_cycle(&cfg, bios_find_item_by_key("WIN98_RAM_MB"), -1);
    int rc = bios_config_save_atomic(&cfg, path, err, sizeof(err));
    CHECK(rc == -EACCES);
    CHECK(err[0] != '\0');
    CHECK(bios_config_is_dirty(&cfg));

    char *after = read_text(path);
    CHECK(after != NULL && strcmp(after, "WIN98_RAM_MB=\"3072\"\n") == 0);
    free(after);

    CHECK(chmod(dir, 0755) == 0);
    unlink(path);
    rmdir(dir);
}

/* ==================== 7. Staged Apply Security Hardening ==================== */
static void test_staged_apply_security(void) {
    char dir[128], target[256], staged[256], evil_link[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(target,    sizeof(target),    "%s/target.conf", dir);
    snprintf(staged,    sizeof(staged),    "%s/staged.conf", dir);
    snprintf(evil_link, sizeof(evil_link), "%s/evil.lnk",    dir);

    write_text(target, "WIN98_USER=\"test\"\nWIN98_RAM_MB=\"3072\"\n");

    /* Valid staged handoff */
    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, target) == 0);
    int i_ram = bios_find_item_by_key("WIN98_RAM_MB");
    int i_usb = bios_find_item_by_key("WIN98_USB_MODE");
    bios_config_set_idx(&cfg, i_ram, bios_find_opt_by_value(bios_get_item(i_ram), "1536"));
    bios_config_set_idx(&cfg, i_usb, bios_find_opt_by_value(bios_get_item(i_usb), "off"));

    char err[160] = { 0 };
    CHECK(bios_config_write_staged(&cfg, staged, err, sizeof(err)) == 0);

    bios_apply_result_t res;
    CHECK(bios_config_apply_staged(staged, target, &res) == 0);
    CHECK(res.applied_count == 2 && res.rejected_count == 0);

    bios_config_t check_cfg;
    CHECK(bios_config_load(&check_cfg, target) == 0);
    CHECK(strcmp(bios_config_get_value(&check_cfg, i_ram), "1536") == 0);
    CHECK(strcmp(bios_config_get_value(&check_cfg, i_usb), "off") == 0);

    /* Attack 1: Unwhitelisted key (privilege escalation attempt) */
    write_text(staged, "WIN98_EXTRA_QEMU_ARGS=\"-evil\"\nWIN98_RAM_MB=\"512\"\n");
    CHECK(bios_config_apply_staged(staged, target, &res) < 0);
    CHECK(res.rejected_count == 1);
    CHECK(bios_config_load(&check_cfg, target) == 0);
    CHECK(strcmp(bios_config_get_value(&check_cfg, i_ram), "1536") == 0); /* Unchanged! */

    /* Attack 2: Invalid enum / shell injection */
    write_text(staged, "WIN98_HPET=\"on;touch /tmp/pwn\"\n");
    CHECK(bios_config_apply_staged(staged, target, &res) < 0);
    CHECK(res.rejected_count == 1);

    /* Attack 3: Symlink refused via O_NOFOLLOW */
    CHECK(symlink(target, evil_link) == 0);
    CHECK(bios_config_apply_staged(evil_link, target, &res) == -ELOOP);

    /* Attack 4: Oversized file (> 16 KB) refused */
    FILE *big = fopen(staged, "w");
    CHECK(big != NULL);
    for (int i = 0; i < 20000; i++) fputc('#', big);
    fclose(big);
    CHECK(bios_config_apply_staged(staged, target, &res) == -EINVAL);

    unlink(evil_link);
    unlink(staged);
    unlink(target);
    rmdir(dir);
}

/* ==================== 8. UI State Machine & Modals ==================== */
static void test_ui_state_machine(void) {
    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    snprintf(sys.cpu_model, sizeof(sys.cpu_model), "Intel Celeron G5905");
    sys.cpu_cores        = 2;
    sys.host_ram_kb      = 8388608ULL;
    sys.guest_ram_kb     = 3145728ULL;
    snprintf(sys.gpu_name, sizeof(sys.gpu_name), "NVIDIA GTX 1080 Ti");
    snprintf(sys.gpu_driver, sizeof(sys.gpu_driver), "nvidia");
    snprintf(sys.build_date, sizeof(sys.build_date), "12/26/2026");
    sys.kvm_ok           = true;
    sys.udmabuf_ok       = true;
    sys.stage3_ready     = true;
    sys.golden_backup_ok = true;

    /* POST timeout & skip */
    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, true);
    CHECK(st.screen == BSCR_POST);
    CHECK(bios_ui_tick(&st, 500) == BACT_NONE);
    CHECK(bios_ui_tick(&st, 1600) == BACT_BOOT); /* 2100ms >= 2000ms default */

    /* POST DEL enters Main Menu */
    bios_ui_init(&st, &cfg, &sys, true);
    CHECK(bios_ui_handle_key(&st, BKEY_DEL) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);

    /* POST wait-for-key boots on any printable key (BKEY_OTHER), not just Space */
    int i_del = bios_find_item_by_key("WIN98_BIOS_POST_DELAY");
    bios_config_set_idx(&cfg, i_del, bios_find_opt_by_value(bios_get_item(i_del), "wait"));
    bios_ui_init(&st, &cfg, &sys, true);
    CHECK(bios_ui_tick(&st, 60000) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_OTHER) == BACT_BOOT);

    /* Main menu clean ESC exits immediately */
    bios_config_init_defaults(&cfg);
    bios_ui_init(&st, &cfg, &sys, false);
    CHECK(st.screen == BSCR_MAIN);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_BOOT);

    /* Navigate to CPU & KVM (row 1), cycle RAM, test F5 restore, edit again, test dirty ESC guard & F10 save */
    bios_ui_init(&st, &cfg, &sys, false);
    CHECK(bios_ui_handle_key(&st, BKEY_DOWN) == BACT_NONE);
    CHECK(st.main_col == 0 && st.main_row == BIOS_CAT_CPU_KVM);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_CATEGORY && st.active_cat == BIOS_CAT_CPU_KVM);

    int i_ram = bios_find_item_by_key("WIN98_RAM_MB");
    CHECK(bios_ui_handle_key(&st, BKEY_MINUS) == BACT_NONE); /* 3072 -> 2560 */
    CHECK(strcmp(bios_config_get_value(&st.cfg, i_ram), "2560") == 0);
    CHECK(bios_config_is_dirty(&st.cfg));

    /* F5 restores previous value */
    CHECK(bios_ui_handle_key(&st, BKEY_F5) == BACT_NONE);
    CHECK(strcmp(bios_config_get_value(&st.cfg, i_ram), "3072") == 0);
    CHECK(!bios_config_is_dirty(&st.cfg));

    /* Edit again, ESC -> Main -> ESC triggers Confirm Discard modal */
    CHECK(bios_ui_handle_key(&st, BKEY_MINUS) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_DISCARD);
    CHECK(bios_ui_handle_key(&st, BKEY_N) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);

    /* F10 opens Confirm Save, Y triggers BACT_SAVE_AND_BOOT */
    CHECK(bios_ui_handle_key(&st, BKEY_F10) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_SAVE);
    CHECK(bios_ui_handle_key(&st, BKEY_Y) == BACT_SAVE_AND_BOOT);

    /* Right column: PC Health & Drop to Shell */
    bios_ui_init(&st, &cfg, &sys, false);
    CHECK(bios_ui_handle_key(&st, BKEY_RIGHT) == BACT_NONE);
    CHECK(st.main_col == 1 && st.main_row == 0);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_HEALTH);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);
    /* Row 3 in right col = Drop to Linux Shell */
    bios_ui_handle_key(&st, BKEY_DOWN);
    bios_ui_handle_key(&st, BKEY_DOWN);
    bios_ui_handle_key(&st, BKEY_DOWN);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_DROP_SHELL);
}

/* ==================== 9. Escape Sequence Parser ==================== */
static void test_escape_sequences(void) {
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[3~", 4) == BKEY_DEL);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1bOQ", 3) == BKEY_F2);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[[B", 4) == BKEY_F2);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[15~", 5) == BKEY_F5);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[18~", 5) == BKEY_F7);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[21~", 5) == BKEY_F10);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[24~", 5) == BKEY_F12);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[A", 3) == BKEY_UP);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[B", 3) == BKEY_DOWN);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[C", 3) == BKEY_RIGHT);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[D", 3) == BKEY_LEFT);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[5~", 4) == BKEY_PGUP);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[6~", 4) == BKEY_PGDN);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b", 1) == BKEY_ESC);
    CHECK(bios_io_parse_seq((const uint8_t *)"\r", 1) == BKEY_ENTER);
    CHECK(bios_io_parse_seq((const uint8_t *)"+", 1) == BKEY_PLUS);
    CHECK(bios_io_parse_seq((const uint8_t *)"-", 1) == BKEY_MINUS);
}

/* ==================== 10. VGA Renderer, Sprites & Scalers ==================== */
static void test_vga_renderer_and_scalers(void) {
    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    snprintf(sys.cpu_model, sizeof(sys.cpu_model), "Intel Celeron G5905");
    sys.cpu_cores        = 2;
    sys.host_ram_kb      = 8388608ULL;
    sys.guest_ram_kb     = 3145728ULL;
    snprintf(sys.gpu_name, sizeof(sys.gpu_name), "NVIDIA GTX 1080 Ti");
    snprintf(sys.gpu_driver, sizeof(sys.gpu_driver), "nvidia");
    snprintf(sys.build_date, sizeof(sys.build_date), "12/26/2026");
    sys.kvm_ok           = true;
    sys.stage3_ready     = true;
    sys.golden_backup_ok = true;

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, true);
    st.post_elapsed_ms = 600u;

    bios_grid_t grid;
    bios_ui_render(&st, &grid);
    CHECK(grid.draw_post_sprites);
    CHECK(grid_contains(&grid, "CIRNO-9 Modular BIOS v9.99PG"));
    CHECK(grid_contains(&grid, "98 Forever + Debian 13 QEMU/KVM"));
    CHECK(grid_contains(&grid, "Baka-Proof Backup(R) On Guard"));
    CHECK(grid_contains(&grid, "Press DEL to enter SETUP"));

    bios_vga_fb_t *vga = calloc(1, sizeof(*vga));
    CHECK(vga != NULL);
    bios_vga_rasterize(&grid, vga);

    /* Verify EPA sprite region (top-right) and emblem (top-left) painted non-black pixels */
    int epa_lit = 0, emb_lit = 0;
    for (int y = 4; y < 88; y++) {
        for (int x = BIOS_VGA_W - 144; x < BIOS_VGA_W - 8; x++) {
            if (vga->pixels[y * BIOS_VGA_W + x] != 0u) epa_lit++;
        }
    }
    for (int y = 2; y < 30; y++) {
        for (int x = 10; x < 34; x++) {
            if (vga->pixels[y * BIOS_VGA_W + x] != 0u) emb_lit++;
        }
    }
    CHECK(epa_lit > 1000);
    CHECK(emb_lit > 200);

    /* Verify Award blue Main Menu & Save modal */
    st.screen = BSCR_CONFIRM_SAVE;
    st.return_screen = BSCR_MAIN;
    bios_ui_render(&st, &grid);
    CHECK(!grid.draw_post_sprites);
    CHECK(grid_contains(&grid, "SAVE to CMOS and EXIT (Y/N)?"));
    bios_vga_rasterize(&grid, vga);

    /* Verify integer nearest-neighbor scaling at 1600x1200 (32bpp), 1024x768 (16bpp), and 640x480 (downscale) */
    const int modes[3][3] = { { 1600, 1200, 32 }, { 1024, 768, 16 }, { 640, 480, 32 } };
    for (int m = 0; m < 3; m++) {
        int w = modes[m][0], h = modes[m][1], bpp = modes[m][2];
        size_t stride = (size_t)w * (size_t)(bpp / 8);
        uint8_t *buf = calloc((size_t)h, stride);
        CHECK(buf != NULL);
        bios_fb_target_t dst = {
            .base = buf, .width = w, .height = h,
            .stride_bytes = (int)stride, .bpp = bpp,
            .r_off = 16, .g_off = 8, .b_off = 0,
        };
        bios_vga_present_to_target(vga, &dst);
        /* Center pixel must be non-black (Award blue or modal) */
        size_t mid = (size_t)(h / 2) * stride + (size_t)(w / 2) * (size_t)(bpp / 8);
        uint32_t sample = (bpp == 32) ? *(uint32_t *)(buf + mid) : *(uint16_t *)(buf + mid);
        CHECK(sample != 0u);
        free(buf);
    }

    free(vga);
}

/* ==================== 11. Unmodified Duplicate Key Keeps Last (Bash Last-Wins) ==================== */
static void test_unmodified_duplicate_preserves_last(void) {
    char dir[128], path[256], err[160] = { 0 };
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/dup.conf", dir);
    write_text(path,
        "WIN98_RAM_MB=\"3072\"\n"
        "WIN98_DEBUG=\"0\"\n"
        "WIN98_RAM_MB=\"1024\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    int i_ram = bios_find_item_by_key("WIN98_RAM_MB");
    int i_dbg = bios_find_item_by_key("WIN98_DEBUG");
    CHECK(strcmp(bios_config_get_value(&cfg, i_ram), "1024") == 0);

    /* Modify ONLY WIN98_DEBUG, leaving WIN98_RAM_MB untouched */
    bios_config_set_idx(&cfg, i_dbg, bios_find_opt_by_value(bios_get_item(i_dbg), "1"));
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);

    bios_config_t reloaded;
    CHECK(bios_config_load(&reloaded, path) == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_ram), "1024") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_dbg), "1") == 0);

    char *txt = read_text(path);
    CHECK(txt != NULL);
    char *first = strstr(txt, "WIN98_RAM_MB=");
    CHECK(first != NULL && strstr(first + 1, "WIN98_RAM_MB=") == NULL);
    free(txt);

    unlink(path);
    rmdir(dir);
}

/* ==================== 12. Quoted Inline Comments, >2048B Lines & No Trailing NL ==================== */
static void test_quoted_comments_long_lines_and_no_nl(void) {
    char dir[128], path[256], err[160] = { 0 };
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/long.conf", dir);

    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    fputs("# ", fp);
    for (int i = 0; i < 4096; i++) fputc('A', fp);
    fputs("\nWIN98_RAM_MB=\"2048\" # user note\n", fp);
    fputs("WIN98_EXTRA_QEMU_ARGS=\"", fp);
    for (int i = 0; i < 3000; i++) fputc('x', fp);
    fputs("\"\nWIN98_HPET=\"on\"", fp); /* Deliberately omit trailing newline */
    fclose(fp);

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HPET")), "on") == 0);

    int i_dbg = bios_find_item_by_key("WIN98_DEBUG");
    bios_config_set_idx(&cfg, i_dbg, 1);
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);

    /* Count lines in saved file: must NOT have split the 4096-byte comment or 3000-byte var! */
    char *txt = read_text(path);
    CHECK(txt != NULL);
    int lines = 0;
    for (char *p = txt; *p; p++) if (*p == '\n') lines++;
    /* 4 original lines + blank + "# CIRNO-9 BIOS Tunables" + WIN98_DEBUG="1" = 7 lines */
    CHECK(lines == 7);
    free(txt);

    unlink(path);
    rmdir(dir);
}

/* ==================== 13. Corrupt / Overlong Values Repaired by Load Defaults ==================== */
static void test_corrupt_value_repaired_by_defaults(void) {
    char dir[128], path[256], err[160] = { 0 };
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/corrupt.conf", dir);
    write_text(path,
        "WIN98_RAM_MB=\"999999\"\n"
        "WIN98_HPET=\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 2);
    CHECK(cfg.sanitized[bios_find_item_by_key("WIN98_RAM_MB")]);
    CHECK(cfg.sanitized[bios_find_item_by_key("WIN98_HPET")]);

    bios_config_load_optimized(&cfg);
    CHECK(bios_config_is_dirty(&cfg));
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);

    bios_config_t reloaded;
    CHECK(bios_config_load(&reloaded, path) == 0);
    CHECK(reloaded.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, bios_find_item_by_key("WIN98_RAM_MB")), "3072") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, bios_find_item_by_key("WIN98_HPET")), "off") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 14. Adversarial Staged Apply (FIFO, NUL, Perms, Symlink Target) ==================== */
static void test_staged_apply_adversarial(void) {
    char dir[128], target[256], target_lnk[256], staged[256], fifo[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(target,     sizeof(target),     "%s/target.conf", dir);
    snprintf(target_lnk, sizeof(target_lnk), "%s/target.lnk",  dir);
    snprintf(staged,     sizeof(staged),     "%s/staged.conf", dir);
    snprintf(fifo,       sizeof(fifo),       "%s/staged.fifo", dir);
    write_text(target, "WIN98_RAM_MB=\"3072\"\n");
    CHECK(symlink(target, target_lnk) == 0);
    CHECK(mkfifo(fifo, 0600) == 0);

    bios_apply_result_t res;
    /* FIFO must fail immediately without blocking (O_NONBLOCK + S_ISREG) */
    CHECK(bios_config_apply_staged(fifo, target, &res) == -EINVAL);

    /* Embedded NUL byte must be rejected */
    FILE *fp = fopen(staged, "wb");
    CHECK(fp != NULL);
    const char nul_payload[] = "WIN98_RAM_MB=\"2048\"\n\0WIN98_HPET=\"on\"\n";
    fwrite(nul_payload, 1, sizeof(nul_payload) - 1, fp);
    fclose(fp);
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) == -EINVAL);

    /* World-writable 0666 staged file must be rejected */
    write_text(staged, "WIN98_RAM_MB=\"2048\"\n");
    CHECK(chmod(staged, 0666) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) == -EPERM);

    /* Symlink target config must be refused by bios_config_save_atomic() */
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target_lnk, &res) == -ELOOP);

    unlink(fifo);
    unlink(staged);
    unlink(target_lnk);
    unlink(target);
    rmdir(dir);
}

/* ==================== 15. Pipe Test: Concatenated Escape Sequences & EOF ==================== */
static void test_io_poll_key_concat_and_eof(void) {
    int pfd[2];
    CHECK(pipe(pfd) == 0);
    const char *seq = "\x1b[3~\x1b[3~\x1b[B\x1b[B\x1b[[B\x1b[999999999999~a";
    ssize_t wr = write(pfd[1], seq, strlen(seq));
    CHECK(wr == (ssize_t)strlen(seq));
    close(pfd[1]);

    bios_io_t io;
    memset(&io, 0, sizeof(io));
    io.tty_fd = pfd[0];
    io.fb_fd  = -1;

    CHECK(bios_io_poll_key(&io, 50) == BKEY_DEL);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_DEL);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_DOWN);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_DOWN);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_F2);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_NONE);  /* Overlong CSI safely rejected */
    CHECK(bios_io_poll_key(&io, 50) == BKEY_OTHER); /* Printable 'a' */
    CHECK(bios_io_poll_key(&io, 50) == BKEY_NONE);
    CHECK(io.eof == true);                          /* Clean EOF, no infinite spin! */

    close(pfd[0]);
}

/* ==================== 16. VGA Scaler Unaligned & Invalid Target UBSan Check ==================== */
static void test_vga_unaligned_and_invalid_targets(void) {
    bios_vga_fb_t *vga = calloc(1, sizeof(*vga));
    CHECK(vga != NULL);
    for (int i = 0; i < BIOS_VGA_W * BIOS_VGA_H; i++) vga->pixels[i] = 0x00112233u;

    /* Unaligned base (buf + 1) + odd stride (720*4 + 3) must run cleanly under UBSan/ASan */
    int w = 720, h = 400, stride = w * 4 + 3;
    uint8_t *raw = calloc((size_t)h * (size_t)stride + 16, 1);
    CHECK(raw != NULL);
    bios_fb_target_t dst = {
        .base = raw + 1, .width = w, .height = h,
        .stride_bytes = stride, .bpp = 32,
        .r_off = 16, .g_off = 8, .b_off = 0,
    };
    bios_vga_present_to_target(vga, &dst);

    /* Invalid r_off = 32 must safely no-op (no shift UB) */
    dst.r_off = 32;
    bios_vga_present_to_target(vga, &dst);

    /* Invalid stride < width * 4 must safely no-op (no buffer overrun) */
    dst.r_off = 16;
    dst.stride_bytes = 100;
    bios_vga_present_to_target(vga, &dst);

    /* Tiny height with wide width (no int overflow in aspect ratio) */
    dst.width = 4000; dst.height = 10; dst.stride_bytes = 4000 * 4;
    uint8_t *wide = calloc(10, 4000 * 4);
    CHECK(wide != NULL);
    dst.base = wide;
    bios_vga_present_to_target(vga, &dst);

    free(wide);
    free(raw);
    free(vga);
}

int main(void) {
    printf("=== CIRNO-9 (⑨-BIOS) C Unit Test Suite ===\n");
    RUN_TEST(test_schema_integrity);
    RUN_TEST(test_config_load_missing_and_formats);
    RUN_TEST(test_config_sanitizes_corrupt_values);
    RUN_TEST(test_config_save_roundtrip_and_preservation);
    RUN_TEST(test_presets_save_and_reload);
    RUN_TEST(test_save_error_non_destructive);
    RUN_TEST(test_staged_apply_security);
    RUN_TEST(test_ui_state_machine);
    RUN_TEST(test_escape_sequences);
    RUN_TEST(test_vga_renderer_and_scalers);
    RUN_TEST(test_unmodified_duplicate_preserves_last);
    RUN_TEST(test_quoted_comments_long_lines_and_no_nl);
    RUN_TEST(test_corrupt_value_repaired_by_defaults);
    RUN_TEST(test_staged_apply_adversarial);
    RUN_TEST(test_io_poll_key_concat_and_eof);
    RUN_TEST(test_vga_unaligned_and_invalid_targets);
    printf("Result: %d/%d tests passed\n", g_tests_run - g_tests_failed, g_tests_run);
    return g_tests_failed == 0 ? 0 : 1;
}
