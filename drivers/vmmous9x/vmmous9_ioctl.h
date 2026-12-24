#ifndef VMMOUS9_IOCTL_H
#define VMMOUS9_IOCTL_H

#define VMMOUS9_DEV_NAME       "\\\\.\\VMMOUS9.VXD"

#define IOCTL_VMMOUS_REGISTER  1u
#define IOCTL_VMMOUS_DRAIN     2u
#define IOCTL_VMMOUS_POST_REL  3u

#define VMMOUS_RING_MAX        32u

#pragma pack(push, 1)
typedef struct {
    unsigned long ax;       /* 0..65535 */
    unsigned long ay;       /* 0..65535 */
    unsigned long btn;      /* Win98 VMOUSE AL bits: 0x20=L, 0x10=R, 0x04=M */
    long          wz;       /* +1=wheel up, -1=wheel down, 0=none */
} vmmous_evt_t;

typedef struct {
    unsigned long count;
    unsigned long is_sys_vm;
    vmmous_evt_t  evts[VMMOUS_RING_MAX];
} vmmous_drain_out_t;

typedef struct {
    long          dx;
    long          dy;
    unsigned long btn;      /* 0x20=L, 0x10=R, 0x04=M, 0x01=wheel flag */
    long          wheel;    /* +1=up, -1=down */
} vmmous_rel_in_t;
#pragma pack(pop)

#endif /* VMMOUS9_IOCTL_H */
