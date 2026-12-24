/*
 * wl_syncobj_merger.c - Standalone Linux DRM Syncobj Explicit Sync Helpers
 *
 * Implements:
 *   - Runtime capability probing (DRM_CAP_SYNCOBJ, DRM_CAP_SYNCOBJ_TIMELINE,
 *     and live DRM_IOCTL_SYNCOBJ_EVENTFD verification).
 *   - Zero-blocking acquire-point waiter via DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE
 *     + DRM_IOCTL_SYNCOBJ_EVENTFD (race-free kernel wakeups).
 *   - Zero-blocking timeline-point -> sync_file FD export.
 *   - Thread-safe refcounted release-point fence merger (SYNC_IOC_MERGE) with
 *     guaranteed anti-deadlock signaling on drop/replace/detach/occlude.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "wl_syncobj_merger.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <linux/sync_file.h>

#include <xf86drm.h>
#include <drm/drm.h>

#ifndef DRM_CAP_SYNCOBJ
#define DRM_CAP_SYNCOBJ 0x13
#endif

#ifndef DRM_CAP_SYNCOBJ_TIMELINE
#define DRM_CAP_SYNCOBJ_TIMELINE 0x14
#endif

#ifndef DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE
#define DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE (1u << 2)
#endif

#ifndef DRM_IOCTL_SYNCOBJ_EVENTFD
struct drm_syncobj_eventfd {
    uint32_t handle;
    uint32_t flags;
    uint64_t point;
    int32_t  fd;
    uint32_t pad;
};
#define DRM_IOCTL_SYNCOBJ_EVENTFD DRM_IOWR(0xCF, struct drm_syncobj_eventfd)
#endif

struct wl_syncobj_merger {
    int                    drm_fd;
    uint32_t               tl_handle;
    uint64_t               point;
    wl_syncobj_tl_unref_fn unref_cb;
    void                  *unref_ctx;
    pthread_mutex_t        mu;
    int                    sync_fd;
    uint32_t               refcount;
};

static int syncobj_eventfd_ioctl(int drm_fd, uint32_t handle, uint64_t point,
                                 int efd, uint32_t flags) {
    struct drm_syncobj_eventfd ev;
    memset(&ev, 0, sizeof(ev));
    ev.handle = handle;
    ev.flags  = flags;
    ev.point  = point;
    ev.fd     = efd;
    ev.pad    = 0;

    int rc;
    do {
        rc = ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_EVENTFD, &ev);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

static void set_fd_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0 && (flags & FD_CLOEXEC) == 0) {
        (void)fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

bool wl_syncobj_probe_caps(int drm_fd) {
    if (drm_fd < 0) {
        return false;
    }

    uint64_t cap = 0;
    if (drmGetCap(drm_fd, DRM_CAP_SYNCOBJ, &cap) != 0 || cap == 0) {
        return false;
    }

    cap = 0;
    if (drmGetCap(drm_fd, DRM_CAP_SYNCOBJ_TIMELINE, &cap) != 0 || cap == 0) {
        return false;
    }

    uint32_t tmp_handle = 0;
    if (drmSyncobjCreate(drm_fd, 0, &tmp_handle) != 0) {
        return false;
    }

    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd < 0) {
        drmSyncobjDestroy(drm_fd, tmp_handle);
        return false;
    }

    int rc = syncobj_eventfd_ioctl(drm_fd, tmp_handle, 0, efd,
                                   DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE);

    drmSyncobjDestroy(drm_fd, tmp_handle);
    close(efd);

    return rc == 0;
}

int wl_syncobj_waiter_start(int drm_fd, uint32_t tl_handle, uint64_t point, int *out_efd) {
    if (out_efd) {
        *out_efd = -1;
    }
    if (drm_fd < 0 || tl_handle == 0 || !out_efd) {
        errno = EINVAL;
        return -1;
    }

    uint32_t handle = tl_handle;
    uint64_t pt     = point;
    int rc = drmSyncobjTimelineWait(drm_fd, &handle, &pt, 1,
                                    0, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE, NULL);
    if (rc == 0) {
        return 1;
    }
    if (rc != -ETIME && rc != -ETIMEDOUT &&
        !(rc == -1 && (errno == ETIME || errno == ETIMEDOUT))) {
        return -1;
    }

    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd < 0) {
        return -1;
    }

    if (syncobj_eventfd_ioctl(drm_fd, tl_handle, point, efd,
                              DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE) != 0) {
        int saved_errno = errno;
        close(efd);
        errno = saved_errno;
        return -1;
    }

    *out_efd = efd;
    return 0;
}

int wl_syncobj_export_sync_file(int drm_fd, uint32_t tl_handle, uint64_t point) {
    if (drm_fd < 0 || tl_handle == 0) {
        errno = EINVAL;
        return -1;
    }

    uint32_t tmp_handle = 0;
    if (drmSyncobjCreate(drm_fd, 0, &tmp_handle) != 0) {
        return -1;
    }

    int sync_fd = -1;
    int saved_errno = 0;
    if (drmSyncobjTransfer(drm_fd, tmp_handle, 0, tl_handle, point, 0) == 0) {
        if (drmSyncobjExportSyncFile(drm_fd, tmp_handle, &sync_fd) != 0) {
            saved_errno = errno;
            sync_fd = -1;
        }
    } else {
        saved_errno = errno;
    }

    drmSyncobjDestroy(drm_fd, tmp_handle);
    if (sync_fd < 0 && saved_errno != 0) {
        errno = saved_errno;
    }
    return sync_fd;
}

wl_syncobj_merger_t *wl_syncobj_merger_create(int drm_fd, uint32_t tl_handle, uint64_t point,
                                              wl_syncobj_tl_unref_fn unref_cb, void *unref_ctx) {
    if (drm_fd < 0 || tl_handle == 0) {
        errno = EINVAL;
        return NULL;
    }

    wl_syncobj_merger_t *m = calloc(1, sizeof(*m));
    if (!m) {
        return NULL;
    }

    if (pthread_mutex_init(&m->mu, NULL) != 0) {
        free(m);
        return NULL;
    }

    m->drm_fd    = drm_fd;
    m->tl_handle = tl_handle;
    m->point     = point;
    m->unref_cb  = unref_cb;
    m->unref_ctx = unref_ctx;
    m->sync_fd   = -1;
    __atomic_store_n(&m->refcount, 1u, __ATOMIC_RELAXED);

    return m;
}

wl_syncobj_merger_t *wl_syncobj_merger_ref(wl_syncobj_merger_t *m) {
    if (!m) {
        return NULL;
    }

    uint32_t prev = __atomic_fetch_add(&m->refcount, 1u, __ATOMIC_RELAXED);
    (void)prev;
    assert(prev > 0u);
    return m;
}

void wl_syncobj_merger_add_fence_fd(wl_syncobj_merger_t *m, int sync_fd) {
    if (!m || sync_fd < 0) {
        return;
    }

    pthread_mutex_lock(&m->mu);
    if (m->sync_fd < 0) {
        int dup_fd = fcntl(sync_fd, F_DUPFD_CLOEXEC, 0);
        if (dup_fd >= 0) {
            m->sync_fd = dup_fd;
        }
    } else {
        struct sync_merge_data data;
        memset(&data, 0, sizeof(data));
        memcpy(data.name, "win98-rel", sizeof("win98-rel"));
        data.fd2   = sync_fd;
        data.fence = -1;

        int rc;
        do {
            rc = ioctl(m->sync_fd, SYNC_IOC_MERGE, &data);
        } while (rc < 0 && errno == EINTR);

        if (rc == 0 && data.fence >= 0) {
            set_fd_cloexec(data.fence);
            close(m->sync_fd);
            m->sync_fd = data.fence;
        } else if (data.fence >= 0) {
            close(data.fence);
        }
    }
    pthread_mutex_unlock(&m->mu);
}

void wl_syncobj_merger_unref(wl_syncobj_merger_t *m) {
    if (!m) {
        return;
    }

    uint32_t prev = __atomic_fetch_sub(&m->refcount, 1u, __ATOMIC_ACQ_REL);
    assert(prev > 0u);
    if (prev > 1u) {
        return;
    }

    bool transferred = false;
    if (m->sync_fd >= 0) {
        uint32_t tmp_handle = 0;
        if (drmSyncobjCreate(m->drm_fd, 0, &tmp_handle) == 0) {
            if (drmSyncobjImportSyncFile(m->drm_fd, tmp_handle, m->sync_fd) == 0) {
                if (drmSyncobjTransfer(m->drm_fd, m->tl_handle, m->point,
                                       tmp_handle, 0, 0) == 0) {
                    transferred = true;
                }
            }
            drmSyncobjDestroy(m->drm_fd, tmp_handle);
        }
    }

    if (!transferred) {
        uint32_t handle = m->tl_handle;
        uint64_t point  = m->point;
        (void)drmSyncobjTimelineSignal(m->drm_fd, &handle, &point, 1);
    }

    if (m->sync_fd >= 0) {
        close(m->sync_fd);
        m->sync_fd = -1;
    }

    wl_syncobj_tl_unref_fn cb  = m->unref_cb;
    void                  *ctx = m->unref_ctx;

    pthread_mutex_destroy(&m->mu);
    free(m);

    if (cb) {
        cb(ctx);
    }
}
