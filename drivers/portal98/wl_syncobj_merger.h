#ifndef WL_SYNCOBJ_MERGER_H
#define WL_SYNCOBJ_MERGER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct wl_syncobj_merger wl_syncobj_merger_t;

/* Callback invoked AFTER release timeline signaling when merger drops its last ref */
typedef void (*wl_syncobj_tl_unref_fn)(void *ctx);

/* Probe kernel + DRM device explicit sync support:
 * checks DRM_CAP_SYNCOBJ, DRM_CAP_SYNCOBJ_TIMELINE, and working DRM_IOCTL_SYNCOBJ_EVENTFD. */
bool wl_syncobj_probe_caps(int drm_fd);

/* Non-blocking check/arm for acquire timeline point materialization (DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE):
 * Returns:
 *   1 if point is ALREADY materialized (no eventfd created, *out_efd = -1),
 *   0 if pending and *out_efd was armed via DRM_IOCTL_SYNCOBJ_EVENTFD (caller polls & closes *out_efd),
 *  -1 on error (*out_efd = -1). */
int wl_syncobj_waiter_start(int drm_fd, uint32_t tl_handle, uint64_t point, int *out_efd);

/* Non-blocking export of a materialized timeline point as a sync_file FD (returns >= 0 or -1).
 * NEVER blocks the caller (no 100ms timeout)! */
int wl_syncobj_export_sync_file(int drm_fd, uint32_t tl_handle, uint64_t point);

/* Create a thread-safe refcounted release-point merger (initial refcount = 1).
 * When refcount drops to 0, transfers merged GPU sync_file FD into (tl_handle, point),
 * OR signals (tl_handle, point) immediately via drmSyncobjTimelineSignal if never drawn
 * (mathematically preventing client swapchain deadlocks on drop/replace/detach/occlude!).
 * Optional unref_cb(unref_ctx) is invoked AFTER signaling to drop caller's timeline ref. */
wl_syncobj_merger_t *wl_syncobj_merger_create(int drm_fd, uint32_t tl_handle, uint64_t point,
                                              wl_syncobj_tl_unref_fn unref_cb, void *unref_ctx);

/* Increment merger refcount (thread-safe). Returns m for convenience. */
wl_syncobj_merger_t *wl_syncobj_merger_ref(wl_syncobj_merger_t *m);

/* Merge a GPU read-completion sync_file FD into merger via SYNC_IOC_MERGE (thread-safe).
 * Does NOT take ownership of sync_fd (dups on first add via F_DUPFD_CLOEXEC, merges via SYNC_IOC_MERGE
 * on subsequent adds; caller remains responsible for closing sync_fd). */
void wl_syncobj_merger_add_fence_fd(wl_syncobj_merger_t *m, int sync_fd);

/* Decrement refcount (thread-safe). When refcount reaches 0, signals/transfers the timeline point,
 * invokes unref_cb(unref_ctx) if non-NULL, and frees the merger. Safe on NULL. */
void wl_syncobj_merger_unref(wl_syncobj_merger_t *m);

#endif /* WL_SYNCOBJ_MERGER_H */
