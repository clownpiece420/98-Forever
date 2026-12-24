/*
 * vk_nv550_sync_layer.c - Standard Khronos Vulkan Implicit Layer for NVIDIA <555 + Xwayland
 *
 * Problem:
 *   NVIDIA Linux drivers prior to 555 (including Debian 13's stock 550.163.01) do not
 *   implement DRM_CAP_SYNCOBJ / wp_linux_drm_syncobj_v1 or implicit dma_resv fences on
 *   exported DMA-BUFs. When a Vulkan/DXVK/VKD3D game calls vkQueuePresentKHR() on
 *   Xwayland, the DMA-BUF is committed to win98-compositor BEFORE the GPU finishes
 *   rendering the swapchain image, causing flicker-to-black (sampling mid-clear frames)
 *   and frame corruption.
 *
 * Fix:
 *   Intercept vkQueuePresentKHR() and submit a spec-legal empty VkSubmitInfo barrier
 *   waiting on pPresentInfo->pWaitSemaphores and signaling a pooled VkFence, then
 *   vkWaitForFences() before forwarding vkQueuePresentKHR() with waitSemaphoreCount=0
 *   (falling back to vkQueueWaitIdle() only if fence creation/submission fails).
 *   - 100% Vulkan-spec-legal (synchronizes cross-queue producers like Vulkan Video
 *     decode or DXVK async compute/transfer without draining unrelated post-present work)
 *   - Zero LD_PRELOAD hacks (cleanly loaded inside Steam Proton / Pressure-Vessel containers!)
 *   - Zero-op pass-through on AMD, Intel, or NVIDIA 555+ (which use native explicit sync)
 *   - Force anytime via WIN98_NV550_VK_SYNC_FORCE=1; disable via DISABLE_WIN98_NV550_VK_SYNC=1
 *   - Optional opt-in FIFO->IMMEDIATE override via WIN98_VK_FORCE_IMMEDIATE=1 (default 0)
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#define WIN98_VK_EXPORT __attribute__((visibility("default")))

#define MAX_INSTANCES         32
#define MAX_DEVICES           256
#define FENCE_POOL_SIZE       8
#define STACK_STAGE_CAPACITY  16
#define FENCE_WAIT_TIMEOUT_NS 2000000000ULL

typedef struct inst_entry {
    void *key;
    VkInstance instance;
    PFN_vkGetInstanceProcAddr         next_gipa;
    PFN_vkDestroyInstance             next_destroy_instance;
    PFN_vkGetPhysicalDeviceProperties next_get_phys_props;
} inst_entry_t;

typedef struct dev_entry {
    void                     *key;
    VkDevice                  device;
    PFN_vkGetDeviceProcAddr   next_gdpa;
    PFN_vkDestroyDevice       next_destroy_device;
    PFN_vkCreateSwapchainKHR  next_create_swapchain;
    PFN_vkQueuePresentKHR     next_queue_present;
    PFN_vkQueueWaitIdle       next_queue_wait_idle;
    PFN_vkCreateFence         next_create_fence;
    PFN_vkDestroyFence        next_destroy_fence;
    PFN_vkResetFences         next_reset_fences;
    PFN_vkWaitForFences       next_wait_for_fences;
    PFN_vkQueueSubmit         next_queue_submit;
    int                       sync_enabled;
    int                       force_immediate;
    pthread_mutex_t           fence_lock;
    VkFence                   fence_pool[FENCE_POOL_SIZE];
    int                       fence_count;
} dev_entry_t;

static pthread_mutex_t  g_inst_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_rwlock_t g_dev_rwlock = PTHREAD_RWLOCK_INITIALIZER;
static inst_entry_t     g_insts[MAX_INSTANCES];
static dev_entry_t      g_devs[MAX_DEVICES];

static inline void *dispatch_key(const void *handle) {
    return handle ? *(void *const *)handle : NULL;
}

static inst_entry_t *find_inst_locked(void *key) {
    if (!key) return NULL;
    for (int i = 0; i < MAX_INSTANCES; i++) {
        if (g_insts[i].key == key) return &g_insts[i];
    }
    return NULL;
}

static dev_entry_t *find_dev_locked(void *key) {
    if (!key) return NULL;
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (g_devs[i].key == key) return &g_devs[i];
    }
    return NULL;
}

static int is_force_immediate(void) {
    const char *en = getenv("WIN98_VK_FORCE_IMMEDIATE");
    return (en && strcmp(en, "1") == 0) ? 1 : 0;
}

static int is_sync_forced(void) {
    const char *force = getenv("WIN98_NV550_VK_SYNC_FORCE");
    return (force && strcmp(force, "1") == 0) ? 1 : 0;
}

static int is_portal_xwayland_display(void) {
    const char *dis = getenv("DISABLE_WIN98_NV550_VK_SYNC");
    if (dis && strcmp(dis, "1") == 0) return 0;
    const char *dpy = getenv("DISPLAY");
    if (!dpy || dpy[0] != ':') return 0;
    /* Portal98 Xwayland displays start at :98 (host Xorg is :0) */
    int num = atoi(dpy + 1);
    return (num >= 90) ? 1 : 0;
}

static void fence_pool_return(void *qkey, VkDevice dev, VkFence fence,
                              PFN_vkDestroyFence destroy_fence) {
    if (fence == VK_NULL_HANDLE) return;
    int stored = 0;

    pthread_rwlock_rdlock(&g_dev_rwlock);
    dev_entry_t *e = find_dev_locked(qkey);
    if (e && e->device == dev) {
        pthread_mutex_lock(&e->fence_lock);
        if (e->fence_count < FENCE_POOL_SIZE) {
            e->fence_pool[e->fence_count++] = fence;
            stored = 1;
        }
        pthread_mutex_unlock(&e->fence_lock);
    }
    pthread_rwlock_unlock(&g_dev_rwlock);

    if (!stored && destroy_fence && dev != NULL) {
        destroy_fence(dev, fence, NULL);
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL win98_CreateInstance(
    const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance) {

    VkLayerInstanceCreateInfo *chain = (VkLayerInstanceCreateInfo *)pCreateInfo->pNext;
    while (chain &&
           !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
             chain->function == VK_LAYER_LINK_INFO)) {
        chain = (VkLayerInstanceCreateInfo *)chain->pNext;
    }
    if (!chain || !chain->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr next_gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;

    PFN_vkCreateInstance next_create = (PFN_vkCreateInstance)next_gipa(NULL, "vkCreateInstance");
    if (!next_create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkResult res = next_create(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS || !pInstance || !*pInstance) {
        return res;
    }

    VkInstance inst = *pInstance;
    void *key = dispatch_key(inst);
    PFN_vkDestroyInstance fn_destroy_inst =
        (PFN_vkDestroyInstance)next_gipa(inst, "vkDestroyInstance");
    PFN_vkGetPhysicalDeviceProperties fn_get_phys_props =
        (PFN_vkGetPhysicalDeviceProperties)next_gipa(inst, "vkGetPhysicalDeviceProperties");

    pthread_mutex_lock(&g_inst_lock);
    inst_entry_t *e = find_inst_locked(key);
    if (!e) {
        for (int i = 0; i < MAX_INSTANCES; i++) {
            if (!g_insts[i].key) { e = &g_insts[i]; break; }
        }
    }
    if (e) {
        memset(e, 0, sizeof(*e));
        e->key                   = key;
        e->instance              = inst;
        e->next_gipa             = next_gipa;
        e->next_destroy_instance = fn_destroy_inst;
        e->next_get_phys_props   = fn_get_phys_props;
    }
    pthread_mutex_unlock(&g_inst_lock);
    return res;
}

static VKAPI_ATTR void VKAPI_CALL win98_DestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks *pAllocator) {

    void *key = dispatch_key(instance);
    PFN_vkDestroyInstance next_fn = NULL;

    pthread_mutex_lock(&g_inst_lock);
    inst_entry_t *e = find_inst_locked(key);
    if (e) {
        next_fn = e->next_destroy_instance;
        memset(e, 0, sizeof(*e));
    }
    pthread_mutex_unlock(&g_inst_lock);

    if (next_fn) next_fn(instance, pAllocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL win98_CreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDevice *pDevice) {

    VkLayerDeviceCreateInfo *chain = (VkLayerDeviceCreateInfo *)pCreateInfo->pNext;
    while (chain &&
           !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
             chain->function == VK_LAYER_LINK_INFO)) {
        chain = (VkLayerDeviceCreateInfo *)chain->pNext;
    }
    if (!chain || !chain->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    PFN_vkGetInstanceProcAddr next_gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr   next_gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;

    PFN_vkCreateDevice next_create = (PFN_vkCreateDevice)next_gipa(NULL, "vkCreateDevice");
    if (!next_create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }

    VkResult res = next_create(physicalDevice, pCreateInfo, pAllocator, pDevice);
    if (res != VK_SUCCESS || !pDevice || !*pDevice) {
        return res;
    }

    /* Auto-detect NVIDIA <555 inside Portal98 Xwayland (:90+), or honor FORCE=1
     * without enabling force_immediate on non-Portal displays (e.g. :0). */
    int forced    = is_sync_forced();
    int in_portal = is_portal_xwayland_display();
    int want_sync = forced ? 1 : 0;
    if (forced || in_portal) {
        PFN_vkGetPhysicalDeviceProperties get_props = NULL;
        void *ikey = dispatch_key(physicalDevice);
        pthread_mutex_lock(&g_inst_lock);
        inst_entry_t *ie = find_inst_locked(ikey);
        if (ie) get_props = ie->next_get_phys_props;
        pthread_mutex_unlock(&g_inst_lock);

        if (get_props) {
            VkPhysicalDeviceProperties props;
            memset(&props, 0, sizeof(props));
            get_props(physicalDevice, &props);
            uint32_t nv_major = (props.driverVersion >> 22) & 0x3FFu;
            if (forced || (props.vendorID == 0x10DEu && nv_major < 555u)) {
                want_sync = 1;
            }
            const char *log_env = getenv("WIN98_NV550_VK_SYNC_LOG");
            if (log_env && strcmp(log_env, "1") == 0) {
                fprintf(stderr, "[win98-nv550-vk-sync] device='%s' vendor=0x%04x nv_major=%u force=%d -> sync=%d\n",
                        props.deviceName, props.vendorID, nv_major, forced, want_sync);
            }
        } else if (forced) {
            const char *log_env = getenv("WIN98_NV550_VK_SYNC_LOG");
            if (log_env && strcmp(log_env, "1") == 0) {
                fprintf(stderr, "[win98-nv550-vk-sync] force=1 (no physical device props) -> sync=1\n");
            }
        }
    }

    VkDevice dev = *pDevice;
    void *dkey = dispatch_key(dev);

    /* Resolve downstream device procs outside g_dev_rwlock */
    PFN_vkDestroyDevice      fn_destroy_device   = (PFN_vkDestroyDevice)next_gdpa(dev, "vkDestroyDevice");
    PFN_vkCreateSwapchainKHR fn_create_swapchain = (PFN_vkCreateSwapchainKHR)next_gdpa(dev, "vkCreateSwapchainKHR");
    PFN_vkQueuePresentKHR    fn_queue_present    = (PFN_vkQueuePresentKHR)next_gdpa(dev, "vkQueuePresentKHR");
    PFN_vkQueueWaitIdle      fn_queue_wait_idle  = (PFN_vkQueueWaitIdle)next_gdpa(dev, "vkQueueWaitIdle");
    PFN_vkCreateFence        fn_create_fence     = (PFN_vkCreateFence)next_gdpa(dev, "vkCreateFence");
    PFN_vkDestroyFence       fn_destroy_fence    = (PFN_vkDestroyFence)next_gdpa(dev, "vkDestroyFence");
    PFN_vkResetFences        fn_reset_fences     = (PFN_vkResetFences)next_gdpa(dev, "vkResetFences");
    PFN_vkWaitForFences      fn_wait_for_fences  = (PFN_vkWaitForFences)next_gdpa(dev, "vkWaitForFences");
    PFN_vkQueueSubmit        fn_queue_submit     = (PFN_vkQueueSubmit)next_gdpa(dev, "vkQueueSubmit");
    int force_immed = (in_portal && is_force_immediate()) ? 1 : 0;

    pthread_rwlock_wrlock(&g_dev_rwlock);
    dev_entry_t *e = find_dev_locked(dkey);
    if (e) {
        pthread_mutex_destroy(&e->fence_lock);
    } else {
        for (int i = 0; i < MAX_DEVICES; i++) {
            if (!g_devs[i].key) { e = &g_devs[i]; break; }
        }
    }
    if (e) {
        memset(e, 0, sizeof(*e));
        pthread_mutex_init(&e->fence_lock, NULL);
        e->key                   = dkey;
        e->device                = dev;
        e->next_gdpa             = next_gdpa;
        e->next_destroy_device   = fn_destroy_device;
        e->next_create_swapchain = fn_create_swapchain;
        e->next_queue_present    = fn_queue_present;
        e->next_queue_wait_idle  = fn_queue_wait_idle;
        e->next_create_fence     = fn_create_fence;
        e->next_destroy_fence    = fn_destroy_fence;
        e->next_reset_fences     = fn_reset_fences;
        e->next_wait_for_fences  = fn_wait_for_fences;
        e->next_queue_submit     = fn_queue_submit;
        e->sync_enabled          = want_sync;
        e->force_immediate       = force_immed;
    }
    pthread_rwlock_unlock(&g_dev_rwlock);
    return res;
}

static VKAPI_ATTR void VKAPI_CALL win98_DestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks *pAllocator) {

    void *dkey = dispatch_key(device);
    PFN_vkDestroyDevice next_fn       = NULL;
    PFN_vkDestroyFence  destroy_fence = NULL;
    VkFence             fences[FENCE_POOL_SIZE];
    int                 nfences = 0;

    pthread_rwlock_wrlock(&g_dev_rwlock);
    dev_entry_t *e = find_dev_locked(dkey);
    if (e) {
        next_fn       = e->next_destroy_device;
        destroy_fence = e->next_destroy_fence;
        pthread_mutex_lock(&e->fence_lock);
        nfences = e->fence_count;
        if (nfences > FENCE_POOL_SIZE) nfences = FENCE_POOL_SIZE;
        for (int i = 0; i < nfences; i++) {
            fences[i] = e->fence_pool[i];
        }
        e->fence_count = 0;
        pthread_mutex_unlock(&e->fence_lock);
        pthread_mutex_destroy(&e->fence_lock);
        memset(e, 0, sizeof(*e));
    }
    pthread_rwlock_unlock(&g_dev_rwlock);

    if (destroy_fence && device != NULL) {
        for (int i = 0; i < nfences; i++) {
            if (fences[i] != VK_NULL_HANDLE) {
                destroy_fence(device, fences[i], NULL);
            }
        }
    }
    if (next_fn) next_fn(device, pAllocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL win98_CreateSwapchainKHR(
    VkDevice device,
    const VkSwapchainCreateInfoKHR *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkSwapchainKHR *pSwapchain) {

    void *dkey = dispatch_key(device);
    PFN_vkCreateSwapchainKHR next_fn = NULL;
    int do_immed = 0;

    pthread_rwlock_rdlock(&g_dev_rwlock);
    dev_entry_t *e = find_dev_locked(dkey);
    if (e) {
        next_fn  = e->next_create_swapchain;
        do_immed = e->force_immediate;
    }
    pthread_rwlock_unlock(&g_dev_rwlock);

    if (!next_fn) return VK_ERROR_INITIALIZATION_FAILED;

    /* When explicitly opted in via WIN98_VK_FORCE_IMMEDIATE=1 inside Portal98 Xwayland,
     * replace Vulkan FIFO (multi-frame VSync queue) with IMMEDIATE so freshly rendered frames
     * reach win98-compositor immediately while win98-compositor's late-latch VSync keeps
     * final scanout tear-free. */
    if (do_immed && pCreateInfo &&
        (pCreateInfo->presentMode == VK_PRESENT_MODE_FIFO_KHR ||
         pCreateInfo->presentMode == VK_PRESENT_MODE_FIFO_RELAXED_KHR)) {
        VkSwapchainCreateInfoKHR mod = *pCreateInfo;
        mod.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        VkResult r = next_fn(device, &mod, pAllocator, pSwapchain);
        if (r == VK_SUCCESS) {
            fprintf(stderr, "[win98-nv550-vk-sync] swapchain %ux%u imgs=%u: presentMode %d -> IMMEDIATE (WIN98_VK_FORCE_IMMEDIATE=1)\n",
                    mod.imageExtent.width, mod.imageExtent.height, mod.minImageCount,
                    (int)pCreateInfo->presentMode);
            return r;
        }
    }
    return next_fn(device, pCreateInfo, pAllocator, pSwapchain);
}

static VKAPI_ATTR VkResult VKAPI_CALL win98_QueuePresentKHR(
    VkQueue queue,
    const VkPresentInfoKHR *pPresentInfo) {

    void *qkey = dispatch_key(queue);
    VkDevice              dev           = NULL;
    PFN_vkQueueWaitIdle   wait_fn       = NULL;
    PFN_vkQueuePresentKHR pres_fn       = NULL;
    PFN_vkCreateFence     create_fence  = NULL;
    PFN_vkDestroyFence    destroy_fence = NULL;
    PFN_vkResetFences     reset_fences  = NULL;
    PFN_vkWaitForFences   wait_fences   = NULL;
    PFN_vkQueueSubmit     queue_submit  = NULL;
    VkFence               fence         = VK_NULL_HANDLE;
    int                   do_sync       = 0;

    pthread_rwlock_rdlock(&g_dev_rwlock);
    dev_entry_t *e = find_dev_locked(qkey);
    if (e) {
        dev     = e->device;
        wait_fn = e->next_queue_wait_idle;
        pres_fn = e->next_queue_present;
        do_sync = e->sync_enabled;
        if (do_sync) {
            create_fence  = e->next_create_fence;
            destroy_fence = e->next_destroy_fence;
            reset_fences  = e->next_reset_fences;
            wait_fences   = e->next_wait_for_fences;
            queue_submit  = e->next_queue_submit;
            pthread_mutex_lock(&e->fence_lock);
            if (e->fence_count > 0) {
                fence = e->fence_pool[--e->fence_count];
            }
            pthread_mutex_unlock(&e->fence_lock);
        }
    }
    pthread_rwlock_unlock(&g_dev_rwlock);

    if (!pres_fn) {
        if (fence != VK_NULL_HANDLE) {
            fence_pool_return(qkey, dev, fence, destroy_fence);
        }
        return VK_ERROR_DEVICE_LOST;
    }

    if (do_sync) {
        if (pPresentInfo && dev != NULL && create_fence && destroy_fence &&
            reset_fences && wait_fences && queue_submit) {
            int from_pool = (fence != VK_NULL_HANDLE);
            if (!from_pool) {
                VkFenceCreateInfo fci;
                memset(&fci, 0, sizeof(fci));
                fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
                if (create_fence(dev, &fci, NULL, &fence) != VK_SUCCESS) {
                    fence = VK_NULL_HANDLE;
                }
            } else {
                /* Freshly created fences (flags = 0) are already unsignaled;
                 * only reset fences popped from the reuse pool. */
                if (reset_fences(dev, 1, &fence) != VK_SUCCESS) {
                    destroy_fence(dev, fence, NULL);
                    fence = VK_NULL_HANDLE;
                }
            }

            if (fence != VK_NULL_HANDLE) {
                uint32_t wait_cnt = (pPresentInfo->pWaitSemaphores != NULL)
                                    ? pPresentInfo->waitSemaphoreCount : 0;
                VkPipelineStageFlags  stack_stages[STACK_STAGE_CAPACITY];
                VkPipelineStageFlags *heap_stages = NULL;
                VkPipelineStageFlags *stages      = NULL;
                int alloc_ok = 1;

                if (wait_cnt > 0) {
                    if (wait_cnt <= STACK_STAGE_CAPACITY) {
                        stages = stack_stages;
                    } else {
                        size_t n_stages = wait_cnt;
                        if (n_stages > SIZE_MAX / sizeof(VkPipelineStageFlags)) {
                            alloc_ok = 0;
                        } else {
                            heap_stages = (VkPipelineStageFlags *)malloc(
                                n_stages * sizeof(VkPipelineStageFlags));
                            if (!heap_stages) {
                                alloc_ok = 0;
                            } else {
                                stages = heap_stages;
                            }
                        }
                    }
                    if (alloc_ok) {
                        for (uint32_t i = 0; i < wait_cnt; i++) {
                            stages[i] = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
                        }
                    }
                }

                if (alloc_ok) {
                    VkSubmitInfo si;
                    memset(&si, 0, sizeof(si));
                    si.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                    si.waitSemaphoreCount = wait_cnt;
                    si.pWaitSemaphores    = wait_cnt ? pPresentInfo->pWaitSemaphores : NULL;
                    si.pWaitDstStageMask  = stages;

                    VkResult sres = queue_submit(queue, 1, &si, fence);
                    free(heap_stages);

                    if (sres == VK_SUCCESS) {
                        VkResult wres = wait_fences(dev, 1, &fence, VK_TRUE, FENCE_WAIT_TIMEOUT_NS);
                        if (wres == VK_SUCCESS) {
                            fence_pool_return(qkey, dev, fence, destroy_fence);
                        } else if (wres == VK_ERROR_DEVICE_LOST) {
                            destroy_fence(dev, fence, NULL);
                        } else if (wait_fn) {
                            /* Never destroy an unsignaled in-flight fence (VUID-vkDestroyFence-fence-01120):
                             * drain the queue first so it is safe to recycle or destroy on device loss. */
                            VkResult ires = wait_fn(queue);
                            if (ires == VK_SUCCESS) {
                                fence_pool_return(qkey, dev, fence, destroy_fence);
                            } else if (ires == VK_ERROR_DEVICE_LOST) {
                                destroy_fence(dev, fence, NULL);
                            }
                            /* Otherwise intentionally leak fence to avoid driver UAF. */
                        }
                        /* If wait_fn is NULL on timeout/non-lost error, leak fence to avoid UAF. */

                        VkPresentInfoKHR mod = *pPresentInfo;
                        mod.waitSemaphoreCount = 0;
                        mod.pWaitSemaphores    = NULL;
                        return pres_fn(queue, &mod);
                    }
                    destroy_fence(dev, fence, NULL);
                } else {
                    fence_pool_return(qkey, dev, fence, destroy_fence);
                }
            }
        } else if (fence != VK_NULL_HANDLE) {
            fence_pool_return(qkey, dev, fence, destroy_fence);
        }

        /* Fallback if fence creation/reset/submit failed or procs unavailable */
        if (wait_fn) {
            wait_fn(queue);
        }
    }

    return pres_fn(queue, pPresentInfo);
}

WIN98_VK_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
win98_GetDeviceProcAddr(VkDevice device, const char *pName) {
    if (!pName) return NULL;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)win98_GetDeviceProcAddr;
    if (strcmp(pName, "vkDestroyDevice") == 0)     return (PFN_vkVoidFunction)win98_DestroyDevice;

    if (!device) return NULL;
    void *dkey = dispatch_key(device);
    PFN_vkGetDeviceProcAddr  next_gdpa = NULL;
    PFN_vkCreateSwapchainKHR next_sc   = NULL;
    PFN_vkQueuePresentKHR    next_pres = NULL;

    pthread_rwlock_rdlock(&g_dev_rwlock);
    dev_entry_t *e = find_dev_locked(dkey);
    if (e) {
        next_gdpa = e->next_gdpa;
        next_sc   = e->next_create_swapchain;
        next_pres = e->next_queue_present;
    }
    pthread_rwlock_unlock(&g_dev_rwlock);

    if (strcmp(pName, "vkCreateSwapchainKHR") == 0) {
        return next_sc ? (PFN_vkVoidFunction)win98_CreateSwapchainKHR : NULL;
    }
    if (strcmp(pName, "vkQueuePresentKHR") == 0) {
        return next_pres ? (PFN_vkVoidFunction)win98_QueuePresentKHR : NULL;
    }
    return next_gdpa ? next_gdpa(device, pName) : NULL;
}

WIN98_VK_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
win98_GetInstanceProcAddr(VkInstance instance, const char *pName) {
    if (!pName) return NULL;
    if (strcmp(pName, "vkGetInstanceProcAddr") == 0) return (PFN_vkVoidFunction)win98_GetInstanceProcAddr;
    if (strcmp(pName, "vkCreateInstance") == 0)      return (PFN_vkVoidFunction)win98_CreateInstance;
    if (strcmp(pName, "vkDestroyInstance") == 0)     return (PFN_vkVoidFunction)win98_DestroyInstance;
    if (strcmp(pName, "vkCreateDevice") == 0)        return (PFN_vkVoidFunction)win98_CreateDevice;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0)   return (PFN_vkVoidFunction)win98_GetDeviceProcAddr;
    if (strcmp(pName, "vkDestroyDevice") == 0)       return (PFN_vkVoidFunction)win98_DestroyDevice;

    /* Do not unconditionally intercept VK_KHR_swapchain device commands here;
     * chain to the next GetInstanceProcAddr so the loader builds device
     * dispatch tables via win98_GetDeviceProcAddr only when enabled. */
    if (!instance) return NULL;
    void *ikey = dispatch_key(instance);
    PFN_vkGetInstanceProcAddr next_gipa = NULL;

    pthread_mutex_lock(&g_inst_lock);
    inst_entry_t *e = find_inst_locked(ikey);
    if (e) next_gipa = e->next_gipa;
    pthread_mutex_unlock(&g_inst_lock);

    return next_gipa ? next_gipa(instance, pName) : NULL;
}

WIN98_VK_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion > 2) {
        pVersionStruct->loaderLayerInterfaceVersion = 2;
    }
    pVersionStruct->pfnGetInstanceProcAddr       = win98_GetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr         = win98_GetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = NULL;
    return VK_SUCCESS;
}
