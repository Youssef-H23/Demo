#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "diag/trace.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "timers.h"
#include "semphr.h"

#define CCM_RAM __attribute__((section(".ccmram")))

/* ----- run parameters: change these two per run, rebuild, run again ----- */
#define P_DROP        4        /* drop chance in percent (4 = 4%)            */
#define TOUT_MS       200      /* timeout period                            */

/* ----- fixed parameters from the spec ----- */
#define P_ACK         1        /* 1%                                        */
#define L1            500
#define L2            1500
#define T1            100
#define T2            200
#define HDR_BYTES     8
#define ACK_BYTES     40
#define LINK_CAP      100000   /* bits/sec                                  */
#define PROP_MS       5
#define MAX_TX        4
#define TARGET        2000

/* ----- packet and ack ----- */
typedef struct {
    uint8_t  src;
    uint8_t  dst;
    uint16_t length;          /* total on-wire length, header included     */
    uint32_t seq;
} Header;

typedef struct {
    Header  header;
    uint8_t payload[L2 - HDR_BYTES];   /* max payload; actual used = header.length - HDR_BYTES */
} Packet;

typedef struct {
    uint8_t  src;
    uint8_t  dst;
    uint32_t seq;
} Ack;

/* one item travelling on the link, either direction */
typedef struct {
    uint8_t  isAck;
    void    *payload;         /* Packet* or Ack*                           */
    uint16_t length;          /* bytes, for the transmission delay         */
} LinkItem;

/* what the sender pulls out of its inbox */
typedef enum { MSG_ACK, MSG_TIMEOUT } MsgKind;

typedef struct {
    MsgKind  kind;
    uint32_t seq;
} InboxMsg;

/* ----- handles ----- */
static QueueHandle_t      xPacketQueue;   /* generator -> sender, Packet*  */
static QueueHandle_t      xLinkQueue;     /* both ends -> link,   LinkItem* */
static QueueHandle_t      xRxQueue;       /* link -> receiver,    Packet*   */
static QueueHandle_t      xSenderInbox;   /* link/timer -> sender, InboxMsg */
static TimerHandle_t      xToutTimer;
static SemaphoreHandle_t  xStatsMutex;

/* ----- stats ----- */
static uint32_t ulTotalBytes      = 0;    /* unique bytes received         */
static uint32_t ulPacketsRx       = 0;    /* unique packets received       */
static uint32_t ulTotalTx         = 0;    /* every transmission attempt    */
static uint32_t ulDroppedMax      = 0;    /* given up after MAX_TX         */
static TickType_t xStartTick      = 0;
static uint8_t  ucDone            = 0;

/* ----- helpers ----- */

static uint16_t usRandLength(void)
{
    return (uint16_t)(L1 + (rand() % (L2 - L1 + 1)));
}

static TickType_t xRandArrival(void)
{
    return pdMS_TO_TICKS(T1 + (rand() % (T2 - T1 + 1)));
}

static uint32_t ulLinkDelayMs(uint16_t length)
{
    return ((uint32_t)length * 8u * 1000u) / LINK_CAP + PROP_MS;
}

static uint8_t ucRolledDrop(uint16_t threshold)
{
    return (rand() % 100) < threshold;
}

static void vDrainInbox(void)
{
    InboxMsg m;
    while (xQueueReceive(xSenderInbox, &m, 0) == pdTRUE) { }
}

/* ----- timer callback: just tells the sender the timer rang ----- */

static void vToutCallback(TimerHandle_t xTimer)
{
    (void) xTimer;
    InboxMsg m = { MSG_TIMEOUT, 0 };
    xQueueSend(xSenderInbox, &m, 0);
}

/* ----- generator ----- */

static void vGeneratorTask(void *pv)
{
    (void) pv;
    uint32_t seq = 0;
    for (;;)
    {
        if (ucDone) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }

        vTaskDelay(xRandArrival());

        Packet *p = pvPortMalloc(sizeof(Packet));
        if (p == NULL) continue;

        p->header.src    = 1;
        p->header.dst    = 2;
        p->header.length = usRandLength();
        p->header.seq    = seq++;

        xQueueSend(xPacketQueue, &p, portMAX_DELAY);
    }
}

/* ----- sender: send-and-wait ----- */

static void vSenderTask(void *pv)
{
    (void) pv;
    for (;;)
    {
        if (ucDone) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }

        Packet *p = NULL;
        if (xQueueReceive(xPacketQueue, &p, portMAX_DELAY) != pdTRUE) continue;

        vDrainInbox();

        uint8_t acked = 0;
        for (uint8_t attempt = 1; attempt <= MAX_TX && !acked; attempt++)
        {
            Packet *copy = pvPortMalloc(sizeof(Packet));
            if (copy == NULL) break;
            memcpy(copy, p, sizeof(Packet));

            LinkItem *item = pvPortMalloc(sizeof(LinkItem));
            if (item == NULL) { vPortFree(copy); break; }
            item->isAck   = 0;
            item->payload = copy;
            item->length  = p->header.length;

            xSemaphoreTake(xStatsMutex, portMAX_DELAY);
            ulTotalTx++;
            xSemaphoreGive(xStatsMutex);

            xQueueSend(xLinkQueue, &item, portMAX_DELAY);

            xTimerChangePeriod(xToutTimer, pdMS_TO_TICKS(TOUT_MS), 0);
            xTimerStart(xToutTimer, 0);

            uint8_t waiting = 1;
            while (waiting)
            {
                InboxMsg m;
                xQueueReceive(xSenderInbox, &m, portMAX_DELAY);

                if (m.kind == MSG_ACK && m.seq == p->header.seq)
                {
                    xTimerStop(xToutTimer, 0);
                    acked   = 1;
                    waiting = 0;
                }
                else if (m.kind == MSG_TIMEOUT)
                {
                    waiting = 0;   /* outer loop retransmits or gives up */
                }
                /* stale ack with wrong seq: ignore, keep waiting */
            }
        }

        if (!acked)
        {
            xSemaphoreTake(xStatsMutex, portMAX_DELAY);
            ulDroppedMax++;
            xSemaphoreGive(xStatsMutex);
            trace_printf("[TX] gave up seq=%lu after %d attempts\n",
                         (unsigned long)p->header.seq, MAX_TX);
        }

        vPortFree(p);
    }
}

/* ----- link: drop + delay, both directions ----- */

static void vLinkTask(void *pv)
{
    (void) pv;
    for (;;)
    {
        LinkItem *item = NULL;
        if (xQueueReceive(xLinkQueue, &item, portMAX_DELAY) != pdTRUE) continue;

        uint16_t threshold = item->isAck ? P_ACK : P_DROP;

        if (ucRolledDrop(threshold))
        {
            vPortFree(item->payload);
            vPortFree(item);
            continue;
        }

        vTaskDelay(pdMS_TO_TICKS(ulLinkDelayMs(item->length)));

        if (item->isAck)
        {
            Ack *a = (Ack *) item->payload;
            InboxMsg m = { MSG_ACK, a->seq };
            xQueueSend(xSenderInbox, &m, portMAX_DELAY);
            vPortFree(a);
        }
        else
        {
            Packet *p = (Packet *) item->payload;
            xQueueSend(xRxQueue, &p, portMAX_DELAY);
        }
        vPortFree(item);
    }
}

/* ----- receiver: dedupe, count, ack back ----- */

static void vReceiverTask(void *pv)
{
    (void) pv;
    int64_t highestSeen = -1;

    for (;;)
    {
        Packet *p = NULL;
        if (xQueueReceive(xRxQueue, &p, portMAX_DELAY) != pdTRUE) continue;

        if ((int64_t) p->header.seq > highestSeen)
        {
            highestSeen = p->header.seq;

            xSemaphoreTake(xStatsMutex, portMAX_DELAY);
            if (ulPacketsRx == 0) xStartTick = xTaskGetTickCount();
            ulPacketsRx++;
            ulTotalBytes += p->header.length;

            trace_printf("[RX] pkt=%lu  seq=%lu  bytes=%lu\n",
                         ulPacketsRx, (unsigned long)p->header.seq, (unsigned long)p->header.length);

            if (ulPacketsRx == TARGET && !ucDone)
            {
                TickType_t elapsed = xTaskGetTickCount() - xStartTick;
                uint32_t ms = elapsed * portTICK_PERIOD_MS;
                uint32_t thr = ms ? (uint32_t)(((uint64_t)ulTotalBytes * 1000u) / ms) : 0;

                trace_printf("=== done ===\n");
                trace_printf("P_drop ppm=%u  Tout=%u ms\n", P_DROP, TOUT_MS);
                trace_printf("bytes=%lu  ms=%lu  throughput=%lu B/s\n",
                             ulTotalBytes, ms, thr);
                trace_printf("transmissions=%lu  avgTx(x1000)=%lu\n",
                             ulTotalTx, (ulTotalTx * 1000u) / TARGET);
                trace_printf("droppedAfter%d=%lu\n", MAX_TX, ulDroppedMax);
                ucDone = 1;
            }
            xSemaphoreGive(xStatsMutex);
        }

        /* ack every received packet, new or duplicate */
        Ack *a = pvPortMalloc(sizeof(Ack));
        if (a != NULL)
        {
            a->src = 2;
            a->dst = 1;
            a->seq = p->header.seq;

            LinkItem *item = pvPortMalloc(sizeof(LinkItem));
            if (item != NULL)
            {
                item->isAck   = 1;
                item->payload = a;
                item->length  = ACK_BYTES;
                xQueueSend(xLinkQueue, &item, portMAX_DELAY);
            }
            else
            {
                vPortFree(a);
            }
        }

        vPortFree(p);
    }
}

/* ----- main ----- */

int main(int argc, char *argv[])
{
    (void) argc; (void) argv;
    srand(1);

    xPacketQueue = xQueueCreate(64, sizeof(Packet *));
    xLinkQueue   = xQueueCreate(64, sizeof(LinkItem *));
    xRxQueue     = xQueueCreate(64, sizeof(Packet *));
    xSenderInbox = xQueueCreate(16, sizeof(InboxMsg));

    xToutTimer  = xTimerCreate("Tout", pdMS_TO_TICKS(TOUT_MS), pdFALSE, NULL, vToutCallback);
    xStatsMutex = xSemaphoreCreateMutex();

    xTaskCreate(vGeneratorTask, "Gen",  configMINIMAL_STACK_SIZE,     NULL, 2, NULL);
    xTaskCreate(vSenderTask,    "Send", configMINIMAL_STACK_SIZE * 2, NULL, 2, NULL);
    xTaskCreate(vLinkTask,      "Link", configMINIMAL_STACK_SIZE,     NULL, 2, NULL);
    xTaskCreate(vReceiverTask,  "Recv", configMINIMAL_STACK_SIZE,     NULL, 2, NULL);

    vTaskStartScheduler();

    for (;;);
    return 0;
}

/* ----- required FreeRTOS hooks ----- */

void vApplicationMallocFailedHook(void) { for (;;); }

void vApplicationStackOverflowHook(TaskHandle_t pxTask, char *pcTaskName)
{
    (void) pxTask; (void) pcTaskName;
    for (;;);
}

void vApplicationIdleHook(void) { }
void vApplicationTickHook(void) { }

StaticTask_t xIdleTaskTCB CCM_RAM;
StackType_t  uxIdleTaskStack[configMINIMAL_STACK_SIZE] CCM_RAM;

void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer,
                                   StackType_t **ppxIdleTaskStackBuffer,
                                   uint32_t *pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer   = &xIdleTaskTCB;
    *ppxIdleTaskStackBuffer = uxIdleTaskStack;
    *pulIdleTaskStackSize   = configMINIMAL_STACK_SIZE;
}

static StaticTask_t xTimerTaskTCB CCM_RAM;
static StackType_t  uxTimerTaskStack[configTIMER_TASK_STACK_DEPTH] CCM_RAM;

void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer,
                                    StackType_t **ppxTimerTaskStackBuffer,
                                    uint32_t *pulTimerTaskStackSize)
{
    *ppxTimerTaskTCBBuffer   = &xTimerTaskTCB;
    *ppxTimerTaskStackBuffer = uxTimerTaskStack;
    *pulTimerTaskStackSize   = configTIMER_TASK_STACK_DEPTH;
}
