/*
 * FreeRTOS host task — creates thread that runs swtbt_stack_main().
 */

#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "swtbt_stack_main.h"
#include "demo/swtbt_stack_demos.h"

#define BTSTACK_HOST_TASK_STACK (configMINIMAL_STACK_SIZE + 1536)
/* The Host must answer HCI/L2CAP/SDP/AVDTP events promptly while LVGL and the
 * application threads run. The reference demo used the lowest non-idle
 * priority; on this product the UI can otherwise delay the protocol handling
 * long enough that a phone or PC reports "no response" and drops the link. */
#define BTSTACK_HOST_TASK_PRIO  (tskIDLE_PRIORITY + 4)

static TaskHandle_t swtbt_stack_host_task;
static volatile int swtbt_stack_host_started;

static void swtbt_stack_host_task_fn(void *param)
{
    (void)param;
    swtbt_stack_main(swtbt_stack_demos_init);
}

void swtbt_stack_app_start(void)
{
    if (swtbt_stack_host_started)
    {
        return;
    }
    printf("[swtbt_stack_lib_demo] start: application over prebuilt stack SDK\n");
    swtbt_stack_host_started = 1;

    if (xTaskCreate(
                swtbt_stack_host_task_fn,
                "swtbt_stack_app",
                BTSTACK_HOST_TASK_STACK,
                NULL,
                BTSTACK_HOST_TASK_PRIO,
                &swtbt_stack_host_task) != pdPASS)
    {
        swtbt_stack_host_started = 0;
        printf("[swtbt_stack_host] failed to create host task\n");
    }
}

/* Firmware integration ABI retained for existing platform configuration. */
void btstack_app_start(void)
{
    swtbt_stack_app_start();
}
