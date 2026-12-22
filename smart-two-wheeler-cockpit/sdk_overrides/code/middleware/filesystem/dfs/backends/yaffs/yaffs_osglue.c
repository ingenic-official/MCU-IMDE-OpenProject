/**
 * @file yaffs_osglue.c
 * @brief OS glue required by the YAFFS direct interface.
 *
 * Maps the yaffsfs_* OS hooks onto the SDK OS abstraction: one recursive
 * mutex serializes all yaffsfs entry points, heap functions go to the C
 * library, and a low-priority background GC thread is started on OS
 * backends that provide threads.
 */
#include <yaffs_osglue.h>

#include <yaffs_guts.h>
#include <yaffs_trace.h>

#include <im_log.h>
#include <os/mutex.h>
#include <os/thread.h>

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>

unsigned int yaffs_trace_mask =
    YAFFS_TRACE_ALWAYS | YAFFS_TRACE_ERROR | YAFFS_TRACE_BAD_BLOCKS;

static int s_yaffsfs_last_error;
static struct mutex s_yaffsfs_mutex;
static bool s_os_initialized = false;

#ifdef CONFIG_OS_BACKEND_FREERTOS
static thread_ptr_t s_gc_thread;

static void yaffs_bg_gc_func(void *dummy)
{
    struct yaffs_dev *dev;
    int urgent = 0;
    int next_urgent;

    (void)dummy;

    /* Wait for startup and allow the initial DFS mounts to finish. */
    os_msleep(5000U);

    while (1) {
        next_urgent = 0;

        /* Hold the recursive YAFFS filesystem lock across device iteration
         * and GC. This keeps add/remove and object-tree access atomic while
         * the SDK background-GC entry performs the per-device collection. */
        yaffsfs_Lock();
        yaffs_dev_rewind();
        while ((dev = yaffs_next_dev()) != NULL) {
            if (!dev->read_only && dev->is_mounted) {
                /* The background GC entry returns zero while there is still
                 * substantial garbage to clean, matching the SDK contract. */
                if (yaffs_do_background_gc_reldev(dev, urgent) == 0) {
                    next_urgent = 1;
                }
            }
        }
        yaffsfs_Unlock();

        urgent = next_urgent;
        os_msleep(next_urgent ? 2000U : 10000U);
    }
}
#endif

void yaffsfs_SetError(int err)
{
    s_yaffsfs_last_error = err;
    errno = err;
}

void yaffsfs_msleep(unsigned int ms)
{
    os_msleep(ms);
}

int yaffsfs_GetLastError(void)
{
    return s_yaffsfs_last_error;
}

void yaffsfs_Lock(void)
{
    os_mutex_lock(&s_yaffsfs_mutex);
}

void yaffsfs_Unlock(void)
{
    os_mutex_unlock(&s_yaffsfs_mutex);
}

void yaffsfs_LockInit(void)
{
    os_mutex_init_recursive(&s_yaffsfs_mutex);
}

u32 yaffsfs_CurrentTime(void)
{
    return 0U;
}

void *yaffsfs_malloc(size_t size)
{
    return malloc(size);
}

void yaffsfs_free(void *ptr)
{
    free(ptr);
}

void yaffsfs_OSInitialisation(void)
{
    if (s_os_initialized) {
        return;
    }
    s_os_initialized = true;

    yaffsfs_LockInit();

#ifdef CONFIG_OS_BACKEND_FREERTOS
    s_gc_thread = os_thread_create("yaffs_gc", 16U * 1024U, yaffs_bg_gc_func, NULL);
    if (s_gc_thread == NULL) {
        IM_LOGW("yaffs background GC thread create failed");
    }
#endif
}

int yaffsfs_CheckMemRegion(const void *addr, size_t size, int write_request)
{
    (void)size;
    (void)write_request;

    return (addr == NULL) ? -1 : 0;
}

void yaffs_bug_fn(const char *file_name, int line_no)
{
    IM_LOGE("yaffs bug detected %s:%d", file_name, line_no);
    /* YAFFS calls BUG() when continuing would corrupt in-memory metadata.
     * Keep the task parked: the mount is failed by the caller's error path,
     * while no further scan or GC may touch the damaged object graph. */
    while (1) {
        os_msleep(1000U);
    }
}
