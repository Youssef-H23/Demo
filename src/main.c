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

/* ----- fixed parameters from the spec ----- */
#define P_ACK         1        /* 1%                                      */
#define L1            500
#define L2            1500
#define T1            100
#define T2            200
#define HDR_BYTES     8
#define ACK_BYTES     40
#define LINK_CAP      100000   /* bits/sec                                */
#define PROP_MS       5
#define MAX_TX        4
#define TARGET        2000

/* ----- Run Arrays for Auto-Simulation ----- */
const uint8_t  P_DROP_VALS[4] = {1, 2, 4, 8};
const uint32_t TOUT_VALS[4]   = {150, 175, 200, 225};

/* ----- Global State Variables ----- */
volatile uint8_t run_active      = 1;
uint8_t          current_run_idx = 0;
uint8_t          current_p_drop  = 1;     // Starts at 1%
uint32_t         current_tout    = 150;   // Starts at 150ms

typedef struct {
    uint8_t  p_drop;
    uint32_t tout;
    uint32_t throughput;
    uint32_t avg_tx_x1000;
    uint32_t dropped_max;
} RunResult;

static RunResult results[16];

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
    void    *payload;         /* Packet* or Ack* */
    uint16_t length;          /* bytes, for the transmission delay         */
} LinkItem;

/* what the sender pulls out of its inbox */
typedef enum { MSG_ACK, MSG_TIMEOUT } MsgKind;

typedef struct {
    MsgKind  kind;
    uint32_t seq;
} InboxMsg;

/* ----- handles ----- */
static QueueHandle_t      xPacketQueue;   /* generator -> sender, Packet* */
static QueueHandle_t      xLinkQueue;     /* both ends -> link,   LinkItem* */
static QueueHandle_t      xRxQueue;       /* link -> receiver,    Packet* */
static QueueHandle_t      xSenderInbox;   /* link/timer -> sender, InboxMsg */
static TimerHandle_t      xToutTimer;
static SemaphoreHandle_t  xStatsMutex;

/* ----- stats ----- */
static uint32_t ulTotalBytes      = 0;    /* unique bytes received         */
static uint32_t ulPacketsRx       = 0;    /* unique packets received       */
static uint32_t ulTotalTx         = 0;    /* every transmission attempt    */
static uint32_t ulDroppedMax      = 0;    /* given up after MAX_TX         */
static TickType_t xStartTick      = 0;
static uint8_t  ucDone            = 0;    /* Becomes 1 when ALL 16 runs are done */

/* ----- helpers ----- */

static uint16_t usRandLength(void) {
    return (uint16_t)(L1 + (rand() % (L2 - L1 + 1)));
}

static TickType_t xRandArrival(void) {
    return pdMS_TO_TICKS(T1 + (rand() % (T2 - T1 + 1)));
}

static uint32_t ulLinkDelayMs(uint16_t length) {
    return ((uint32_t)length * 8u * 1000u) / LINK_CAP + PROP_MS;
}

static uint8_t ucRolledDrop(uint16_t threshold) {
    return (rand() % 100) < threshold;
}

static void vDrainInbox(void) {
    InboxMsg m;
    while (xQueueReceive(xSenderInbox, &m, 0) == pdTRUE) { }
}

/* Frees remaining elements in queues between runs */
static void vFlushQueues(void) {
    Packet *p;
    LinkItem *l;
    InboxMsg m;
    while(xQueueReceive(xPacketQueue, &p, 0) == pdTRUE) { vPortFree(p); }
    while(xQueueReceive(xRxQueue, &p, 0) == pdTRUE) { vPortFree(p); }
    while(xQueueReceive(xLinkQueue, &l, 0) == pdTRUE) {
        if (l->payload) vPortFree(l->payload);
        vPortFree(l);
    }
    while(xQueueReceive(xSenderInbox, &m, 0) == pdTRUE) { }
}

/* ----- output formatting ----- */
static void PrintFinalResults(void) {
    trace_printf("\n======================================================\n");
    trace_printf("                   FINAL RESULTS\n");
    trace_printf("======================================================\n\n");

    trace_printf("1) Throughput (Bytes/sec) as a function of P_drop\n");
    trace_printf(" P_drop \\ Tout |");
    for(int t=0; t<4; t++) trace_printf("  %3lu ms  |", TOUT_VALS[t]);
    trace_printf("\n------------------------------------------------------\n");
    for(int p=0; p<4; p++) {
        trace_printf("      %2d%%      |", P_DROP_VALS[p]);
        for(int t=0; t<4; t++) {
            uint32_t thr = 0;
            for(int i=0; i<16; i++) {
                if(results[i].p_drop == P_DROP_VALS[p] && results[i].tout == TOUT_VALS[t])
                    thr = results[i].throughput;
            }
            trace_printf(" %7lu |", thr);
        }
        trace_printf("\n");
    }

    trace_printf("\n2) Throughput (Bytes/sec) as a function of Tout\n");
    trace_printf(" Tout \\ P_drop |");
    for(int p=0; p<4; p++) trace_printf("    %2d%%   |", P_DROP_VALS[p]);
    trace_printf("\n------------------------------------------------------\n");
    for(int t=0; t<4; t++) {
        trace_printf("     %3lu ms   |", TOUT_VALS[t]);
        for(int p=0; p<4; p++) {
            uint32_t thr = 0;
            for(int i=0; i<16; i++) {
                if(results[i].p_drop == P_DROP_VALS[p] && results[i].tout == TOUT_VALS[t])
                    thr = results[i].throughput;
            }
            trace_printf(" %7lu |", thr);
        }
        trace_printf("\n");
    }

    trace_printf("\n3) Avg Transmissions & Dropped Max vs (P_drop, Tout)\n");
    trace_printf(" Run | P_drop |  Tout  | Avg Tx/Pkt | Dropped > 4 Tx\n");
    trace_printf("------------------------------------------------------\n");
    for(int i=0; i<16; i++) {
        trace_printf(" %2d  |   %2d%%  | %3lu ms |    %lu.%03lu   |      %lu\n",
                     i+1, results[i].p_drop, results[i].tout,
                     results[i].avg_tx_x1000 / 1000,
                     results[i].avg_tx_x1000 % 1000,
                     results[i].dropped_max);
    }
    trace_printf("======================================================\n");
}


/* ----- timer callback: just tells the sender the timer rang ----- */
static void vToutCallback(TimerHandle_t xTimer) {
    (void) xTimer;
    InboxMsg m = { MSG_TIMEOUT, 0 };
    xQueueSend(xSenderInbox, &m, 0);
}

/* ----- generator ----- */
static void vGeneratorTask(void *pv) {
    (void) pv;
    uint32_t seq = 0;
    for (;;) {
        if (ucDone || !run_active) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

        vTaskDelay(xRandArrival());
        if (!run_active) continue;

        Packet *p = pvPortMalloc(sizeof(Packet));
        if (p == NULL) continue;

        p->header.src    = 1;
        p->header.dst    = 2;
        p->header.length = usRandLength();
        p->header.seq    = seq++;

        /* Use small timeout to allow polling run_active state */
        while (xQueueSend(xPacketQueue, &p, pdMS_TO_TICKS(50)) != pdTRUE) {
            if (!run_active) {
                vPortFree(p);
                p = NULL;
                seq--; /* rollback sequence if packet dropped locally */
                break;
            }
        }
    }
}

/* ----- sender: send-and-wait ----- */
static void vSenderTask(void *pv) {
    (void) pv;
    for (;;) {
        if (ucDone || !run_active) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

        Packet *p = NULL;
        if (xQueueReceive(xPacketQueue, &p, pdMS_TO_TICKS(50)) != pdTRUE) continue;

        vDrainInbox();

        uint8_t acked = 0;
        for (uint8_t attempt = 1; attempt <= MAX_TX && !acked && run_active; attempt++) {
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

            while (xQueueSend(xLinkQueue, &item, pdMS_TO_TICKS(50)) != pdTRUE) {
                if (!run_active) {
                    vPortFree(copy);
                    vPortFree(item);
                    break;
                }
            }
            if (!run_active) break;

            xTimerChangePeriod(xToutTimer, pdMS_TO_TICKS(current_tout), portMAX_DELAY);
            xTimerReset(xToutTimer, portMAX_DELAY);

            uint8_t waiting = 1;
            while (waiting && run_active) {
                InboxMsg m;
                if (xQueueReceive(xSenderInbox, &m, pdMS_TO_TICKS(50)) == pdTRUE) {
                    if (m.kind == MSG_ACK && m.seq == p->header.seq) {
                        xTimerStop(xToutTimer, 0);
                        acked   = 1;
                        waiting = 0;
                    } else if (m.kind == MSG_TIMEOUT) {
                        waiting = 0;   /* outer loop retransmits or gives up */
                    }
                }
            }
        }

        if (!acked && run_active) {
            xSemaphoreTake(xStatsMutex, portMAX_DELAY);
            ulDroppedMax++;
            xSemaphoreGive(xStatsMutex);
        }

        if (p) vPortFree(p);
    }
}

/* ----- link: drop + delay, both directions ----- */
static void vLinkTask(void *pv) {
    (void) pv;
    for (;;) {
        if (ucDone || !run_active) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

        LinkItem *item = NULL;
        if (xQueueReceive(xLinkQueue, &item, pdMS_TO_TICKS(50)) != pdTRUE) continue;

        uint16_t threshold = item->isAck ? P_ACK : current_p_drop;

        if (ucRolledDrop(threshold)) {
            vPortFree(item->payload);
            vPortFree(item);
            continue;
        }

        /* Handle delay by breaking it into chunks to respect run_active bounds */
        uint32_t delay_left_ms = ulLinkDelayMs(item->length);
        while(delay_left_ms > 0 && run_active) {
            uint32_t chunk = (delay_left_ms > 10) ? 10 : delay_left_ms;
            vTaskDelay(pdMS_TO_TICKS(chunk));
            delay_left_ms -= chunk;
        }

        if (!run_active) {
            vPortFree(item->payload);
            vPortFree(item);
            continue;
        }

        if (item->isAck) {
            Ack *a = (Ack *) item->payload;
            InboxMsg m = { MSG_ACK, a->seq };
            xQueueSend(xSenderInbox, &m, pdMS_TO_TICKS(50));
            vPortFree(a);
        } else {
            Packet *p = (Packet *) item->payload;
            xQueueSend(xRxQueue, &p, pdMS_TO_TICKS(50));
        }
        vPortFree(item);
    }
}

/* ----- receiver: dedupe, count, ack back ----- */
static void vReceiverTask(void *pv) {
    (void) pv;
    int64_t highestSeen = -1;

    trace_printf("\n--- Starting Run 1/16: P_DROP=%d%%, TOUT=%lu ms ---\n", current_p_drop, current_tout);

    for (;;) {
        if (ucDone) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        if (!run_active) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }

        Packet *p = NULL;
        if (xQueueReceive(xRxQueue, &p, pdMS_TO_TICKS(50)) != pdTRUE) continue;

        if ((int64_t) p->header.seq > highestSeen) {
            highestSeen = p->header.seq;

            xSemaphoreTake(xStatsMutex, portMAX_DELAY);
            if (ulPacketsRx == 0) xStartTick = xTaskGetTickCount();
            ulPacketsRx++;
            ulTotalBytes += p->header.length;

            trace_printf("[Run %d/16] [RX] pkt=%lu  seq=%lu  bytes=%lu\n",
                         current_run_idx + 1, ulPacketsRx,
                         (unsigned long)p->header.seq, (unsigned long)p->header.length);

            /* End of Run Condition Reached */
            if (ulPacketsRx == TARGET && run_active) {
                run_active = 0; // Suspend other tasks

                TickType_t elapsed = xTaskGetTickCount() - xStartTick;
                uint32_t ms = elapsed * portTICK_PERIOD_MS;
                uint32_t thr = ms ? (uint32_t)(((uint64_t)ulTotalBytes * 1000u) / ms) : 0;

                results[current_run_idx].p_drop = current_p_drop;
                results[current_run_idx].tout = current_tout;
                results[current_run_idx].throughput = thr;
                results[current_run_idx].avg_tx_x1000 = (ulTotalTx * 1000u) / TARGET;
                results[current_run_idx].dropped_max = ulDroppedMax;

                current_run_idx++;

                if (current_run_idx < 16) {
                    /* Wait for suspended tasks to fully block, then clean up */
                    vTaskDelay(pdMS_TO_TICKS(150));
                    vFlushQueues();

                    /* Prepare state for next run */
                    ulPacketsRx = 0;
                    ulTotalBytes = 0;
                    ulTotalTx = 0;
                    ulDroppedMax = 0;
                    highestSeen = -1;

                    /* Calculate next parameters. Cycles:
                       Run 0-3  : P_DROP=1% (TOUT=150,175,200,225)
                       Run 4-7  : P_DROP=2% ... and so on */
                    current_p_drop = P_DROP_VALS[current_run_idx / 4];
                    current_tout   = TOUT_VALS[current_run_idx % 4];

                    trace_printf("\n--- Starting Run %d/16: P_DROP=%d%%, TOUT=%lu ms ---\n",
                                 current_run_idx + 1, current_p_drop, current_tout);

                    run_active = 1; // Unsuspend other tasks
                } else {
                    PrintFinalResults();
                    ucDone = 1;
                }
            }
            xSemaphoreGive(xStatsMutex);
        }

        /* ack every received packet, new or duplicate */
        if (run_active) {
            Ack *a = pvPortMalloc(sizeof(Ack));
            if (a != NULL) {
                a->src = 2;
                a->dst = 1;
                a->seq = p->header.seq;

                LinkItem *item = pvPortMalloc(sizeof(LinkItem));
                if (item != NULL) {
                    item->isAck   = 1;
                    item->payload = a;
                    item->length  = ACK_BYTES;
                    xQueueSend(xLinkQueue, &item, pdMS_TO_TICKS(50));
                } else {
                    vPortFree(a);
                }
            }
        }
        vPortFree(p);
    }
}

/* ----- main ----- */
int main(int argc, char *argv[]) {
    (void) argc; (void) argv;
    srand(1);

    xPacketQueue = xQueueCreate(64, sizeof(Packet *));
    xLinkQueue   = xQueueCreate(64, sizeof(LinkItem *));
    xRxQueue     = xQueueCreate(64, sizeof(Packet *));
    xSenderInbox = xQueueCreate(16, sizeof(InboxMsg));

    xToutTimer  = xTimerCreate("Tout", pdMS_TO_TICKS(current_tout), pdFALSE, NULL, vToutCallback);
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

void vApplicationStackOverflowHook(TaskHandle_t pxTask, char *pcTaskName) {
    (void) pxTask; (void) pcTaskName;
    for (;;);
}

void vApplicationIdleHook(void) { }
void vApplicationTickHook(void) { }

StaticTask_t xIdleTaskTCB CCM_RAM;
StackType_t  uxIdleTaskStack[configMINIMAL_STACK_SIZE] CCM_RAM;

void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer,
                                   StackType_t **ppxIdleTaskStackBuffer,
                                   uint32_t *pulIdleTaskStackSize) {
    *ppxIdleTaskTCBBuffer   = &xIdleTaskTCB;
    *ppxIdleTaskStackBuffer = uxIdleTaskStack;
    *pulIdleTaskStackSize   = configMINIMAL_STACK_SIZE;
}

static StaticTask_t xTimerTaskTCB CCM_RAM;
static StackType_t  uxTimerTaskStack[configTIMER_TASK_STACK_DEPTH] CCM_RAM;

void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer,
                                    StackType_t **ppxTimerTaskStackBuffer,
                                    uint32_t *pulTimerTaskStackSize) {
    *ppxTimerTaskTCBBuffer   = &xTimerTaskTCB;
    *ppxTimerTaskStackBuffer = uxTimerTaskStack;
    *pulTimerTaskStackSize   = configTIMER_TASK_STACK_DEPTH;
}
