/*
 * tray_proto.h - Wire Protocol between Host portal-trayd and Win98 tray98.exe
 *
 * Covers:
 *   #27 - System Tray Integration (Host Network/Wi-Fi, Audio Switcher, USB,
 *         Linux StatusNotifierItem / XEmbed icons + dbusmenu popup menus)
 *   #29 - Desktop Notifications Bridge (org.freedesktop.Notifications -> Toasts)
 *   #32 - Win98 Host System Monitor & Process Manager Utility
 *   #65 - Seamless .deb Package Installer & Native Win98 Setup Wizard
 *
 * Transport: TCP localhost 127.0.0.1:9900 (Win98 QEMU SLiRP: 10.0.2.2:9900)
 * Byte order: Little-endian, 1-byte packed.
 */
#ifndef TRAY_PROTO_H
#define TRAY_PROTO_H

#include <stdint.h>

#define TRAY_MAGIC          0x59415254u  /* 'TRAY' */
#define TRAY_DEFAULT_PORT   9900u
#define TRAY_MAX_PAYLOAD    65536u
#define TRAY_MAX_CLIP_BYTES (8u * 1024u * 1024u) /* Up to 8 MB for TMSG_CLIP_IMG (#50) */

/* Well-known host icon IDs (Linux SNI / XEmbed icons start at 100+) */
#define TRAY_ID_HOST_NET    1u
#define TRAY_ID_HOST_AUDIO  2u
#define TRAY_ID_HOST_USB    3u
#define TRAY_ID_HOST_SYSMON 4u
#define TRAY_ID_LINUX_BASE  100u

/* Icon kinds */
#define TKIND_HOST_NET      0u
#define TKIND_HOST_AUDIO    1u
#define TKIND_HOST_USB      2u
#define TKIND_HOST_SYSMON   3u
#define TKIND_LINUX_SNI     4u
#define TKIND_LINUX_XEMBED  5u

/* Message types: Host -> Win98 */
#define TMSG_ICON_SET       1u
#define TMSG_ICON_DEL       2u
#define TMSG_MENU_SHOW      3u
#define TMSG_NOTIFY         4u
#define TMSG_WIFI_STATE     5u
#define TMSG_SYSMON_DATA    6u
#define TMSG_ACTION_RESULT  7u
#define TMSG_OPEN_DIALOG    8u   /* Host asks tray98 to open Wi-Fi or SysMon dialog */
#define TMSG_CLIP_IMG       9u   /* Host pushes composited screenshot BGR24 -> Win98 CF_DIB (#50) */
#define TMSG_GET_FG_RECT    10u  /* Host queries active Win98 window rect + fullscreen state (#50) */
#define TMSG_DEB_INFO       11u  /* Host opens/populates Win98 .deb Setup Wizard (#65) */
#define TMSG_DEB_PROGRESS   12u  /* Host streams live APT install/remove progress & log (#65) */
#define TMSG_GUEST_SHUTDOWN 13u  /* Host requests clean Win98SE shutdown (power button / service stop) */
#define TMSG_MEDIA_STATE    14u  /* Host pushes live CD/Floppy/Host Drives/Virtual Disks state (#71) */
#define TMSG_TIME_SYNC      15u  /* Host pushes NTP/wall-clock local time -> Win98 SetLocalTime (#53) */
#define TMSG_POWER_STATE    16u  /* Host pushes screensaver/DPMS inhibit & wake state -> Win98 (#30) */
#define TMSG_FILE_PICK_REQ  17u  /* Host requests native Win98 Open/Save/Folder dialog (XDG FileChooser) */
#define TMSG_FILE_PICK_CANCEL 18u /* Host cancels an active Win98 file picker dialog */

/* Message types: Win98 -> Host */
#define TMSG_HELLO          100u
#define TMSG_ICON_CLICK     101u
#define TMSG_MENU_SELECT    102u
#define TMSG_NOTIFY_CLICK   103u
#define TMSG_WIFI_REQ       104u
#define TMSG_SYSMON_REQ     105u
#define TMSG_FG_RECT        106u /* Win98 replies with GetForegroundWindow rect + fullscreen flag */
#define TMSG_DEB_REQ        107u /* Win98 user confirms Install / Remove / Launch / Cancel (#65) */
#define TMSG_MEDIA_REQ      108u /* Win98 Drives & Media Control Panel action request (#71) */
#define TMSG_TIME_SET       109u /* Win98 user changed clock (WM_TIMECHANGE) -> sync host & CMOS (#53) */
#define TMSG_POWER_SYNC     110u /* Win98 reports monitor-off timeout, screensaver state & gamepad activity (#30) */
#define TMSG_FILE_PICK_RES  111u /* Win98 replies with selected path(s) or cancel from FileChooser */

/* Click button codes */
#define TCLICK_LEFT         0u
#define TCLICK_RIGHT        1u
#define TCLICK_DBLCLICK     2u

/* Popup menu entry flags */
#define TMENU_SEP           0x01u
#define TMENU_DISABLED      0x02u
#define TMENU_CHECKED       0x04u
#define TMENU_SUBMENU       0x08u

/* Dialog open IDs */
#define TDLG_WIFI           1u
#define TDLG_SYSMON         2u
#define TDLG_MEDIA          3u

/* Wi-Fi request opcodes */
#define TWIFI_REFRESH       0u
#define TWIFI_SCAN          1u
#define TWIFI_CONNECT       2u
#define TWIFI_DISCONNECT    3u
#define TWIFI_FORGET        4u
#define TWIFI_TOGGLE_POWER  5u

/* System Monitor request opcodes */
#define TSYSMON_POLL        0u
#define TSYSMON_KILL_TERM   1u
#define TSYSMON_KILL_KILL   2u
#define TSYSMON_FOCUS_SLOT  3u
#define TSYSMON_OPEN_TERM   4u
#define TSYSMON_SET_SCHED   5u   /* target_pid = TSCHED_* bitmask to enforce live + persist for session */

/* Host Portal98 CPU/Nice scheduling policy flags */
#define TSCHED_PIN_PORTAL   0x01u  /* Pin Portal98 Linux apps to non-vCPU host cores */
#define TSCHED_NICE0_PORTAL 0x02u  /* Enforce nice 0 on Portal98 Linux apps */
#define TSCHED_VCPU_PINNED  0x04u  /* Read-only: Win98 vCPU pinning is active */

#define TSYSMON_MAX_PROCS   64u

/* Action result target */
#define TRES_GENERAL        0u
#define TRES_WIFI           1u
#define TRES_SYSMON         2u
#define TRES_MEDIA          3u

/* Drives & Media Control Panel constants (#71) */
#define TMEDIA_MAX_HDRIVES  12u
#define TMEDIA_MAX_VDISKS   6u
#define TMEDIA_MAX_NDRIVES  8u

#define TMEDIA_FLAG_RO      0x01u
#define TMEDIA_FLAG_NFS     0x02u /* On TMEDIA_NDRV_MOUNT: 0 = SMB/CIFS, 1 = NFS */

#define TMEDIA_REFRESH      0u
#define TMEDIA_CD_MOUNT     1u
#define TMEDIA_CD_PHYS      2u
#define TMEDIA_CD_EJECT     3u
#define TMEDIA_FLP_MOUNT    4u
#define TMEDIA_FLP_EJECT    5u
#define TMEDIA_HDRV_MOUNT   6u
#define TMEDIA_HDRV_UNMOUNT 7u
#define TMEDIA_VDISK_ATTACH 8u
#define TMEDIA_VDISK_CREATE 9u
#define TMEDIA_VDISK_DETACH 10u
#define TMEDIA_NDRV_MOUNT   11u
#define TMEDIA_NDRV_UNMOUNT 12u

/* Host <-> Guest Clock Sync flags (#53) */
#define TTIME_FLAG_NTP_SYNCED 0x01u

/* Host <-> Guest Monitor Sleep / DPMS & Screensaver Inhibit flags (#30) */
#define TPWR_FLAG_SS_RUNNING  0x01u /* Win98 screensaver is currently running */
#define TPWR_FLAG_FORCE_OFF   0x02u /* Explicit Win98 monitor power-off request */
#define TPWR_FLAG_FORCE_ON    0x04u /* Explicit Win98 monitor wake request */
#define TPWR_FLAG_GAMEPAD_ACT 0x08u /* Active Win98 joystick/gamepad movement detected */

/* Native Win98 SE XDG FileChooser Portal constants (proto v8+) */
#define TFILE_OP_OPEN           0u    /* COMDLG32 GetOpenFileNameA */
#define TFILE_OP_SAVE           1u    /* COMDLG32 GetSaveFileNameA */
#define TFILE_OP_DIR            2u    /* SHELL32 SHBrowseForFolderA */

#define TFILE_FLAG_MULTIPLE     0x01u /* OFN_ALLOWMULTISELECT | OFN_EXPLORER */
#define TFILE_FLAG_OVERWRITE    0x02u /* OFN_OVERWRITEPROMPT (SaveFile) */

#define TFILE_RES_OK            0u    /* User selected path(s) */
#define TFILE_RES_CANCEL        1u    /* User cancelled dialog */
#define TFILE_RES_ERR           2u    /* Error / unsupported / busy */

#define TFILE_MAX_FILTER_BYTES  4096u
#define TFILE_MAX_RES_BYTES     32768u

/* Seamless .deb Package Setup Wizard constants (#65) */
#define TDEB_MAX_SM_FOLDERS 24u
#define TDEB_FOLDER_LEN     64u

#define TDEB_ACT_INSTALL    0u   /* Package not currently installed */
#define TDEB_ACT_UPGRADE    1u   /* Different version already installed */
#define TDEB_ACT_REINSTALL  2u   /* Exact same version already installed */

#define TDEB_OP_INSTALL     1u
#define TDEB_OP_REMOVE      2u
#define TDEB_OP_LAUNCH      3u
#define TDEB_OP_CANCEL      4u
#define TDEB_OP_REBOOT      5u   /* Request clean Win98 shutdown + host reboot */

#define TDEB_FLAG_DESKTOP   0x01u
#define TDEB_FLAG_STARTMENU 0x02u

#define TDEB_STAGE_RUNNING   0u
#define TDEB_STAGE_DONE_OK   1u
#define TDEB_STAGE_DONE_ERR  2u
#define TDEB_STAGE_REBOOTING 3u  /* Host armed pending-host-reboot -> guest calls ExitWindowsEx */

#define TDEB_PFLAG_NEEDS_REBOOT 0x0001u /* Show "Restart Host Now" button on Finish page */

#pragma pack(push, 1)

typedef struct tray_hdr {
    uint32_t magic;
    uint16_t type;
    uint16_t flags;
    uint32_t len;
} tray_hdr_t;

typedef struct tray_icon_set {
    uint32_t id;
    uint8_t  kind;
    uint8_t  has_pixels;      /* 1 = 16x16x4 BGRA pixels follow immediately (1024 bytes) */
    uint16_t pad;
    char     tooltip[64];     /* Win98 Shell_NotifyIcon szTip is 64 chars incl. NUL */
    /* Optional: uint8_t bgra16[1024] */
} tray_icon_set_t;

typedef struct tray_icon_del {
    uint32_t id;
} tray_icon_del_t;

typedef struct tray_menu_item {
    uint32_t item_id;         /* Unique ID passed back in TMSG_MENU_SELECT */
    uint32_t parent_id;       /* 0 = root menu, else item_id of parent submenu */
    uint8_t  flags;           /* TMENU_* bitmask */
    uint8_t  pad[3];
    char     label[64];       /* CP1252 menu item label */
} tray_menu_item_t;

typedef struct tray_menu_show {
    uint32_t icon_id;
    int16_t  x;
    int16_t  y;
    uint16_t count;
    uint16_t pad;
    /* Followed by count * tray_menu_item_t */
} tray_menu_show_t;

typedef struct tray_notify {
    uint32_t nid;
    uint32_t timeout_ms;      /* e.g. 5000 */
    uint16_t has_icon;        /* 1 = 32x32x4 BGRA pixels follow immediately (4096 bytes) */
    uint16_t pad;
    char     app[48];
    char     title[96];
    char     body[256];
    /* Optional: uint8_t bgra32[4096] */
} tray_notify_t;

typedef struct tray_wifi_net {
    char     ssid[64];
    char     security[16];    /* "WPA2", "Open", "802.1X", etc. */
    uint8_t  signal;          /* 0..100 */
    uint8_t  connected;       /* 1 if currently connected */
    uint8_t  known;           /* 1 if saved profile exists */
    uint8_t  pad;
} tray_wifi_net_t;

typedef struct tray_wifi_state {
    uint8_t  eth_up;
    uint8_t  wifi_present;
    uint8_t  wifi_powered;
    uint8_t  wifi_connected;
    uint8_t  scanning;
    uint8_t  net_count;
    uint16_t pad;
    char     eth_iface[24];
    char     eth_ip[32];
    char     wifi_iface[24];
    char     wifi_ssid[64];
    char     wifi_ip[32];
    char     status_text[96];
    /* Followed by net_count * tray_wifi_net_t */
} tray_wifi_state_t;

typedef struct tray_proc_info {
    uint32_t pid;
    uint16_t cpu_x10;         /* Live delta CPU% x10 (e.g. 125 = 12.5%) */
    uint16_t mem_mb;
    int16_t  slot_id;         /* >=0 if Stage-3 portal session, -1 otherwise */
    uint8_t  is_portal;
    int8_t   nice_val;        /* Linux nice (-20..19) */
    uint32_t cpu_mask;        /* Allowed CPU bitmask (bit i = logical CPU i) */
    char     name[40];
    char     desc[72];
} tray_proc_info_t;

typedef struct tray_sysmon_data {
    uint16_t cpu_pct_x10;     /* 0..1000 */
    uint16_t gpu_pct;         /* 0..100 */
    uint16_t gpu_temp_c;      /* Celsius */
    uint16_t gpu_power_w;     /* Watts */
    uint32_t ram_used_mb;
    uint32_t ram_total_mb;
    uint32_t vram_used_mb;
    uint32_t vram_total_mb;
    uint32_t uptime_sec;
    uint16_t portal_count;
    uint16_t proc_count;
    char     cpu_model[64];
    char     gpu_model[64];
    char     lan_ip[32];
    uint8_t  sched_flags;     /* TSCHED_* live host policy */
    uint8_t  ncpus;           /* Total online host logical CPUs */
    uint8_t  vcpu_core;       /* Win98 vCPU pinned core (0xFF if unpinned) */
    uint8_t  pad_sched;
    /* Followed by proc_count * tray_proc_info_t */
} tray_sysmon_data_t;

typedef struct tray_action_result {
    uint8_t  ok;
    uint8_t  target;          /* TRES_* */
    uint16_t pad;
    char     msg[160];
} tray_action_result_t;

typedef struct tray_open_dialog {
    uint8_t  dialog_id;       /* TDLG_* */
    uint8_t  pad[3];
} tray_open_dialog_t;

typedef struct tray_hello {
    uint32_t version;
    uint32_t flags;
} tray_hello_t;

typedef struct tray_icon_click {
    uint32_t id;
    uint8_t  button;          /* TCLICK_* */
    uint8_t  pad[3];
    int16_t  x;
    int16_t  y;
} tray_icon_click_t;

typedef struct tray_menu_select {
    uint32_t icon_id;
    uint32_t item_id;
} tray_menu_select_t;

typedef struct tray_notify_click {
    uint32_t nid;
    uint8_t  action;          /* 0 = click body, 1 = close/dismiss */
    uint8_t  pad[3];
} tray_notify_click_t;

typedef struct tray_wifi_req {
    uint8_t  op;              /* TWIFI_* */
    uint8_t  pad[3];
    char     ssid[64];
    char     passphrase[128];
} tray_wifi_req_t;

typedef struct tray_sysmon_req {
    uint8_t  op;              /* TSYSMON_* */
    uint8_t  pad[3];
    uint32_t target_pid;      /* or slot_id for TSYSMON_FOCUS_SLOT */
} tray_sysmon_req_t;

typedef struct tray_clip_img {
    uint16_t width;
    uint16_t height;
    uint32_t reserved;
    /* Followed by width * height * 3 tightly packed top-down BGR24 bytes */
} tray_clip_img_t;

typedef struct tray_fg_rect_req {
    uint32_t req_id;
} tray_fg_rect_req_t;

typedef struct tray_fg_rect_resp {
    uint32_t req_id;
    int16_t  left;
    int16_t  top;
    int16_t  right;
    int16_t  bottom;
    uint8_t  valid;           /* 1 = valid non-desktop foreground window */
    uint8_t  is_fullscreen;   /* 1 = exclusive fullscreen window covering entire screen */
    uint16_t pad;
} tray_fg_rect_resp_t;

typedef struct tray_deb_info {
    uint32_t session_id;
    uint32_t installed_size_kb;
    uint8_t  action_hint;          /* TDEB_ACT_* */
    uint8_t  has_gui_app;          /* 1 = package provides GUI .desktop app(s) */
    uint8_t  default_desktop;      /* 1 = pre-check Desktop shortcut checkbox */
    uint8_t  default_startmenu;    /* 1 = pre-check Start Menu shortcut checkbox */
    uint8_t  folder_count;         /* 0..TDEB_MAX_SM_FOLDERS trailing char[64] items */
    uint8_t  has_icon;             /* 1 = 32x32x4 BGRA pixels (4096 bytes) follow folder list */
    uint16_t pad;
    char     pkg_name[64];
    char     app_title[64];
    char     pkg_ver[48];
    char     pkg_arch[24];
    char     installed_ver[48];
    char     maintainer[64];
    char     deb_display[128];
    char     default_sm_folder[64];
    char     description[384];
    /* Followed by:
     *   folder_count * char[TDEB_FOLDER_LEN]
     *   optional uint8_t bgra32[4096] when has_icon == 1
     */
} tray_deb_info_t;

typedef struct tray_deb_progress {
    uint32_t session_id;
    uint8_t  pct;                  /* 0..100 */
    uint8_t  stage;                /* TDEB_STAGE_* */
    uint8_t  can_launch;           /* 1 = show "Launch <name> now" on Finish page */
    uint8_t  is_remove;            /* 1 = operation was package removal */
    uint16_t log_len;              /* Bytes of CP1252 log text appended immediately after struct */
    uint16_t extra_flags;          /* TDEB_PFLAG_* bitmask (0 = none; 100% wire-compatible with pad) */
    char     status_line[96];
    char     launch_slug[32];
    char     launch_name[64];
    /* Followed by log_len bytes of CP1252 text (CRLF line endings) */
} tray_deb_progress_t;

typedef struct tray_deb_req {
    uint32_t session_id;
    uint8_t  op;                   /* TDEB_OP_* */
    uint8_t  flags;                /* TDEB_FLAG_* */
    uint16_t pad;
    char     start_menu_folder[64];
    char     launch_slug[32];
} tray_deb_req_t;

/* Drives & Media Control Panel payloads (#71) */
typedef struct tray_media_hdrive {
    char     dev[24];              /* e.g. "sdb1", "nvme1n1p2" */
    char     label[32];            /* Partition label or sanitized name */
    char     fs[16];               /* e.g. "ntfs", "exfat", "ext4", "vfat" */
    char     share[32];            /* 9P share name suffix: "DRV_<SafeLabel>" */
    uint32_t size_mb;              /* Partition size in MiB */
    uint8_t  mounted;              /* 1 = explicitly mounted in .win98-drives */
    uint8_t  readonly;             /* 1 = mounted read-only */
    char     drive_letter;         /* 'M'..'Z' when mounted, 0 otherwise */
    uint8_t  removable;            /* 1 = USB / removable drive */
} tray_media_hdrive_t;

typedef struct tray_media_vdisk {
    char     path[192];            /* Display path */
    char     format[12];           /* "qcow2", "raw", "vmdk", "vpc" */
    uint32_t size_mb;              /* Virtual disk size in MiB */
    uint8_t  scsi_id;              /* vioscsi9 target ID (2..7) */
    uint8_t  readonly;             /* 1 = read-only */
    uint8_t  active_in_vm;         /* 1 = active in running QEMU, 0 = pending Win98 restart */
    uint8_t  pad;
} tray_media_vdisk_t;

typedef struct tray_media_ndrive {
    char     proto[8];             /* "SMB" or "NFS" */
    char     share[32];            /* 9P share name: "DRV_net_..." */
    char     target[152];          /* Display path: "\\server\share" or "server:/export" */
    uint8_t  mounted;              /* 1 = active network mount */
    uint8_t  readonly;             /* 1 = mounted read-only */
    char     drive_letter;         /* 'E'..'Z' */
    uint8_t  pad[5];
} tray_media_ndrive_t;

typedef struct tray_media_state {
    uint8_t  cd_inserted;          /* 1 = ISO or physical CD inserted in cdrom0 */
    uint8_t  cd_is_phys;           /* 1 = physical /dev/sr* attached */
    uint8_t  cd_phys_avail;        /* 1 = host has a physical /dev/sr* drive */
    uint8_t  flp_inserted;         /* 1 = floppy image inserted in floppy0 */
    uint8_t  flp_ro;               /* 1 = floppy is read-only */
    uint8_t  hdrive_count;         /* 0..TMEDIA_MAX_HDRIVES */
    uint8_t  vdisk_count;          /* 0..TMEDIA_MAX_VDISKS */
    uint8_t  vdisk_reboot_req;     /* 1 = extra-disks.json differs from live QEMU targets */
    char     cd_label[160];        /* Friendly Win98/basename of current CD/ISO */
    char     cd_phys_dev[32];      /* e.g. "/dev/sr0" or "" */
    char     flp_label[160];       /* Friendly Win98/basename of current floppy image */
    char     default_disk_dir[128];/* Hint for where created disks are saved */
    uint8_t  ndrive_count;         /* 0..TMEDIA_MAX_NDRIVES (proto v7+) */
    uint8_t  cifs_avail;           /* 1 = /sbin/mount.cifs installed on host */
    uint8_t  nfs_avail;            /* 1 = /sbin/mount.nfs installed on host */
    uint8_t  pad_net;
    /* Followed by:
     *   hdrive_count * tray_media_hdrive_t
     *   vdisk_count  * tray_media_vdisk_t
     *   ndrive_count * tray_media_ndrive_t (proto v7+)
     */
} tray_media_state_t;

typedef struct tray_media_req {
    uint8_t  op;                   /* TMEDIA_* */
    uint8_t  flags;                /* TMEDIA_FLAG_* */
    uint16_t pad;
    uint32_t param;                /* Size in GB (CREATE), drive letter ASCII (MOUNT), or idx (DETACH) */
    char     arg[64];              /* dev ("sdb1") or share ("DRV_net_...") */
    char     path[260];            /* Win98/Linux file path or SMB/NFS share target */
    char     user[64];             /* Optional SMB username (proto v7+) */
    char     pass[64];             /* Optional SMB password (proto v7+, never persisted) */
    char     domain[32];           /* Optional SMB domain/workgroup (proto v7+) */
} tray_media_req_t;

/* Host <-> Guest Clock Synchronization (#53) */
typedef struct tray_time_msg {
    uint16_t year;                 /* 1998..2099 */
    uint8_t  month;                /* 1..12 */
    uint8_t  day;                  /* 1..31 */
    uint8_t  hour;                 /* 0..23 */
    uint8_t  minute;               /* 0..59 */
    uint8_t  second;               /* 0..59 */
    uint8_t  flags;                /* TTIME_FLAG_* */
} tray_time_msg_t;

/* Host -> Guest Screensaver & Display Power Inhibit (#30) */
typedef struct tray_power_state {
    uint8_t  inhibit;              /* 1 = inhibit Win98 screensaver & monitor off, 0 = allow idle */
    uint8_t  force_wake;           /* 1 = dismiss active screensaver / simulate activity */
    uint16_t pad;
} tray_power_state_t;

/* Guest -> Host Monitor Sleep / DPMS & Idle Sync (#30) */
typedef struct tray_power_sync {
    uint32_t monitor_off_sec;      /* Win98 "Turn off monitor" timeout in seconds (0 = Never) */
    uint32_t screensave_sec;       /* Win98 screensaver timeout in seconds (0 = disabled) */
    uint8_t  flags;                /* TPWR_FLAG_* */
    uint8_t  pad0;
    uint16_t pad1;
} tray_power_sync_t;

/* Host -> Guest Native Win98 File/Folder Picker Request (proto v8+) */
typedef struct tray_file_pick_req {
    uint32_t req_id;
    uint8_t  op;                   /* TFILE_OP_* */
    uint8_t  flags;                /* TFILE_FLAG_* */
    uint16_t filter_len;           /* Byte length of Win32 double-NUL filter blob following */
    char     title[96];            /* CP1252 dialog caption */
    char     init_dir[260];        /* CP1252 initial directory (e.g. "L:\\Downloads") */
    char     init_name[128];       /* CP1252 initial filename (SaveFile) */
    /* Followed immediately by filter_len bytes of Win32 double-NUL filter string */
} tray_file_pick_req_t;

/* Host -> Guest Cancel Active Win98 File Picker */
typedef struct tray_file_pick_cancel {
    uint32_t req_id;
} tray_file_pick_cancel_t;

/* Guest -> Host Native Win98 File/Folder Picker Result (proto v8+) */
typedef struct tray_file_pick_res {
    uint32_t req_id;
    uint8_t  status;               /* TFILE_RES_* */
    uint8_t  pad;
    uint16_t path_count;           /* Count of NUL-terminated full CP1252 paths following */
    uint32_t data_len;             /* Total byte length of NUL-separated full paths following */
    /* Followed immediately by data_len bytes: "L:\\dir\\a.png\0L:\\dir\\b.png\0" */
} tray_file_pick_res_t;

#pragma pack(pop)

#endif /* TRAY_PROTO_H */
