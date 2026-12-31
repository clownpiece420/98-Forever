/*
 * test_bios.c - Comprehensive ASan/UBSan unit & real-qemu-img test suite for CIRNO-9 (⑨-BIOS)
 *
 * Covers:
 *   1. Schema integrity & shell-safety invariants across all 6 categories / 40 items
 *   2. Line-preserving config parser (quotes, CRLF, comments, duplicates, custom cdrom)
 *   3. Corrupt / shell-injection value sanitization
 *   4. Crash-safe atomic save round-trip & comment/unmanaged-var preservation
 *   5. Optimized & Safe preset persistence
 *   6. Non-destructive error handling on unwritable paths
 *   7. Security hardening of --apply-staged (whitelist, symlink, size, injection)
 *   8. Pure UI state machine navigation, F5/F7, dirty-exit guard, modals, POST delay
 *   9. Escape sequence decoder (DEL/F2/F5/F7/F9/F10/F12/arrows/PgUp/PgDn/Home/End/Tab)
 *  10. 80x25 Award screen layout, 720x400 VGA rasterizer, EPA/emblem sprites & scalers
 *  11. Unmodified duplicate key keeps last (bash last-wins)
 *  12. Quoted inline comments, >2048B lines & no trailing newline
 *  13. Corrupt / overlong values repaired by Load Defaults
 *  14. Adversarial staged apply (FIFO, NUL, perms, symlink target)
 *  15. Pipe test: concatenated escape sequences & EOF
 *  16. VGA scaler unaligned & invalid target UBSan check
 *  17. Virtual media path security (traversal, comma/QEMU injection, bad root/ext) & staged round-trip
 *  18. Legacy WIN98_AUTO_POWEROFF -> WIN98_SHUTDOWN_ACTION compatibility
 *  19. Baka-Proof Backup snapshot parser, tag security & live QMP socket lock detection
 *  20. Baka-Proof Backup UI flows (F9 Quick Snapshot, C/R/D/G/K, confirm modals, errors)
 *  21. Built-in 4-tab Log Viewer (64KB tail, ANSI/OSC/NUL stripping, 74-col wrap & navigation)
 *  22. Virtual Media Scanner (depth-2 cap, symlink/comma rejection) & BSCR_MEDIA picker UI
 *  23. Network/SSH screen, hybrid CPU topology & multi-GPU right-pane renders
 *  24. Extended key codes (C/R/D/G/K/L/1-4/Tab/Home/End/Backspace)
 *  Plus optional `--qemu-img-e2e <dir>` exercising real /usr/bin/qemu-img under ASan/UBSan!
 */
#define _POSIX_C_SOURCE 200809L

#include "bios_backup.h"
#include "bios_io.h"
#include "bios_logs.h"
#include "bios_schema.h"
#include "bios_sysinfo.h"
#include "bios_ui.h"
#include "bios_vga.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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
    CHECK(n >= 35 && n <= BIOS_MAX_ITEMS);
    CHECK(BIOS_CAT_COUNT == 6);

    int cat_totals = 0;
    for (int c = 0; c < BIOS_CAT_COUNT; c++) {
        const bios_cat_spec_t *cs = bios_get_category((bios_cat_t)c);
        CHECK(cs != NULL && cs->title && cs->title[0] != '\0');
        CHECK(cs->short_title && cs->short_title[0] != '\0');
        int idxs[BIOS_MAX_ITEMS];
        int cn = bios_items_in_category((bios_cat_t)c, idxs, BIOS_MAX_ITEMS);
        CHECK(cn >= 2 && cn <= 12);
        cat_totals += cn;
    }
    CHECK(cat_totals == n);

    for (int i = 0; i < n; i++) {
        const bios_item_spec_t *it = bios_get_item(i);
        CHECK(it != NULL);
        CHECK(it->key && it->key[0] != '\0' && strlen(it->key) < BIOS_MAX_KEY_LEN);
        CHECK(it->label && it->label[0] != '\0' && strlen(it->label) <= 24);
        CHECK(it->help[0] != NULL && it->help[0][0] != '\0');

        for (int j = i + 1; j < n; j++) {
            CHECK(strcmp(it->key, bios_get_item(j)->key) != 0);
        }
        if (it->kind == BIOS_KIND_ENUM) {
            CHECK(it->opt_count >= 2 && it->opt_count <= BIOS_MAX_OPTIONS);
            CHECK(it->default_idx >= 0 && it->default_idx < it->opt_count);
            CHECK(it->safe_idx >= 0 && it->safe_idx < it->opt_count);
            for (int oi = 0; oi < it->opt_count; oi++) {
                CHECK(it->opts[oi].value && bios_value_is_safe(it->opts[oi].value));
                CHECK(it->opts[oi].label && it->opts[oi].label[0] != '\0' &&
                      strlen(it->opts[oi].label) <= 19);
            }
        } else {
            CHECK(it->kind == BIOS_KIND_PATH_ISO || it->kind == BIOS_KIND_PATH_FLOPPY);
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
        "WIN98_BOOT_ISO=\"/home/test/games/Touhou 07.iso\"\n"
        "WIN98_USER=\"test\"\n");

    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HPET")), "on") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_CPU_MODEL")), "host-invtsc") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_DISK_MODE")), "persist") == 0);
    int cd_idx = bios_find_item_by_key("WIN98_HOST_CDROM");
    CHECK(cfg.custom[cd_idx]);
    CHECK(strcmp(bios_config_get_value(&cfg, cd_idx), "/dev/sr1") == 0);
    int iso_idx = bios_find_item_by_key("WIN98_BOOT_ISO");
    CHECK(strcmp(bios_config_get_value(&cfg, iso_idx), "/home/test/games/Touhou 07.iso") == 0);
    CHECK(strcmp(bios_config_get_label(&cfg, iso_idx), "Touhou 07.iso") == 0);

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
        "WIN98_HOST_CDROM=\"/etc/passwd\"\n"
        "WIN98_BOOT_ISO=\"/home/test/evil,format=qcow2.iso\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 5);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "3072") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_CPU_MODEL")), "host") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HPET")), "off") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HOST_CDROM")), "auto") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_BOOT_ISO")), "") == 0);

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

    int i_delay = bios_find_item_by_key("WIN98_BIOS_POST_DELAY");
    int i_ram   = bios_find_item_by_key("WIN98_RAM_MB");
    int i_vtd   = bios_find_item_by_key("WIN98_VTD_TSC");
    int i_scale = bios_find_item_by_key("WIN98_SCALE_MODE");
    int i_pmhz  = bios_find_item_by_key("WIN98_PORTAL_MOUSE_HZ");
    int i_pwq   = bios_find_item_by_key("WIN98_PW_MIN_QUANTUM");
    int i_nv    = bios_find_item_by_key("WIN98_NV550_SYNC");

    bios_config_set_idx(&cfg, i_delay, bios_find_opt_by_value(bios_get_item(i_delay), "10"));
    bios_config_set_idx(&cfg, i_ram,   bios_find_opt_by_value(bios_get_item(i_ram),   "2048"));
    bios_config_set_idx(&cfg, i_vtd,   bios_find_opt_by_value(bios_get_item(i_vtd),   "pit"));
    bios_config_set_idx(&cfg, i_scale, bios_find_opt_by_value(bios_get_item(i_scale), "integer"));
    bios_config_set_idx(&cfg, i_pmhz,  bios_find_opt_by_value(bios_get_item(i_pmhz),  "500"));
    bios_config_set_idx(&cfg, i_pwq,   bios_find_opt_by_value(bios_get_item(i_pwq),   "2048"));
    bios_config_set_idx(&cfg, i_nv,    bios_find_opt_by_value(bios_get_item(i_nv),    "off"));
    CHECK(bios_config_dirty_count(&cfg) == 7);

    char err[160] = { 0 };
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);
    CHECK(!bios_config_is_dirty(&cfg));

    char *saved_txt = read_text(path);
    CHECK(saved_txt != NULL);
    CHECK(strstr(saved_txt, "# User comment must survive") != NULL);
    CHECK(strstr(saved_txt, "WIN98_USER=\"test\"") != NULL);
    CHECK(strstr(saved_txt, "WIN98_EXTRA_QEMU_ARGS=\"-device foo,bar=1\"") != NULL);
    CHECK(strstr(saved_txt, "WIN98_HOST_CDROM=\"/dev/sr2\"") != NULL);
    char *first = strstr(saved_txt, "WIN98_RAM_MB=");
    CHECK(first != NULL && strstr(first + 1, "WIN98_RAM_MB=") == NULL);
    free(saved_txt);

    bios_config_t reloaded;
    CHECK(bios_config_load(&reloaded, path) == 0);
    CHECK(reloaded.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_delay), "10") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_ram),   "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_vtd),   "pit") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_scale), "integer") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_pmhz),  "500") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_pwq),   "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&reloaded, i_nv),    "off") == 0);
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
    CHECK(bios_config_set_path(&cfg, bios_find_item_by_key("WIN98_BOOT_ISO"),
                               "/var/lib/win98-disks/isos/game.iso"));
    bios_config_load_safe(&cfg);
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);

    bios_config_t r;
    CHECK(bios_config_load(&r, path) == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_RAM_MB")), "512") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_BOOT_TARGET")), "safe-2d") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_BOOT_ISO")), "") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_VTD_TSC")), "pit") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_PW_MIN_QUANTUM")), "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&r, bios_find_item_by_key("WIN98_DEBUG")), "1") == 0);

    bios_config_load_optimized(&r);
    CHECK(bios_config_save_atomic(&r, path, err, sizeof(err)) == 0);
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "3072") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_BOOT_TARGET")), "normal") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_VTD_TSC")), "auto") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_PW_MIN_QUANTUM")), "512") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 6. Non-Destructive Error Handling ==================== */
static void test_save_error_non_destructive(void) {
    if (geteuid() == 0) return;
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

    write_text(staged, "WIN98_EXTRA_QEMU_ARGS=\"-evil\"\nWIN98_RAM_MB=\"512\"\n");
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) < 0);
    CHECK(res.rejected_count == 1);
    CHECK(bios_config_load(&check_cfg, target) == 0);
    CHECK(strcmp(bios_config_get_value(&check_cfg, i_ram), "1536") == 0);

    write_text(staged, "WIN98_HPET=\"on;touch /tmp/pwn\"\n");
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) < 0);
    CHECK(res.rejected_count == 1);

    CHECK(symlink(target, evil_link) == 0);
    CHECK(bios_config_apply_staged(evil_link, target, &res) == -ELOOP);

    FILE *big = fopen(staged, "w");
    CHECK(big != NULL);
    for (int i = 0; i < 20000; i++) fputc('#', big);
    fclose(big);
    CHECK(chmod(staged, 0600) == 0);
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
    sys.phys_cores       = 2;
    sys.host_ram_kb      = 8388608ULL;
    sys.guest_ram_kb     = 3145728ULL;
    snprintf(sys.gpu_name, sizeof(sys.gpu_name), "NVIDIA GTX 1080 Ti");
    snprintf(sys.gpu_driver, sizeof(sys.gpu_driver), "nvidia");
    snprintf(sys.build_date, sizeof(sys.build_date), "12/26/2026");
    sys.kvm_ok           = true;
    sys.udmabuf_ok       = true;
    sys.stage3_ready     = true;
    sys.golden_backup_ok = true;

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, true);
    CHECK(st.screen == BSCR_POST);
    CHECK(bios_ui_tick(&st, 2500) == BACT_NONE);
    CHECK(bios_ui_tick(&st, 2600) == BACT_BOOT);

    bios_ui_init(&st, &cfg, &sys, true);
    CHECK(bios_ui_handle_key(&st, BKEY_DEL) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);

    int i_del = bios_find_item_by_key("WIN98_BIOS_POST_DELAY");
    bios_config_set_idx(&cfg, i_del, bios_find_opt_by_value(bios_get_item(i_del), "wait"));
    bios_ui_init(&st, &cfg, &sys, true);
    CHECK(bios_ui_tick(&st, 60000) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_OTHER) == BACT_BOOT);

    bios_config_init_defaults(&cfg);
    bios_ui_init(&st, &cfg, &sys, false);
    CHECK(st.screen == BSCR_MAIN);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_BOOT);

    bios_ui_init(&st, &cfg, &sys, false);
    CHECK(bios_ui_handle_key(&st, BKEY_DOWN) == BACT_NONE);
    CHECK(st.main_col == 0 && st.main_row == BIOS_CAT_CPU_KVM);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_CATEGORY && st.active_cat == BIOS_CAT_CPU_KVM);

    int i_ram = bios_find_item_by_key("WIN98_RAM_MB");
    CHECK(bios_ui_handle_key(&st, BKEY_MINUS) == BACT_NONE);
    CHECK(strcmp(bios_config_get_value(&st.cfg, i_ram), "2560") == 0);
    CHECK(bios_config_is_dirty(&st.cfg));

    CHECK(bios_ui_handle_key(&st, BKEY_F5) == BACT_NONE);
    CHECK(strcmp(bios_config_get_value(&st.cfg, i_ram), "3072") == 0);
    CHECK(!bios_config_is_dirty(&st.cfg));

    CHECK(bios_ui_handle_key(&st, BKEY_MINUS) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_DISCARD);
    CHECK(bios_ui_handle_key(&st, BKEY_N) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);

    CHECK(bios_ui_handle_key(&st, BKEY_F10) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_SAVE);
    CHECK(bios_ui_handle_key(&st, BKEY_Y) == BACT_SAVE_AND_BOOT);

    /* Right column: Portal Quirks (0), PC Health (1), Network (2), Opt (3), Safe (4), Shell (5) */
    bios_ui_init(&st, &cfg, &sys, false);
    CHECK(bios_ui_handle_key(&st, BKEY_RIGHT) == BACT_NONE);
    CHECK(st.main_col == 1 && st.main_row == 0);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_CATEGORY && st.active_cat == BIOS_CAT_PORTAL);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_DOWN) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_HEALTH);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_DOWN) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_NETWORK);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    bios_ui_handle_key(&st, BKEY_DOWN); /* Opt */
    bios_ui_handle_key(&st, BKEY_DOWN); /* Safe */
    bios_ui_handle_key(&st, BKEY_DOWN); /* Shell */
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_DROP_SHELL);
}

/* ==================== 9. Escape Sequence Parser ==================== */
static void test_escape_sequences(void) {
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[3~", 4) == BKEY_DEL);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1bOQ", 3) == BKEY_F2);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[[B", 4) == BKEY_F2);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[15~", 5) == BKEY_F5);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[18~", 5) == BKEY_F7);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[20~", 5) == BKEY_F9);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[21~", 5) == BKEY_F10);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[24~", 5) == BKEY_F12);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[A", 3) == BKEY_UP);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[B", 3) == BKEY_DOWN);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[C", 3) == BKEY_RIGHT);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[D", 3) == BKEY_LEFT);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[H", 3) == BKEY_HOME);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x1b[F", 3) == BKEY_END);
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

    st.screen = BSCR_CONFIRM_SAVE;
    st.return_screen = BSCR_MAIN;
    bios_ui_render(&st, &grid);
    CHECK(!grid.draw_post_sprites);
    CHECK(grid_contains(&grid, "SAVE to CMOS and EXIT (Y/N)?"));
    bios_vga_rasterize(&grid, vga);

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
        size_t mid = (size_t)(h / 2) * stride + (size_t)(w / 2) * (size_t)(bpp / 8);
        uint32_t sample = (bpp == 32) ? *(uint32_t *)(buf + mid) : *(uint16_t *)(buf + mid);
        CHECK(sample != 0u);
        free(buf);
    }

    free(vga);
}

/* ==================== 11. Unmodified Duplicate Key Keeps Last ==================== */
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
    fputs("\"\nWIN98_HPET=\"on\"", fp);
    fclose(fp);

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(cfg.load_warnings == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_RAM_MB")), "2048") == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, bios_find_item_by_key("WIN98_HPET")), "on") == 0);

    int i_dbg = bios_find_item_by_key("WIN98_DEBUG");
    bios_config_set_idx(&cfg, i_dbg, 1);
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);

    char *txt = read_text(path);
    CHECK(txt != NULL);
    int lines = 0;
    for (char *p = txt; *p; p++) if (*p == '\n') lines++;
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

/* ==================== 14. Adversarial Staged Apply ==================== */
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
    CHECK(bios_config_apply_staged(fifo, target, &res) == -EINVAL);

    FILE *fp = fopen(staged, "wb");
    CHECK(fp != NULL);
    const char nul_payload[] = "WIN98_RAM_MB=\"2048\"\n\0WIN98_HPET=\"on\"\n";
    fwrite(nul_payload, 1, sizeof(nul_payload) - 1, fp);
    fclose(fp);
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) == -EINVAL);

    write_text(staged, "WIN98_RAM_MB=\"2048\"\n");
    CHECK(chmod(staged, 0666) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) == -EPERM);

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
    const char *seq = "\x1b[3~\x1b[3~\x1b[B\x1b[B\x1b[[B\x1b[20~\x1b[999999999999~a";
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
    CHECK(bios_io_poll_key(&io, 50) == BKEY_F9);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_NONE);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_OTHER);
    CHECK(bios_io_poll_key(&io, 50) == BKEY_NONE);
    CHECK(io.eof == true);

    close(pfd[0]);
}

/* ==================== 16. VGA Scaler Unaligned & Invalid Target UBSan Check ==================== */
static void test_vga_unaligned_and_invalid_targets(void) {
    bios_vga_fb_t *vga = calloc(1, sizeof(*vga));
    CHECK(vga != NULL);
    for (int i = 0; i < BIOS_VGA_W * BIOS_VGA_H; i++) vga->pixels[i] = 0x00112233u;

    int w = 720, h = 400, stride = w * 4 + 3;
    uint8_t *raw = calloc((size_t)h * (size_t)stride + 16, 1);
    CHECK(raw != NULL);
    bios_fb_target_t dst = {
        .base = raw + 1, .width = w, .height = h,
        .stride_bytes = stride, .bpp = 32,
        .r_off = 16, .g_off = 8, .b_off = 0,
    };
    bios_vga_present_to_target(vga, &dst);

    dst.r_off = 32;
    bios_vga_present_to_target(vga, &dst);

    dst.r_off = 16;
    dst.stride_bytes = 100;
    bios_vga_present_to_target(vga, &dst);

    dst.width = 4000; dst.height = 10; dst.stride_bytes = 4000 * 4;
    uint8_t *wide = calloc(10, 4000 * 4);
    CHECK(wide != NULL);
    dst.base = wide;
    bios_vga_present_to_target(vga, &dst);

    free(wide);
    free(raw);
    free(vga);
}

/* ==================== 17. Virtual Media Path Security & Staged Round-Trip ==================== */
static void test_media_path_validation_and_staged_security(void) {
    /* Valid paths */
    CHECK(bios_path_is_valid_media("", BIOS_KIND_PATH_ISO));
    CHECK(bios_path_is_valid_media("", BIOS_KIND_PATH_FLOPPY));
    CHECK(bios_path_is_valid_media("/var/lib/win98-disks/isos/Win98 SE.ISO", BIOS_KIND_PATH_ISO));
    CHECK(bios_path_is_valid_media("/home/test/Downloads/th07.iso", BIOS_KIND_PATH_ISO));
    CHECK(bios_path_is_valid_media("/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima", BIOS_KIND_PATH_FLOPPY));
    CHECK(bios_path_is_valid_media("/media/usb/boot.flp", BIOS_KIND_PATH_FLOPPY));
    CHECK(bios_path_is_valid_media("/mnt/usb/dos.img", BIOS_KIND_PATH_FLOPPY));

    /* Adversarial rejections */
    CHECK(!bios_path_is_valid_media("/home/test/../etc/passwd.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test/./disc.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test//disc.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test/a,format=qcow2.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test/a$(id).iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test/a;rm.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/etc/shadow.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/tmp/evil.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test/win98.qcow2", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/home/test/disc.iso", BIOS_KIND_PATH_FLOPPY));
    CHECK(!bios_path_is_valid_media("/home/test/boot.ima", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("/mnt/.iso", BIOS_KIND_PATH_ISO));
    CHECK(!bios_path_is_valid_media("relative/disc.iso", BIOS_KIND_PATH_ISO));

    /* Staged apply round-trip for ISO + Floppy + Eject + rejection of comma injection */
    char dir[128], target[256], staged[256], err[160] = { 0 };
    make_temp_dir(dir, sizeof(dir));
    snprintf(target, sizeof(target), "%s/target.conf", dir);
    snprintf(staged, sizeof(staged), "%s/staged.conf", dir);
    write_text(target, "WIN98_BOOT_ISO=\"\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, target) == 0);
    int i_iso = bios_find_item_by_key("WIN98_BOOT_ISO");
    int i_flp = bios_find_item_by_key("WIN98_BOOT_FLOPPY");
    CHECK(bios_config_set_path(&cfg, i_iso, "/var/lib/win98-disks/isos/game.iso"));
    CHECK(bios_config_set_path(&cfg, i_flp, "/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima"));
    CHECK(!bios_config_set_path(&cfg, i_iso, "/home/test/bad,opt.iso"));

    CHECK(bios_config_write_staged(&cfg, staged, err, sizeof(err)) == 0);
    bios_apply_result_t res;
    CHECK(bios_config_apply_staged(staged, target, &res) == 0);
    CHECK(res.applied_count == 2 && res.rejected_count == 0);

    bios_config_t r;
    CHECK(bios_config_load(&r, target) == 0);
    CHECK(strcmp(bios_config_get_value(&r, i_iso), "/var/lib/win98-disks/isos/game.iso") == 0);
    CHECK(strcmp(bios_config_get_value(&r, i_flp), "/usr/share/win98-appliance/patcher9x/patcher9x-boot.ima") == 0);

    /* Staged eject (empty string) must succeed cleanly */
    write_text(staged, "WIN98_BOOT_ISO=\"\"\n");
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) == 0);
    CHECK(bios_config_load(&r, target) == 0);
    CHECK(strcmp(bios_config_get_value(&r, i_iso), "") == 0);

    /* Staged comma injection must be rejected */
    write_text(staged, "WIN98_BOOT_ISO=\"/home/test/x,readonly=off.iso\"\n");
    CHECK(chmod(staged, 0600) == 0);
    CHECK(bios_config_apply_staged(staged, target, &res) == -EINVAL);
    CHECK(res.rejected_count == 1);

    unlink(staged);
    unlink(target);
    rmdir(dir);
}

/* ==================== 18. Legacy WIN98_AUTO_POWEROFF Compatibility ==================== */
static void test_legacy_auto_poweroff_compat(void) {
    char dir[128], path[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/legacy.conf", dir);

    write_text(path, "WIN98_AUTO_POWEROFF=\"0\"\n");
    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    int i_sd = bios_find_item_by_key("WIN98_SHUTDOWN_ACTION");
    CHECK(strcmp(bios_config_get_value(&cfg, i_sd), "stay") == 0);

    write_text(path, "WIN98_AUTO_POWEROFF=\"1\"\nWIN98_SHUTDOWN_ACTION=\"bios\"\n");
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(strcmp(bios_config_get_value(&cfg, i_sd), "bios") == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 19. Backup Parser, Tag Security & Live QMP Detection ==================== */
static void test_backup_parser_and_tag_security(void) {
    CHECK(bios_snap_tag_is_safe("bios-20261226-101530"));
    CHECK(bios_snap_tag_is_safe("clean_dx8.1"));
    CHECK(!bios_snap_tag_is_safe(""));
    CHECK(!bios_snap_tag_is_safe("-evil-flag"));
    CHECK(!bios_snap_tag_is_safe("bad space"));
    CHECK(!bios_snap_tag_is_safe("bad;cmd"));
    CHECK(!bios_snap_tag_is_safe("../escape"));

    const char *sample =
        "Snapshot list:\n"
        "ID      TAG                     VM_SIZE                DATE     VM_CLOCK     ICOUNT\n"
        "1       bios-20261225-090000        0 B 2026-12-25 09:00:00 00:00:00.000          0\n"
        "2       pre_touhou7             128 MiB 2026-12-26 14:30:12 00:12:45.100          0\n"
        "3       bad multi word tag          0 B 2026-12-26 15:00:00 00:00:00.000          0\n";
    bios_backup_list_t lst;
    memset(&lst, 0, sizeof(lst));
    int n = bios_backup_parse_snapshot_list(sample, &lst);
    CHECK(n == 2);
    char t1[48], t2[48];
    bios_backup_make_auto_tag(t1, sizeof(t1));
    bios_backup_make_auto_tag(t2, sizeof(t2));
    CHECK(bios_snap_tag_is_safe(t1) && bios_snap_tag_is_safe(t2));
    CHECK(strcmp(t1, t2) != 0);
    CHECK(strcmp(lst.entries[0].id, "1") == 0);
    CHECK(strcmp(lst.entries[0].tag, "bios-20261225-090000") == 0);
    CHECK(strcmp(lst.entries[0].vm_size, "0 B") == 0);
    CHECK(strcmp(lst.entries[0].date, "2026-12-25 09:00:00") == 0);
    CHECK(strcmp(lst.entries[1].tag, "pre_touhou7") == 0);
    CHECK(strcmp(lst.entries[1].vm_size, "128 MiB") == 0);

    /* QMP live socket check: missing -> false, live listening socket -> true */
    char dir[128], spath[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(spath, sizeof(spath), "%s/qmp.sock", dir);
    CHECK(!bios_backup_is_vm_running(spath));

    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(sfd >= 0);
    struct sockaddr_un sun;
    memset(&sun, 0, sizeof(sun));
    sun.sun_family = AF_UNIX;
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%.107s", spath);
    CHECK(bind(sfd, (struct sockaddr *)&sun, sizeof(sun)) == 0);
    CHECK(listen(sfd, 1) == 0);
    CHECK(bios_backup_is_vm_running(spath));
    close(sfd);
    /* Stale socket file after close -> connect ECONNREFUSED -> false! */
    CHECK(!bios_backup_is_vm_running(spath));

    unlink(spath);
    rmdir(dir);
}

/* ==================== 20. Backup UI Mock Workflows & F9 ==================== */
static struct {
    int  creates, applies, deletes, restores, checks;
    bool golden_present;
    bool fail_next;
    char snaps[8][48];
    int  snap_count;
} g_mock_bk;

static int mock_bk_list(const char *d, const char *g, bios_backup_list_t *out) {
    (void)d; (void)g;
    memset(out, 0, sizeof(*out));
    out->disk_exists   = true;
    out->golden_exists = g_mock_bk.golden_present;
    out->count         = g_mock_bk.snap_count;
    for (int i = 0; i < g_mock_bk.snap_count; i++) {
        snprintf(out->entries[i].id, sizeof(out->entries[i].id), "%d", i + 1);
        snprintf(out->entries[i].tag, sizeof(out->entries[i].tag), "%s", g_mock_bk.snaps[i]);
        snprintf(out->entries[i].vm_size, sizeof(out->entries[i].vm_size), "0 B");
        snprintf(out->entries[i].date, sizeof(out->entries[i].date), "2026-12-26 12:00:00");
    }
    return 0;
}
static int mock_bk_create(const char *d, const char *tag, char *msg, size_t sz) {
    (void)d;
    g_mock_bk.creates++;
    if (g_mock_bk.fail_next) {
        g_mock_bk.fail_next = false;
        snprintf(msg, sz, "Stop Win98 VM before modifying disk!");
        return -EBUSY;
    }
    if (g_mock_bk.snap_count < 8) {
        snprintf(g_mock_bk.snaps[g_mock_bk.snap_count++], 48, "%.47s", tag);
    }
    snprintf(msg, sz, "Created snapshot '%s'", tag);
    return 0;
}
static int mock_bk_apply(const char *d, const char *tag, char *msg, size_t sz) {
    (void)d;
    g_mock_bk.applies++;
    snprintf(msg, sz, "Rolled back to '%s'", tag);
    return 0;
}
static int mock_bk_del(const char *d, const char *tag, char *msg, size_t sz) {
    (void)d; (void)tag;
    g_mock_bk.deletes++;
    if (g_mock_bk.snap_count > 0) g_mock_bk.snap_count--;
    snprintf(msg, sz, "Deleted snapshot");
    return 0;
}
static int mock_bk_golden(const char *d, const char *g, const char *rf, char *msg, size_t sz) {
    (void)d; (void)g; (void)rf;
    g_mock_bk.restores++;
    g_mock_bk.snap_count = 0;
    snprintf(msg, sz, "Restored Golden Win98SE");
    return 0;
}
static int mock_bk_check(const char *d, char *msg, size_t sz) {
    (void)d;
    g_mock_bk.checks++;
    snprintf(msg, sz, "QCOW2 Disk OK");
    return 0;
}

static void test_backup_ui_mock_workflows_and_f9(void) {
    memset(&g_mock_bk, 0, sizeof(g_mock_bk));
    g_mock_bk.golden_present = true;

    bios_backup_ops_t ops = {
        .list           = mock_bk_list,
        .create_snap    = mock_bk_create,
        .apply_snap     = mock_bk_apply,
        .delete_snap    = mock_bk_del,
        .restore_golden = mock_bk_golden,
        .check_disk     = mock_bk_check,
    };
    bios_runtime_ctx_t rt = { .backup_ops = &ops };
    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, false);
    bios_ui_set_runtime(&st, &rt);

    /* F9 Quick Snapshot from Main Menu */
    CHECK(bios_ui_handle_key(&st, BKEY_F9) == BACT_NONE);
    CHECK(st.screen == BSCR_MESSAGE && !st.msg_is_error);
    CHECK(g_mock_bk.creates == 1 && g_mock_bk.snap_count == 1);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);

    /* F9 error modal when VM running */
    g_mock_bk.fail_next = true;
    CHECK(bios_ui_handle_key(&st, BKEY_F9) == BACT_NONE);
    CHECK(st.screen == BSCR_MESSAGE && st.msg_is_error);
    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);

    /* Enter Baka-Proof Backup Manager (left col row 5) */
    for (int i = 0; i < 5; i++) bios_ui_handle_key(&st, BKEY_DOWN);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_BACKUP && st.backups.count == 1);

    /* Create [C], Check [K], Rollback [R] -> [N] cancel -> [R] -> [Y], Delete [D] -> [Y], Golden [G] -> [Y] */
    bios_ui_handle_key(&st, BKEY_C);
    CHECK(g_mock_bk.creates == 3 && st.backups.count == 2);
    bios_ui_handle_key(&st, BKEY_K);
    CHECK(g_mock_bk.checks == 1 && !st.backup_status_err);

    bios_ui_handle_key(&st, BKEY_R);
    CHECK(st.screen == BSCR_CONFIRM_SNAP_APPLY);
    bios_ui_handle_key(&st, BKEY_N);
    CHECK(st.screen == BSCR_BACKUP && g_mock_bk.applies == 0);
    bios_ui_handle_key(&st, BKEY_R);
    bios_ui_handle_key(&st, BKEY_Y);
    CHECK(st.screen == BSCR_BACKUP && g_mock_bk.applies == 1);

    bios_ui_handle_key(&st, BKEY_D);
    CHECK(st.screen == BSCR_CONFIRM_SNAP_DEL);
    bios_ui_handle_key(&st, BKEY_Y);
    CHECK(st.screen == BSCR_BACKUP && g_mock_bk.deletes == 1 && st.backups.count == 1);

    bios_ui_handle_key(&st, BKEY_G);
    CHECK(st.screen == BSCR_CONFIRM_GOLDEN);
    bios_ui_handle_key(&st, BKEY_Y);
    CHECK(st.screen == BSCR_BACKUP && g_mock_bk.restores == 1 && st.backups.count == 0);

    /* Missing golden blocks [G] cleanly */
    g_mock_bk.golden_present = false;
    bios_ui_open_backup(&st);
    bios_ui_handle_key(&st, BKEY_G);
    CHECK(st.screen == BSCR_BACKUP && st.backup_status_err);
}

/* ==================== 21. Log Viewer ANSI Strip, 64KB Tail & UI ==================== */
static void test_log_viewer_ansi_strip_tail_and_ui(void) {
    char dir[128], p1[256], p2[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(p1, sizeof(p1), "%s/debugcon.log", dir);
    snprintf(p2, sizeof(p2), "%s/compositor.log", dir);

    /* Write >70 KB file with ANSI escapes, tabs, NUL bytes, and a 120-char line */
    FILE *fp = fopen(p1, "wb");
    CHECK(fp != NULL);
    for (int i = 0; i < 2500; i++) {
        fprintf(fp, "OLD_LINE_%04d padding padding padding\n", i);
    }
    const char *tail_part =
        "\x1b[31;1mERROR:\x1b[0m\tStage-3 test\r\n"
        "\x1b]0;WindowTitle\a\x1b(BClean after OSC\n"
        "\x1b]8;;https://example\x1b\\ST_OK\n"
        "\x1b[999\nUNTERM_CSI_OK\n";
    fwrite(tail_part, 1, strlen(tail_part), fp);
    fputc('\0', fp);
    fputs("TAIL_FINAL_MARKER\n", fp);
    fclose(fp);
    write_text(p2, "Compositor ready\n");

    bios_log_buf_t lb;
    CHECK(bios_log_load_tail(p1, &lb) == 0);
    CHECK(lb.file_found && lb.truncated);
    CHECK(lb.count > 10 && lb.count <= BIOS_MAX_LOG_LINES);
    CHECK(strcmp(lb.lines[lb.count - 1], "TAIL_FINAL_MARKER") == 0);
    CHECK(strcmp(lb.lines[lb.count - 2], "UNTERM_CSI_OK") == 0);
    CHECK(strcmp(lb.lines[lb.count - 3], "") == 0); /* Line with only unterminated CSI */
    CHECK(strcmp(lb.lines[lb.count - 4], "ST_OK") == 0);
    CHECK(strcmp(lb.lines[lb.count - 5], "Clean after OSC") == 0);
    CHECK(strstr(lb.lines[lb.count - 6], "ERROR:  Stage-3 test") != NULL);
    /* No raw ESC byte leaked */
    for (int i = 0; i < lb.count; i++) {
        CHECK(strchr(lb.lines[i], 0x1B) == NULL);
        CHECK(strlen(lb.lines[i]) <= BIOS_LOG_LINE_W);
    }

    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    bios_runtime_ctx_t rt = { .log_dir = dir };
    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, false);
    bios_ui_set_runtime(&st, &rt);

    st.screen = BSCR_HEALTH;
    CHECK(bios_ui_handle_key(&st, BKEY_L) == BACT_NONE);
    CHECK(st.screen == BSCR_LOGVIEW && st.log_tab == 0);
    CHECK(st.log_scroll > 0); /* Auto-scrolled to bottom */
    bios_ui_handle_key(&st, BKEY_HOME);
    CHECK(st.log_scroll == 0);
    bios_ui_handle_key(&st, BKEY_2);
    CHECK(st.log_tab == 1 && st.log_buf.count == 1);
    bios_ui_handle_key(&st, BKEY_ESC);
    CHECK(st.screen == BSCR_HEALTH);

    unlink(p1);
    unlink(p2);
    rmdir(dir);
}

/* ==================== 22. Media Scanner Security & BSCR_MEDIA UI ==================== */
static int mock_media_scan(bios_item_kind_t kind, bios_media_list_t *out) {
    (void)kind;
    memset(out, 0, sizeof(*out));
    out->count = 2;
    out->entries[0].path[0] = '\0';
    snprintf(out->entries[0].display, sizeof(out->entries[0].display), "[Eject / None]");
    snprintf(out->entries[1].path, sizeof(out->entries[1].path), "/home/test/Downloads/th07.iso");
    snprintf(out->entries[1].display, sizeof(out->entries[1].display), "th07.iso");
    out->entries[1].size_bytes = 612ULL * 1024ULL * 1024ULL;
    return out->count;
}

static void test_media_picker_ui_and_scanner(void) {
    /* Scanner refuses /tmp root (not in allowed media prefixes) and returns only [Eject / None] */
    char dir[128], f1[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(f1, sizeof(f1), "%s/sneaky.iso", dir);
    write_text(f1, "iso");
    const char *roots[1] = { dir };
    bios_media_list_t ml;
    CHECK(bios_media_scan(roots, 1, BIOS_KIND_PATH_ISO, &ml) == 1);
    CHECK(ml.entries[0].path[0] == '\0');
    unlink(f1);
    rmdir(dir);

    /* Full BSCR_CATEGORY -> BSCR_MEDIA -> mount -> eject UI flow */
    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    bios_runtime_ctx_t rt = { .media_scan = mock_media_scan };
    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, false);
    bios_ui_set_runtime(&st, &rt);

    /* Open Boot & Virtual Media (row 0), move down to WIN98_BOOT_ISO (row 1), press Enter */
    bios_ui_handle_key(&st, BKEY_ENTER);
    CHECK(st.screen == BSCR_CATEGORY && st.active_cat == BIOS_CAT_BOOT);
    bios_ui_handle_key(&st, BKEY_DOWN);
    bios_ui_handle_key(&st, BKEY_ENTER);
    CHECK(st.screen == BSCR_MEDIA && st.media_list.count == 2);

    /* Pick th07.iso */
    bios_ui_handle_key(&st, BKEY_DOWN);
    bios_ui_handle_key(&st, BKEY_ENTER);
    CHECK(st.screen == BSCR_CATEGORY);
    int iso_idx = bios_find_item_by_key("WIN98_BOOT_ISO");
    CHECK(strcmp(bios_config_get_value(&st.cfg, iso_idx), "/home/test/Downloads/th07.iso") == 0);
    CHECK(st.cfg.dirty[iso_idx]);

    /* DEL ejects cleanly */
    bios_ui_handle_key(&st, BKEY_DEL);
    CHECK(strcmp(bios_config_get_value(&st.cfg, iso_idx), "") == 0);
}

/* ==================== 23. Network, CPU Topology & Multi-GPU Renders ==================== */
static void test_network_screen_and_cpu_topology_render(void) {
    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    snprintf(sys.cpu_model, sizeof(sys.cpu_model), "Intel Core i5-12400");
    sys.cpu_cores        = 4;
    sys.phys_cores       = 2;
    sys.has_hybrid_cores = true;
    sys.cpus[0] = (bios_cpu_core_t){ .cpu_id = 0, .core_id = 0, .smt_sibling = 1, .max_mhz = 4400, .core_type = 'P' };
    sys.cpus[1] = (bios_cpu_core_t){ .cpu_id = 1, .core_id = 0, .smt_sibling = 0, .max_mhz = 4400, .core_type = 'P' };
    sys.cpus[2] = (bios_cpu_core_t){ .cpu_id = 2, .core_id = 1, .smt_sibling = -1, .max_mhz = 3300, .core_type = 'E' };
    sys.cpus[3] = (bios_cpu_core_t){ .cpu_id = 3, .core_id = 2, .smt_sibling = -1, .max_mhz = 3300, .core_type = 'E' };
    sys.gpu_count = 2;
    snprintf(sys.gpus[0].node, sizeof(sys.gpus[0].node), "renderD128");
    snprintf(sys.gpus[0].driver, sizeof(sys.gpus[0].driver), "nvidia");
    snprintf(sys.gpus[1].node, sizeof(sys.gpus[1].node), "renderD129");
    snprintf(sys.gpus[1].driver, sizeof(sys.gpus[1].driver), "i915");
    snprintf(sys.hostname, sizeof(sys.hostname), "win98host");
    snprintf(sys.lan_ip, sizeof(sys.lan_ip), "192.168.1.98");
    sys.ssh_listening = true;
    sys.net_count = 3;
    snprintf(sys.net_ifaces[0].name, sizeof(sys.net_ifaces[0].name), "enp3s0");
    snprintf(sys.net_ifaces[0].ipv4, sizeof(sys.net_ifaces[0].ipv4), "192.168.1.98");
    sys.net_ifaces[0].is_up = true;
    snprintf(sys.net_ifaces[1].name, sizeof(sys.net_ifaces[1].name), "wlan0");
    snprintf(sys.net_ifaces[1].ipv4, sizeof(sys.net_ifaces[1].ipv4), "(no IPv4)");
    sys.net_ifaces[1].is_wifi = true;
    snprintf(sys.net_ifaces[2].name, sizeof(sys.net_ifaces[2].name), "tailscale0");
    snprintf(sys.net_ifaces[2].ipv4, sizeof(sys.net_ifaces[2].ipv4), "100.94.63.113");
    sys.net_ifaces[2].is_vpn = true;
    sys.net_ifaces[2].is_up  = true;

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, false);
    bios_grid_t grid;

    /* CPU Pin Core right-pane topology — even when core 15 selected on a 4-core host! */
    int i_core = bios_find_item_by_key("WIN98_CPU_PIN_CORE");
    bios_config_set_idx(&st.cfg, i_core, 15);
    st.screen     = BSCR_CATEGORY;
    st.active_cat = BIOS_CAT_CPU_KVM;
    st.cat_cursor = 4; /* WIN98_CPU_PIN_CORE */
    bios_ui_render(&st, &grid);
    CHECK(grid_contains(&grid, "Host CPU Topology:"));
    CHECK(grid_contains(&grid, "4400M s1"));

    /* F10 save error inside BSCR_CATEGORY must return to BSCR_CATEGORY on dismiss */
    CHECK(bios_ui_handle_key(&st, BKEY_F10) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_SAVE && st.return_screen == BSCR_CATEGORY);
    bios_ui_show_message(&st, "CMOS SAVE FAILED", "denied", true);
    CHECK(st.screen == BSCR_MESSAGE && st.return_screen == BSCR_CATEGORY);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_CATEGORY);

    /* Multi-GPU right-pane enumeration */
    st.active_cat = BIOS_CAT_VIDEO;
    st.cat_cursor = 1; /* WIN98_GPU_NODE */
    bios_ui_render(&st, &grid);
    CHECK(grid_contains(&grid, "Detected DRM GPUs:"));
    CHECK(grid_contains(&grid, "renderD129: i915"));

    /* Network screen */
    st.screen = BSCR_NETWORK;
    bios_ui_render(&st, &grid);
    CHECK(grid_contains(&grid, "192.168.1.98"));
    CHECK(grid_contains(&grid, "LISTENING (TCP port 22)"));
    CHECK(grid_contains(&grid, "Wi-Fi"));
    CHECK(grid_contains(&grid, "VPN"));
}

/* ==================== 24. Extended Key Bindings ==================== */
static void test_io_extended_keys(void) {
    CHECK(bios_io_parse_seq((const uint8_t *)"\t", 1) == BKEY_TAB);
    CHECK(bios_io_parse_seq((const uint8_t *)"\x7f", 1) == BKEY_BACKSPACE);
    CHECK(bios_io_parse_seq((const uint8_t *)"c", 1) == BKEY_C);
    CHECK(bios_io_parse_seq((const uint8_t *)"R", 1) == BKEY_R);
    CHECK(bios_io_parse_seq((const uint8_t *)"d", 1) == BKEY_D);
    CHECK(bios_io_parse_seq((const uint8_t *)"G", 1) == BKEY_G);
    CHECK(bios_io_parse_seq((const uint8_t *)"k", 1) == BKEY_K);
    CHECK(bios_io_parse_seq((const uint8_t *)"L", 1) == BKEY_L);
    CHECK(bios_io_parse_seq((const uint8_t *)"1", 1) == BKEY_1);
    CHECK(bios_io_parse_seq((const uint8_t *)"4", 1) == BKEY_4);
}

/* Optional real qemu-img E2E check under ASan/UBSan (--qemu-img-e2e <dir>) */
static int run_qemu_img_e2e(const char *dir) {
    char disk[256], golden[256], resync[256], msg[160];
    snprintf(disk,   sizeof(disk),   "%s/win98.qcow2", dir);
    snprintf(golden, sizeof(golden), "%s/win98-golden.qcow2.bak", dir);
    snprintf(resync, sizeof(resync), "%s/.portal-resync-needed", dir);

    /* Ensure fake non-existent QMP sock so VM running guard is false */
    char qmp[256];
    snprintf(qmp, sizeof(qmp), "%s/no-qmp.sock", dir);
    setenv("WIN98_QMP_SOCK", qmp, 1);

    const bios_backup_ops_t *ops = bios_backup_default_ops();
    bios_backup_list_t lst;

    if (ops->check_disk(disk, msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E check_disk failed: %s\n", msg);
        return 1;
    }
    if (ops->create_snap(disk, "snap-one", msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E create_snap 1 failed: %s\n", msg);
        return 1;
    }
    if (ops->create_snap(disk, "snap-two", msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E create_snap 2 failed: %s\n", msg);
        return 1;
    }
    if (ops->list(disk, golden, &lst) != 0 || lst.count != 2 || !lst.golden_exists) {
        fprintf(stderr, "E2E list expected 2 snaps + golden, got count=%d golden=%d\n",
                lst.count, lst.golden_exists);
        return 1;
    }
    if (ops->apply_snap(disk, "snap-one", msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E apply_snap failed: %s\n", msg);
        return 1;
    }
    if (ops->delete_snap(disk, "snap-two", msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E delete_snap failed: %s\n", msg);
        return 1;
    }
    if (ops->list(disk, golden, &lst) != 0 || lst.count != 1) {
        fprintf(stderr, "E2E list after delete expected 1 snap, got %d\n", lst.count);
        return 1;
    }
    /* Golden restore must recreate clean COW overlay (0 snaps) & touch resync flag */
    if (ops->restore_golden(disk, golden, resync, msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E restore_golden failed: %s\n", msg);
        return 1;
    }
    if (access(resync, F_OK) != 0) {
        fprintf(stderr, "E2E restore_golden did not create resync flag %s\n", resync);
        return 1;
    }
    if (ops->list(disk, golden, &lst) != 0 || lst.count != 0) {
        fprintf(stderr, "E2E list after restore_golden expected 0 snaps, got %d\n", lst.count);
        return 1;
    }
    if (ops->check_disk(disk, msg, sizeof(msg)) != 0) {
        fprintf(stderr, "E2E check_disk after restore failed: %s\n", msg);
        return 1;
    }
    printf("  [PASS] real qemu-img E2E: check, create x2, list, rollback, delete, golden restore + resync flag\n");
    return 0;
}

/* ==================== 25. Early-Boot POST Hold, Entering SETUP & Ready Countdown ==================== */
static void test_early_boot_post_hold_and_entering_setup(void) {
    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    sys.guest_ram_kb = 3072 * 1024;
    sys.host_ram_kb  = 32768 * 1024;

    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, true);
    st.post_hold_boot   = true;
    st.post_wait_config = true;

    /* While post_hold_boot is true, tick must NEVER auto-boot and Enter/Space must not skip */
    for (int i = 0; i < 20; i++) {
        CHECK(bios_ui_tick(&st, 500u) == BACT_NONE);
    }
    CHECK(st.post_elapsed_ms == 10000u && st.post_ready_ms == 0u);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_SPACE) == BACT_NONE);

    /* Render must show WAIT for Memory Test, Extended Memory, VirtIO & Stage-3 GPU during early boot */
    bios_grid_t g;
    bios_ui_render(&st, &g);
    char row6[BIOS_COLS + 1], row7[BIOS_COLS + 1], row10[BIOS_COLS + 1], row11[BIOS_COLS + 1], row23[BIOS_COLS + 1];
    for (int c = 0; c < BIOS_COLS; c++) {
        row6[c]  = (char)g.cells[6][c].ch;
        row7[c]  = (char)g.cells[7][c].ch;
        row10[c] = (char)g.cells[10][c].ch;
        row11[c] = (char)g.cells[11][c].ch;
        row23[c] = (char)g.cells[23][c].ch;
    }
    row6[BIOS_COLS]  = '\0';
    row7[BIOS_COLS]  = '\0';
    row10[BIOS_COLS] = '\0';
    row11[BIOS_COLS] = '\0';
    row23[BIOS_COLS] = '\0';
    CHECK(strstr(row6,  "Memory Test     : WAIT") != NULL);
    CHECK(strstr(row7,  "Extended Memory : WAIT") != NULL);
    CHECK(strstr(row10, "VirtIO Driver Stack... WAIT") != NULL);
    CHECK(strstr(row10, "WARN") == NULL);
    CHECK(strstr(row11, "Stage-3 GPU Portal") != NULL && strstr(row11, "WAIT") != NULL);
    CHECK(strstr(row23, "Initializing Host Drivers") != NULL);

    /* Pressing DEL while post_hold_boot is true queues Setup instead of entering prematurely */
    CHECK(bios_ui_handle_key(&st, BKEY_DEL) == BACT_NONE);
    CHECK(st.screen == BSCR_POST && st.post_entering_setup);
    bios_ui_render(&st, &g);
    for (int c = 0; c < BIOS_COLS; c++) row23[c] = (char)g.cells[23][c].ch;
    row23[BIOS_COLS] = '\0';
    CHECK(strstr(row23, "[Entering SETUP...]") != NULL);
    st.post_entering_setup = false;

    /* Once real config & host become ready, WAIT resolves to real memory OK & driver status */
    st.post_wait_config = false;
    st.post_hold_boot   = false;
    st.post_ready_ms    = 0u;
    bios_ui_render(&st, &g);
    for (int c = 0; c < BIOS_COLS; c++) {
        row6[c]  = (char)g.cells[6][c].ch;
        row7[c]  = (char)g.cells[7][c].ch;
        row10[c] = (char)g.cells[10][c].ch;
        row11[c] = (char)g.cells[11][c].ch;
    }
    row6[BIOS_COLS]  = '\0';
    row7[BIOS_COLS]  = '\0';
    row10[BIOS_COLS] = '\0';
    row11[BIOS_COLS] = '\0';
    CHECK(strstr(row6,  "3145728K OK") != NULL);
    CHECK(strstr(row7,  "33554432K OK") != NULL);
    CHECK(strstr(row10, "WARN (No KVM / TCG)") != NULL);
    CHECK(strstr(row11, "Stage-2 2D Fallback Active") != NULL);
    CHECK(bios_ui_tick(&st, 2500u) == BACT_NONE);
    CHECK(bios_ui_tick(&st, 2400u) == BACT_NONE);
    CHECK(bios_ui_tick(&st, 200u) == BACT_BOOT);

    /* DEL now enters BSCR_MAIN immediately once post_hold_boot is false */
    st.post_ready_ms = 0u;
    CHECK(bios_ui_handle_key(&st, BKEY_DEL) == BACT_NONE);
    CHECK(st.screen == BSCR_MAIN);
    st.screen = BSCR_POST;
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_BOOT);
}

/* ==================== 26. Dirty Flag Clears When Reverted to Loaded Baseline ==================== */
static void test_dirty_clears_when_reverted_to_baseline(void) {
    char dir[128], path[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/conf", dir);
    write_text(path, "WIN98_RAM_MB=\"3072\"\nWIN98_CPU_PIN=\"auto\"\n");

    bios_config_t cfg;
    CHECK(bios_config_load(&cfg, path) == 0);
    CHECK(!bios_config_is_dirty(&cfg) && bios_config_dirty_count(&cfg) == 0);

    int ram_idx = bios_find_item_by_key("WIN98_RAM_MB");
    int pin_idx = bios_find_item_by_key("WIN98_CPU_PIN");
    int iso_idx = bios_find_item_by_key("WIN98_BOOT_ISO");
    int orig_ram = cfg.val_idx[ram_idx];

    /* Cycle away then back -> dirty must clear to 0 */
    bios_config_cycle(&cfg, ram_idx, +1);
    CHECK(cfg.dirty[ram_idx] && bios_config_dirty_count(&cfg) == 1);
    bios_config_set_idx(&cfg, ram_idx, orig_ram);
    CHECK(!cfg.dirty[ram_idx] && bios_config_dirty_count(&cfg) == 0);

    /* Mount ISO then eject back to empty -> dirty must clear to 0 */
    CHECK(bios_config_set_path(&cfg, iso_idx, "/home/test/Downloads/test.iso"));
    CHECK(cfg.dirty[iso_idx] && bios_config_dirty_count(&cfg) == 1);
    CHECK(bios_config_set_path(&cfg, iso_idx, ""));
    CHECK(!cfg.dirty[iso_idx] && bios_config_dirty_count(&cfg) == 0);

    /* Change item then Load Optimized Defaults back to original -> dirty clears to 0 */
    bios_config_cycle(&cfg, pin_idx, +1);
    CHECK(cfg.dirty[pin_idx] && bios_config_dirty_count(&cfg) == 1);
    bios_config_load_optimized(&cfg);
    CHECK(!cfg.dirty[pin_idx] && bios_config_dirty_count(&cfg) == 0);

    /* Save a non-default value -> new baseline updates cleanly */
    char err[128] = { 0 };
    bios_config_cycle(&cfg, pin_idx, +1);
    int saved_pin = cfg.val_idx[pin_idx];
    CHECK(bios_config_save_atomic(&cfg, path, err, sizeof(err)) == 0);
    CHECK(!bios_config_is_dirty(&cfg));
    bios_config_cycle(&cfg, pin_idx, +1);
    CHECK(cfg.dirty[pin_idx]);
    bios_config_set_idx(&cfg, pin_idx, saved_pin);
    CHECK(!cfg.dirty[pin_idx] && bios_config_dirty_count(&cfg) == 0);

    unlink(path);
    rmdir(dir);
}

/* ==================== 27. Crash Log Tab, Upload Confirm -> QR Screen & VGA Blit ==================== */
static int mock_upload_crash_ok(const char *log_dir, bios_qr_result_t *out) {
    (void)log_dir;
    memset(out, 0, sizeof(*out));
    out->ok = true;
    snprintf(out->provider, sizeof(out->provider), "dpaste.org");
    snprintf(out->paste_url, sizeof(out->paste_url), "https://dpaste.org/AbCdE");
    snprintf(out->issue_url, sizeof(out->issue_url),
             "https://github.com/clownpiece420/98-Forever/issues/new?title=Crash");
    snprintf(out->zip_path, sizeof(out->zip_path), "/var/log/win98-appliance/crashes/crash-1.zip");
    snprintf(out->signature, sizeof(out->signature), "win98-guest-reset EIP=0xC0031234");
    out->qr_size = 29;
    for (int r = 0; r < 29; r++) {
        for (int c = 0; c < 29; c++) {
            out->qr_bits[r][c] = (uint8_t)((r + c) & 1);
        }
    }
    return 0;
}

static int mock_upload_crash_fail(const char *log_dir, bios_qr_result_t *out) {
    (void)log_dir;
    memset(out, 0, sizeof(*out));
    snprintf(out->error_msg, sizeof(out->error_msg), "Network unreachable");
    return -EHOSTUNREACH;
}

static int mock_check_update_avail(char *msg, size_t sz, bool *avail, char *lat, size_t lsz) {
    snprintf(msg, sz, "Update v1.2.0 available! Press [I] to install.");
    if (avail) *avail = true;
    if (lat) snprintf(lat, lsz, "1.2.0");
    return 0;
}

static int mock_apply_update_ok(char *msg, size_t sz) {
    snprintf(msg, sz, "Update installed & QCOW2 snapshotted!");
    return 0;
}

static void test_crash_qr_and_updater_ui(void) {
    char dir[128], cpath[256];
    make_temp_dir(dir, sizeof(dir));
    snprintf(cpath, sizeof(cpath), "%s/last-crash.log", dir);
    write_text(cpath, "=== WIN98 RING-0 CRASH CAPTURE ===\nResolved linear: EIP=0xC0031234\n");

    bios_config_t cfg;
    bios_config_init_defaults(&cfg);
    CHECK(bios_find_item_by_key("WIN98_AUTO_UPDATE_CHECK") >= 0);
    CHECK(bios_find_item_by_key("WIN98_UPDATE_CHANNEL") >= 0);

    bios_sysinfo_t sys;
    memset(&sys, 0, sizeof(sys));
    snprintf(sys.appliance_ver, sizeof(sys.appliance_ver), "1.0.0");
    sys.has_crash_log = true;

    bios_runtime_ctx_t rt = {
        .log_dir      = dir,
        .upload_crash = mock_upload_crash_ok,
        .check_update = mock_check_update_avail,
        .apply_update = mock_apply_update_ok,
    };
    bios_state_t st;
    bios_ui_init(&st, &cfg, &sys, false);
    bios_ui_set_runtime(&st, &rt);

    /* 5th Log Viewer tab opens last-crash.log cleanly */
    bios_ui_open_logview(&st, 0);
    CHECK(bios_ui_handle_key(&st, BKEY_5) == BACT_NONE);
    CHECK(st.log_tab == 4 && st.log_buf.file_found && st.log_buf.count == 2);
    CHECK(strstr(st.log_buf.lines[1], "EIP=0xC0031234") != NULL);

    /* [U] -> BSCR_CONFIRM_UPLOAD -> [N] cancels back to BSCR_LOGVIEW */
    CHECK(bios_ui_handle_key(&st, BKEY_U) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_UPLOAD);
    CHECK(bios_ui_handle_key(&st, BKEY_N) == BACT_NONE);
    CHECK(st.screen == BSCR_LOGVIEW);

    /* [U] -> [Y] -> BSCR_CRASH_QR with VGA pixel QR overlay */
    CHECK(bios_ui_handle_key(&st, BKEY_U) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_Y) == BACT_NONE);
    CHECK(st.screen == BSCR_CRASH_QR && st.crash_qr.ok && st.crash_qr.qr_size == 29);

    bios_grid_t grid;
    bios_ui_render(&st, &grid);
    CHECK(grid.draw_qr && grid.qr_size == 29);
    bios_vga_fb_t *vga = calloc(1, sizeof(*vga));
    CHECK(vga != NULL);
    if (vga) {
        bios_vga_rasterize(&grid, vga);
        /* Verify both pure white quiet zone and pure black QR modules were blitted in right pane */
        int white_px = 0, black_px = 0;
        for (int y = 60; y < 330; y++) {
            for (int x = 400; x < 700; x++) {
                uint32_t p = vga->pixels[y * BIOS_VGA_W + x];
                if (p == 0xFFFFFFu) white_px++;
                else if (p == 0x000000u) black_px++;
            }
        }
        CHECK(white_px > 5000 && black_px > 5000);
        free(vga);
    }

    CHECK(bios_ui_handle_key(&st, BKEY_ESC) == BACT_NONE);
    CHECK(st.screen == BSCR_LOGVIEW);

    /* Offline upload error shows BSCR_MESSAGE modal safely */
    st.rt.upload_crash = mock_upload_crash_fail;
    CHECK(bios_ui_handle_key(&st, BKEY_U) == BACT_NONE);
    CHECK(bios_ui_handle_key(&st, BKEY_Y) == BACT_NONE);
    CHECK(st.screen == BSCR_MESSAGE && st.msg_is_error);
    CHECK(bios_ui_handle_key(&st, BKEY_ENTER) == BACT_NONE);
    CHECK(st.screen == BSCR_LOGVIEW);

    /* Network screen [U] check update -> [I] confirm -> [Y] apply update */
    st.screen = BSCR_NETWORK;
    CHECK(bios_ui_handle_key(&st, BKEY_U) == BACT_NONE);
    CHECK(st.sys.update_available && strcmp(st.sys.update_latest, "1.2.0") == 0);
    CHECK(bios_ui_handle_key(&st, BKEY_I) == BACT_NONE);
    CHECK(st.screen == BSCR_CONFIRM_UPDATE);
    CHECK(bios_ui_handle_key(&st, BKEY_Y) == BACT_NONE);
    CHECK(st.screen == BSCR_NETWORK && !st.sys.update_available);
    CHECK(strcmp(st.sys.appliance_ver, "1.2.0") == 0);

    /* Extended key parser check for 5, U, I */
    CHECK(bios_io_parse_seq((const uint8_t *)"5", 1) == BKEY_5);
    CHECK(bios_io_parse_seq((const uint8_t *)"u", 1) == BKEY_U);
    CHECK(bios_io_parse_seq((const uint8_t *)"I", 1) == BKEY_I);

    unlink(cpath);
    rmdir(dir);
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--qemu-img-e2e") == 0) {
        return run_qemu_img_e2e(argv[2]);
    }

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
    RUN_TEST(test_media_path_validation_and_staged_security);
    RUN_TEST(test_legacy_auto_poweroff_compat);
    RUN_TEST(test_backup_parser_and_tag_security);
    RUN_TEST(test_backup_ui_mock_workflows_and_f9);
    RUN_TEST(test_log_viewer_ansi_strip_tail_and_ui);
    RUN_TEST(test_media_picker_ui_and_scanner);
    RUN_TEST(test_network_screen_and_cpu_topology_render);
    RUN_TEST(test_io_extended_keys);
    RUN_TEST(test_early_boot_post_hold_and_entering_setup);
    RUN_TEST(test_dirty_clears_when_reverted_to_baseline);
    RUN_TEST(test_crash_qr_and_updater_ui);
    printf("Result: %d/%d tests passed\n", g_tests_run - g_tests_failed, g_tests_run);
    return g_tests_failed == 0 ? 0 : 1;
}
