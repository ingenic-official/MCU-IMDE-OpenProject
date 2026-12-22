#include "init.h"

#include <stdint.h>

#include "hal_v0_core.h"
#include "hal_ipc_regs.h"
#if defined(CONFIG_DRIVER_CONSOLE) && defined(CONFIG_BUILD_CORE_V0)
#include "driver_console.h"
#endif
#include "im_config.h"
#include "im_irq.h"
#include "irqflags.h"

#if defined(CONFIG_DRIVER_CPM)
#include "hal_cpm.h"
#endif

#if defined(CONFIG_OS_BACKEND_FREERTOS)
#include "os/os.h"
#endif
#if defined(CONFIG_G32S10_V0_TIMER)
#include "im_time.h"
#endif
#if defined(CONFIG_OS_BACKEND_FREERTOS)
#define CORE_V0_RUNTIME_THREAD_STACK_SIZE  4096U
#define CORE_V0_RUNTIME_IDLE_WAIT_MS       1U
#endif

extern int main(void);

#if defined(CONFIG_OS_BACKEND_FREERTOS)
static thread_ptr_t s_v0_runtime_thread;
#endif

static void core_v0_cpu_idle(void)
{
    __asm__ volatile ("wfi");
}

static volatile uint32_t *core_v0_boot_get_marker(void)
{
    return (volatile uint32_t *)hal_ipc_regs_get_data_to_host();
}

static void core_v0_publish_boot_marker(volatile uint32_t *marker)
{
    marker[HAL_IPC_REGS_MARKER_INDEX_MAGIC] = HAL_IPC_REGS_MARKER_MAGIC;
    marker[HAL_IPC_REGS_MARKER_INDEX_STATE] = HAL_IPC_REGS_MARKER_STATE_REACHED;
}

#if defined(CONFIG_OS_BACKEND_FREERTOS)
static void core_v0_prepare_shutdown(void)
{
    local_irq_disable();
    (void)im_cpu_irq_disable_msoft();
    (void)im_cpu_irq_disable_mtimer();
    (void)im_cpu_irq_disable_mexternal();
}
#endif

static void core_v0_wait_for_event(void)
{
#if defined(CONFIG_OS_BACKEND_FREERTOS)
    (void)os_thread_wait_timeout(CORE_V0_RUNTIME_IDLE_WAIT_MS);
#else
    core_v0_cpu_idle();
#endif
}

static void core_v0_idle_loop(volatile uint32_t *marker)
{
    for (;;) {
        marker[HAL_IPC_REGS_MARKER_INDEX_HEARTBEAT]++;
        core_v0_wait_for_event();
    }
}

static void core_v0_sleep_forever(void)
{
    for (;;) {
        hal_v0_core_enter_sleep();
    }
}

#if defined(CONFIG_OS_BACKEND_FREERTOS)
static void core_v0_runtime_thread_entry(void *data)
{
    volatile uint32_t *marker = (volatile uint32_t *)data;

    core_v0_publish_boot_marker(marker);
    (void)main();
    core_v0_idle_loop(marker);
    core_v0_sleep_forever();
}

static error_code_t core_v0_runtime_thread_start(volatile uint32_t *marker)
{
    s_v0_runtime_thread = os_thread_create(
        "v0_main",
        CORE_V0_RUNTIME_THREAD_STACK_SIZE,
        core_v0_runtime_thread_entry,
        (void *)marker);
    if (s_v0_runtime_thread == NULL) {
        return IM_ERR_NOT_READY;
    }

    return IM_OK;
}
#endif

void core_v0_init(void)
{
    local_irq_disable();
    (void)im_cpu_irq_disable_mexternal();
    (void)sys_irq_init();

#if defined(CONFIG_G32S10_V0_TIMER)
    (void)sys_time_init();
#endif

#if defined(CONFIG_DRIVER_CPM)
    (void)hal_cpm_init();
#endif

#if defined(CONFIG_DRIVER_CONSOLE) && defined(CONFIG_BUILD_CORE_V0)
    (void)driver_console_init();
#endif

#if !defined(CONFIG_OS_BACKEND_FREERTOS)
    (void)im_cpu_irq_enable_mexternal();
    local_irq_enable();
#endif
}

void core_v0_run(void)
{
    volatile uint32_t *marker = core_v0_boot_get_marker();

    core_v0_init();

#if defined(CONFIG_OS_BACKEND_FREERTOS)
    if (core_v0_runtime_thread_start(marker) != IM_OK) {
        core_v0_prepare_shutdown();
        core_v0_sleep_forever();
    }

    os_start_scheduler();
    core_v0_prepare_shutdown();
#else
    core_v0_publish_boot_marker(marker);
    (void)main();
    core_v0_idle_loop(marker);
#endif
    core_v0_sleep_forever();
}

void c_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    core_v0_run();

    for (;;) {
        core_v0_cpu_idle();
    }
}
