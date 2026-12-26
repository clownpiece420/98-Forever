/*
 * bios_backup.h - Baka-Proof Backup Manager (QCOW2 snapshots, golden restore & disk check)
 *
 * Uses strict fork()+execvp("qemu-img", ...) with zero shell interpolation and a
 * mockable vtable so every UI workflow can be unit-tested in-process AND tested
 * end-to-end against real QCOW2 images.
 */
#ifndef CIRNO_BIOS_BACKUP_H
#define CIRNO_BIOS_BACKUP_H

#include <stdbool.h>
#include <stddef.h>

#define BIOS_MAX_SNAPS 32

typedef struct {
    char id[16];
    char tag[48];
    char vm_size[16];
    char date[24];
} bios_snap_entry_t;

typedef struct {
    bios_snap_entry_t entries[BIOS_MAX_SNAPS];
    int               count;
    bool              disk_exists;
    bool              golden_exists;
    bool              vm_running;
    char              err_msg[160];
} bios_backup_list_t;

typedef struct {
    int (*list)(const char *disk_path, const char *golden_path, bios_backup_list_t *out);
    int (*create_snap)(const char *disk_path, const char *tag, char *msg, size_t msg_sz);
    int (*apply_snap)(const char *disk_path, const char *tag, char *msg, size_t msg_sz);
    int (*delete_snap)(const char *disk_path, const char *tag, char *msg, size_t msg_sz);
    int (*restore_golden)(const char *disk_path, const char *golden_path,
                          const char *resync_flag, char *msg, size_t msg_sz);
    int (*check_disk)(const char *disk_path, char *msg, size_t msg_sz);
} bios_backup_ops_t;

const bios_backup_ops_t *bios_backup_default_ops(void);

/* Pure helpers exposed for unit testing */
bool bios_snap_tag_is_safe(const char *tag);
void bios_backup_make_auto_tag(char *out, size_t sz);
int  bios_backup_parse_snapshot_list(const char *text, bios_backup_list_t *out);
bool bios_backup_is_vm_running(const char *qmp_sock_path);

#endif /* CIRNO_BIOS_BACKUP_H */
