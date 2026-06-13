/*
 * Network Communication Simulation - Send and Wait Protocol
 * FreeRTOS on STM32F4
 *
 * Runs all 16 combinations of P_drop x Tout automatically.
 * Progress is printed during each run:
 * [Run R/16 | P=X% | T=Yms] Pkt N/2000 ...
 * At the end a compact CSV-ready table is printed for charting.
 *
 * MEMORY OWNERSHIP MODEL:
 * - The SenderTX task owns the original Packet_t for the full
 * retransmission lifecycle and frees it exactly once at the end.
 * - To transmit, the sender allocates a SEPARATE copy of the packet
 * and hands that copy to the link. The link owns that copy and
 * frees it (on drop) or hands it to the receiver (who frees it).
 * - ACKs are allocated by the receiver, owned by the link, then by
 * the sender, who frees them.
 * This way no memory block ever has two owners → no double-free,
 * no use-after-free.
 *
 * Trace output via trace_printf()/trace_puts(). No %f used anywhere.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "diag/trace.h"

/* Kernel includes */
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "timers.h"
#include "semphr.h"

#define CCM_RAM __attribute__((section(".ccmram")))

/* ============================================================
 * NETWORK SIMULATION PARAMETERS (fixed)
 * ============================================================ */
#define L1                  500         /* Min packet length (bytes)        */
#define L2                  1500        /* Max packet length (bytes)        */
#define T1_MS               100         /* Min inter-packet time (ms)       */
#define T2_MS               200         /* Max inter-packet time (ms)       */
#define K                   40          /* ACK size (bytes)                 */
#define C                   100000      /* Link capacity (bits/sec)         */
#define D_MS                5           /* Propagation delay (ms)           */
#define P_ACK_THRESH        1           /* ACK drop probability = 1%        */
#define MAX_RETRIES         4           /* Max transmission attempts        */
#define TARGET_PACKETS      2000        /* Stop after this many received    */
#define PACKET_QUEUE_SIZE   20          /* Generated packets queue depth    */
#define LINK_QUEUE_SIZE     20          /* Link queue depth                 */

/* ============================================================
 * SWEEP PARAMETER TABLES  (4 x 4 = 16 runs total)
 * ============================================================ */
static const uint32_t P_DROP_TABLE[4]  = {1,   2,   4,   8  };
static const uint32_t TOUT_TABLE[4]    = {150, 175, 200, 225 };
#define NUM_P_DROP   4
#define NUM_TOUT     4
#define TOTAL_RUNS   (NUM_P_DROP * NUM_TOUT)   /* 16 */

/* ============================================================
 * CURRENT-RUN ACTIVE PARAMETERS
 * (written before starting a run, read by all tasks)
 * ============================================================ */
static volatile uint32_t gPdropPct = 1;    /* current drop %   */
static volatile uint32_t gToutMs   = 150;  /* current Tout ms  */
static volatile uint32_t gRunIndex = 0;    /* 1-based run #    */
static volatile uint32_t gUlSeqNum = 0;    /* Global unique sequence tracker per run */

/* ============================================================
 * DATA STRUCTURES
 * ============================================================ */

typedef struct {
    uint8_t  sender_id;     /* 1 = Node1                                    */
    uint8_t  dest_id;       /* 2 = Node2                                    */
    uint16_t length;        /* Total packet length in bytes                 */
    uint32_t seq_num;       /* Sequence number, starts at 0                 */
} PacketHeader_t;           /* H = 8 bytes                                  */

typedef struct {
    PacketHeader_t header;
    uint8_t payload[];      /* Flexible Array Member for precise allocation */
} Packet_t;

typedef struct {
    uint8_t  sender_id;     /* 2 = Node2                                    */
    uint8_t  dest_id;       /* 1 = Node1                                    */
    uint32_t seq_num;       /* Sequence number being acknowledged           */
    uint8_t  padding[34];   /* Pad to K=40 bytes                            */
} ACK_t;

/*
 * One item travelling over the link.
 * For data : pPacket points to a COPY owned by the link.
 * For ACK  : pAck points to an ACK owned by the link.
 */
typedef struct {
    uint8_t    is_ack;      /* 1 = ACK,  0 = Data packet                   */
    Packet_t  *pPacket;     /* Valid when is_ack == 0                       */
    ACK_t     *pAck;        /* Valid when is_ack == 1                       */
    uint32_t   delay_ms;    /* Total link delay for this item               */
} LinkItem_t;

/* ============================================================
 * RESULT STORAGE  (one entry per run)
 * ============================================================ */
typedef struct {
    uint32_t pdrop_pct;
    uint32_t tout_ms;
    uint32_t packets_received;
    uint32_t total_bytes;
    uint32_t duration_ms;
    uint32_t throughput_whole;    /* bytes/sec integer part   */
    uint32_t throughput_frac;     /* bytes/sec fractional x100 */
    uint32_t avg_tx_whole;        /* avg attempts integer part */
    uint32_t avg_tx_frac;         /* avg attempts frac x100    */
    uint32_t pkts_dropped_max;
    uint32_t total_transmissions;
} RunResult_t;

static RunResult_t gResults[TOTAL_RUNS];

/* ============================================================
 * GLOBAL QUEUE HANDLES
 * ============================================================ */
static QueueHandle_t xGeneratedPacketQueue; /* Generator  → SenderTX        */
static QueueHandle_t xTxToLinkQueue;        /* SenderTX   → Link            */
static QueueHandle_t xLinkToRxQueue;        /* Link       → Receiver        */
static QueueHandle_t xAckToLinkQueue;       /* Receiver   → Link (ACKs)     */
static QueueHandle_t xLinkToTxQueue;        /* Link       → SenderTX (ACKs) */

/* ============================================================
 * GLOBAL TIMER AND SEMAPHORE HANDLES
 * ============================================================ */
static TimerHandle_t     xTimeoutTimer      = NULL;
static SemaphoreHandle_t xRunStartSemaphore = NULL;

/* ============================================================
 * SHARED STATISTICS  (reset before each run)
 * ============================================================ */
volatile uint32_t   ulTotalBytesReceived = 0;
volatile uint32_t   ulPacketsReceived    = 0;
volatile uint32_t   ulPacketsDroppedMax  = 0;
volatile uint32_t   ulTotalTransmissions = 0;
volatile TickType_t xSimulationStartTick = 0;

/* Run control flags */
static volatile uint8_t ucSimulationDone = 0;
static volatile uint8_t ucRunReady       = 0;
static volatile uint8_t ucAllRunsDone    = 0;

/* Flag set by timer callback, polled by SenderTX */
static volatile uint8_t ucTimeoutFlag = 0;

/* ============================================================
 * PROTOTYPES
 * ============================================================ */
static void vRunControlTask      (void *pvParameters);
static void vSenderGeneratorTask (void *pvParameters);
static void vSenderTxTask        (void *pvParameters);
static void vLinkTask            (void *pvParameters);
static void vReceiverTask        (void *pvParameters);
static void prvTimeoutCallback   (TimerHandle_t xTimer);
static uint32_t ulRandomRange    (uint32_t ulMin, uint32_t ulMax);
static uint32_t ulCalcLinkDelay  (uint16_t usLengthBytes);
static void     vDrainAckQueue   (void);
static void     vDrainAllQueues  (void);
static void     vPrintResultsTable(void);

/* ============================================================
 * STATIC MEMORY FOR RTOS (CCM RAM)
 * ============================================================ */
StaticTask_t xIdleTaskTCB CCM_RAM;
StackType_t  uxIdleTaskStack[configMINIMAL_STACK_SIZE] CCM_RAM;

static StaticTask_t xTimerTaskTCB CCM_RAM;
static StackType_t  uxTimerTaskStack[configTIMER_TASK_STACK_DEPTH] CCM_RAM;

/* ============================================================
 * m a i n
 * ============================================================ */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wmissing-declarations"
#pragma GCC diagnostic ignored "-Wreturn-type"

int main(int argc, char *argv[])
{
    trace_puts("=== Network Simulation — Full 16-Run Sweep ===");
    trace_printf("Pdrop values: {1,2,4,8}%%   Tout values: {150,175,200,225} ms\n");
    trace_printf("Target packets per run: %u\n", TARGET_PACKETS);

    /* 1. Create Synchronization Semaphore */
    xRunStartSemaphore = xSemaphoreCreateBinary();
    if (xRunStartSemaphore == NULL) {
        trace_puts("ERROR: Semaphore creation failed");
        for (;;);
    }

    /* 2. Create Queues (Optimized uniform capacities) */
    xGeneratedPacketQueue = xQueueCreate(PACKET_QUEUE_SIZE, sizeof(Packet_t *));
    xTxToLinkQueue        = xQueueCreate(LINK_QUEUE_SIZE,   sizeof(LinkItem_t *)); /* Expanded to 20 to prevent Sender deadlocks */
    xLinkToRxQueue        = xQueueCreate(LINK_QUEUE_SIZE,   sizeof(LinkItem_t *));
    xAckToLinkQueue       = xQueueCreate(LINK_QUEUE_SIZE,   sizeof(LinkItem_t *));
    xLinkToTxQueue        = xQueueCreate(LINK_QUEUE_SIZE,   sizeof(LinkItem_t *));

    if (xGeneratedPacketQueue == NULL || xTxToLinkQueue  == NULL ||
        xLinkToRxQueue        == NULL || xAckToLinkQueue == NULL ||
        xLinkToTxQueue        == NULL)
    {
        trace_puts("ERROR: Queue creation failed");
        for (;;);
    }
    trace_puts("Queues created OK");

    /* 3. Create timeout timer (one-shot) */
    xTimeoutTimer = xTimerCreate(
        "Tout",
        pdMS_TO_TICKS(150),
        pdFALSE,
        (void *) 0,
        prvTimeoutCallback
    );

    if (xTimeoutTimer == NULL) {
        trace_puts("ERROR: Timer creation failed");
        for (;;);
    }
    trace_puts("Timeout timer created OK");

    /* 4. Create Tasks */
    xTaskCreate(vRunControlTask,      "RunCtrl",   512,  NULL, 3, NULL);
    xTaskCreate(vSenderGeneratorTask, "SenderGen", 1024, NULL, 2, NULL);
    xTaskCreate(vSenderTxTask,        "SenderTX",  1024, NULL, 2, NULL);
    xTaskCreate(vLinkTask,            "Link",       1024, NULL, 2, NULL);
    xTaskCreate(vReceiverTask,        "Receiver",   1024, NULL, 2, NULL);

    trace_puts("Tasks created OK");
    trace_puts("Handing control to FreeRTOS scheduler...");
    vTaskStartScheduler();

    return 0;
}

#pragma GCC diagnostic pop

/* ============================================================
 * HELPER FUNCTIONS
 * ============================================================ */

static uint32_t ulRandomRange(uint32_t ulMin, uint32_t ulMax)
{
    return ulMin + (uint32_t)(rand() % (int)(ulMax - ulMin + 1));
}

static uint32_t ulCalcLinkDelay(uint16_t usLengthBytes)
{
    uint32_t tx_ms = ((uint32_t)usLengthBytes * 8UL * 1000UL) / C;
    return (uint32_t)D_MS + tx_ms;
}

static void vDrainAckQueue(void)
{
    LinkItem_t *pStale = NULL;
    while (xQueueReceive(xLinkToTxQueue, &pStale, 0) == pdPASS) {
        vPortFree(pStale->pAck);
        vPortFree(pStale);
    }
}

static void vDrainAllQueues(void)
{
    LinkItem_t *pItem = NULL;
    Packet_t   *pPkt  = NULL;

    while (xQueueReceive(xGeneratedPacketQueue, &pPkt, 0) == pdPASS) {
        vPortFree(pPkt);
    }
    while (xQueueReceive(xTxToLinkQueue, &pItem, 0) == pdPASS) {
        vPortFree(pItem->pPacket);
        vPortFree(pItem);
    }
    while (xQueueReceive(xLinkToRxQueue, &pItem, 0) == pdPASS) {
        vPortFree(pItem->pPacket);
        vPortFree(pItem);
    }
    while (xQueueReceive(xAckToLinkQueue, &pItem, 0) == pdPASS) {
        vPortFree(pItem->pAck);
        vPortFree(pItem);
    }
    while (xQueueReceive(xLinkToTxQueue, &pItem, 0) == pdPASS) {
        vPortFree(pItem->pAck);
        vPortFree(pItem);
    }
}

static void vPrintResultsTable(void)
{
    trace_puts("");
    trace_puts("############################################################");
    trace_puts("#           COMPLETE SIMULATION RESULTS — ALL 16 RUNS      #");
    trace_puts("############################################################");
    trace_puts("");

    trace_puts("--- TABLE 1: Throughput (bytes/sec) ---");
    trace_puts("Pdrop\\Tout , 150ms , 175ms , 200ms , 225ms");

    uint32_t pi, ti, ri;
    for (pi = 0; pi < NUM_P_DROP; pi++) {
        trace_printf("%u%% ", P_DROP_TABLE[pi]);
        for (ti = 0; ti < NUM_TOUT; ti++) {
            ri = pi * NUM_TOUT + ti;
            trace_printf(", %lu.%02lu", gResults[ri].throughput_whole, gResults[ri].throughput_frac);
        }
        trace_puts("");
    }
    trace_puts("");

    trace_puts("--- TABLE 2: Avg TX Attempts per Packet ---");
    trace_puts("Pdrop\\Tout , 150ms , 175ms , 200ms , 225ms");

    for (pi = 0; pi < NUM_P_DROP; pi++) {
        trace_printf("%u%% ", P_DROP_TABLE[pi]);
        for (ti = 0; ti < NUM_TOUT; ti++) {
            ri = pi * NUM_TOUT + ti;
            trace_printf(", %lu.%02lu", gResults[ri].avg_tx_whole, gResults[ri].avg_tx_frac);
        }
        trace_puts("");
    }
    trace_puts("");

    trace_puts("--- TABLE 3: Packets Dropped (exceeded 4 attempts) ---");
    trace_puts("Pdrop\\Tout , 150ms , 175ms , 200ms , 225ms");

    for (pi = 0; pi < NUM_P_DROP; pi++) {
        trace_printf("%u%% ", P_DROP_TABLE[pi]);
        for (ti = 0; ti < NUM_TOUT; ti++) {
            ri = pi * NUM_TOUT + ti;
            trace_printf(", %lu", gResults[ri].pkts_dropped_max);
        }
        trace_puts("");
    }
    trace_puts("");

    trace_puts("--- CSV DUMP (copy into Excel/Python) ---");
    trace_puts("Run,Pdrop_pct,Tout_ms,Throughput_bytes_per_sec,Avg_TX_attempts,Pkts_dropped_gt4,Duration_ms,Total_bytes");

    for (ri = 0; ri < TOTAL_RUNS; ri++) {
        RunResult_t *r = &gResults[ri];
        trace_printf("%lu,%lu,%lu,%lu.%02lu,%lu.%02lu,%lu,%lu,%lu\n",
                     ri + 1, r->pdrop_pct, r->tout_ms,
                     r->throughput_whole, r->throughput_frac,
                     r->avg_tx_whole,     r->avg_tx_frac,
                     r->pkts_dropped_max, r->duration_ms, r->total_bytes);
    }
    trace_puts("");
    trace_puts("############################################################");
    trace_puts("#                  ALL RUNS COMPLETE                       #");
    trace_puts("############################################################");
}

/* ============================================================
 * TASK: vRunControlTask
 * ============================================================ */
static void vRunControlTask(void *pvParameters)
{
    vTaskDelay(pdMS_TO_TICKS(100));
    uint32_t pi, ti, ri = 0;

    for (pi = 0; pi < NUM_P_DROP; pi++) {
        for (ti = 0; ti < NUM_TOUT; ti++) {

            gPdropPct = P_DROP_TABLE[pi];
            gToutMs   = TOUT_TABLE[ti];
            gRunIndex = ri + 1;

            ulTotalBytesReceived = 0;
            ulPacketsReceived    = 0;
            ulPacketsDroppedMax  = 0;
            ulTotalTransmissions = 0;
            ucTimeoutFlag        = 0;
            ucSimulationDone     = 0;
            gUlSeqNum            = 0;

            xTimerChangePeriod(xTimeoutTimer, pdMS_TO_TICKS(gToutMs), 0);

            trace_puts("------------------------------------------------------------");
            trace_printf("[RunCtrl] Starting Run %lu/%u  P_drop=%lu%%  Tout=%lu ms\n",
                         gRunIndex, TOTAL_RUNS, gPdropPct, gToutMs);
            trace_puts("------------------------------------------------------------");

            xSimulationStartTick = xTaskGetTickCount();

            ucRunReady = 1;
            xSemaphoreGive(xRunStartSemaphore);

            while (!ucSimulationDone) {
                vTaskDelay(pdMS_TO_TICKS(200));
            }

            vTaskDelay(pdMS_TO_TICKS(500));

            ucRunReady = 0;
            xSemaphoreTake(xRunStartSemaphore, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
            vDrainAllQueues();

            uint32_t dur_ms = (xTaskGetTickCount() - xSimulationStartTick) * portTICK_PERIOD_MS;

            RunResult_t *res = &gResults[ri];
            res->pdrop_pct        = gPdropPct;
            res->tout_ms          = gToutMs;
            res->packets_received = ulPacketsReceived;
            res->total_bytes      = ulTotalBytesReceived;
            res->duration_ms      = dur_ms;
            res->pkts_dropped_max = ulPacketsDroppedMax;
            res->total_transmissions = ulTotalTransmissions;

            if (dur_ms > 0) {
                uint32_t th_x100 = (ulTotalBytesReceived * 100000UL) / dur_ms;
                res->throughput_whole = th_x100 / 100;
                res->throughput_frac  = th_x100 % 100;
            } else {
                res->throughput_whole = 0; res->throughput_frac = 0;
            }

            if (ulPacketsReceived > 0) {
                uint32_t av_x100 = (ulTotalTransmissions * 100UL) / ulPacketsReceived;
                res->avg_tx_whole = av_x100 / 100;
                res->avg_tx_frac  = av_x100 % 100;
            } else {
                res->avg_tx_whole = 0; res->avg_tx_frac = 0;
            }

            trace_printf("[RunCtrl] Run %lu done — Throughput=%lu.%02lu B/s  AvgTX=%lu.%02lu  DroppedMax=%lu\n",
                         gRunIndex, res->throughput_whole, res->throughput_frac, res->avg_tx_whole, res->avg_tx_frac, res->pkts_dropped_max);

            ri++;
        }
    }

    ucAllRunsDone = 1;
    vPrintResultsTable();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

/* ============================================================
 * TASK: vSenderGeneratorTask
 * ============================================================ */
static void vSenderGeneratorTask(void *pvParameters)
{
    trace_puts("[Generator] Task started");

    for (;;)
    {
        if (ucAllRunsDone) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        if (!ucRunReady || ucSimulationDone) {
            if (!ucRunReady && xRunStartSemaphore != NULL) {
                if (xSemaphoreTake(xRunStartSemaphore, portMAX_DELAY) == pdTRUE) {
                    xSemaphoreGive(xRunStartSemaphore);
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            continue;
        }

        uint32_t delay_ms = ulRandomRange(T1_MS, T2_MS);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));

        if (!ucRunReady || ucSimulationDone) {
            continue;
        }

        uint16_t pkt_len = (uint16_t) ulRandomRange(L1, L2);
        Packet_t *pPacket = (Packet_t *) pvPortMalloc(pkt_len);
        if (pPacket == NULL) {
            trace_puts("[Generator] ERROR: malloc failed");
            continue;
        }

        pPacket->header.sender_id = 1;
        pPacket->header.dest_id   = 2;
        pPacket->header.seq_num   = gUlSeqNum++;
        pPacket->header.length    = pkt_len;

        memset(pPacket->payload, 0xAB, pkt_len - sizeof(PacketHeader_t));

        if (xQueueSend(xGeneratedPacketQueue, &pPacket, pdMS_TO_TICKS(100)) != pdPASS) {
            vPortFree(pPacket);
        }
    }
}

/* ============================================================
 * TASK: vSenderTxTask
 * ============================================================ */
static void vSenderTxTask(void *pvParameters)
{
    trace_puts("[SenderTX] Task started");

    for (;;)
    {
        if (ucAllRunsDone) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        if (!ucRunReady || ucSimulationDone) {
            if (!ucRunReady && xRunStartSemaphore != NULL) {
                if (xSemaphoreTake(xRunStartSemaphore, portMAX_DELAY) == pdTRUE) {
                    xSemaphoreGive(xRunStartSemaphore);
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            continue;
        }

        Packet_t *pPacket = NULL;
        if (xQueueReceive(xGeneratedPacketQueue, &pPacket, pdMS_TO_TICKS(200)) != pdPASS) {
            continue;
        }

        if (!ucRunReady || ucSimulationDone) {
            vPortFree(pPacket);
            continue;
        }

        vDrainAckQueue();

        uint8_t ucAttempt = 0;
        uint8_t ucAckd    = 0;

        while (ucAttempt < MAX_RETRIES && !ucAckd && ucRunReady && !ucSimulationDone && !ucAllRunsDone)
        {
            ucAttempt++;
            ulTotalTransmissions++;

            Packet_t *pCopy = (Packet_t *) pvPortMalloc(pPacket->header.length);
            if (pCopy == NULL) {
                trace_puts("[SenderTX] ERROR: malloc failed for copy");
                break;
            }
            memcpy(pCopy, pPacket, pPacket->header.length);

            LinkItem_t *pItem = (LinkItem_t *) pvPortMalloc(sizeof(LinkItem_t));
            if (pItem == NULL) {
                trace_puts("[SenderTX] ERROR: malloc failed for LinkItem");
                vPortFree(pCopy);
                break;
            }
            pItem->is_ack   = 0;
            pItem->pPacket  = pCopy;
            pItem->pAck     = NULL;
            pItem->delay_ms = ulCalcLinkDelay(pPacket->header.length);

            if (xQueueSend(xTxToLinkQueue, &pItem, pdMS_TO_TICKS(200)) != pdPASS) {
                vPortFree(pCopy);
                vPortFree(pItem);
                vTaskDelay(pdMS_TO_TICKS(gToutMs));
                continue;
            }

            ucTimeoutFlag = 0;
            xTimerChangePeriod(xTimeoutTimer, pdMS_TO_TICKS(gToutMs), 0);
            xTimerStart(xTimeoutTimer, 0);

            uint8_t ucWaiting = 1;
            while (ucWaiting)
            {
                LinkItem_t *pAckItem = NULL;

                if (xQueueReceive(xLinkToTxQueue, &pAckItem, pdMS_TO_TICKS(10)) == pdPASS)
                {
                    uint8_t ucMatch = (pAckItem->is_ack && pAckItem->pAck->seq_num == pPacket->header.seq_num);

                    vPortFree(pAckItem->pAck);
                    vPortFree(pAckItem);

                    if (ucMatch) {
                        xTimerStop(xTimeoutTimer, 0);
                        ucAckd    = 1;
                        ucWaiting = 0;
                    }
                }
                else if (ucTimeoutFlag)
                {
                    ucTimeoutFlag = 0;
                    ucWaiting     = 0;
                }

                if (!ucRunReady || ucSimulationDone) {
                    ucWaiting = 0;
                }
            }
        }

        if (!ucAckd) {
            ulPacketsDroppedMax++;
        }

        vPortFree(pPacket);
    }
}

/* ============================================================
 * TASK: vLinkTask (Optimized with high-speed ACK flushing loop)
 * ============================================================ */
static void vLinkTask(void *pvParameters)
{
    trace_puts("[Link] Task started");

    for (;;)
    {
        if (ucAllRunsDone) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        if (!ucRunReady) {
            if (xRunStartSemaphore != NULL) {
                if (xSemaphoreTake(xRunStartSemaphore, portMAX_DELAY) == pdTRUE) {
                    xSemaphoreGive(xRunStartSemaphore);
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            continue;
        }

        /* 1. Forward Data packets: Node1 → Node2 */
        LinkItem_t *pItem = NULL;
        if (xQueueReceive(xTxToLinkQueue, &pItem, pdMS_TO_TICKS(10)) == pdPASS)
        {
            vTaskDelay(pdMS_TO_TICKS(pItem->delay_ms));

            if ((uint32_t)(rand() % 100) < gPdropPct) {
                vPortFree(pItem->pPacket);
                vPortFree(pItem);
            } else {
                if (xQueueSend(xLinkToRxQueue, &pItem, pdMS_TO_TICKS(100)) != pdPASS) {
                    vPortFree(pItem->pPacket);
                    vPortFree(pItem);
                }
            }
        }

        /* 2. Rapidly Drain all backward ACKs: Node2 → Node1
         * Changed to 'while' loop to prevent ACK delay accumulation */
        LinkItem_t *pAckItem = NULL;
        while (xQueueReceive(xAckToLinkQueue, &pAckItem, 0) == pdPASS)
        {
            vTaskDelay(pdMS_TO_TICKS(pAckItem->delay_ms));

            if ((rand() % 100) < P_ACK_THRESH) {
                vPortFree(pAckItem->pAck);
                vPortFree(pAckItem);
            } else {
                if (xQueueSend(xLinkToTxQueue, &pAckItem, pdMS_TO_TICKS(100)) != pdPASS) {
                    vPortFree(pAckItem->pAck);
                    vPortFree(pAckItem);
                }
            }
        }
    }
}

/* ============================================================
 * TASK: vReceiverTask
 * ============================================================ */
static void vReceiverTask(void *pvParameters)
{
    trace_puts("[Receiver] Task started");
    uint32_t ulLastUniqueSeq = 0xFFFFFFFF;

    for (;;)
    {
        if (ucAllRunsDone) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        if (!ucRunReady || ucSimulationDone) {
            if (!ucRunReady && xRunStartSemaphore != NULL) {
                if (xSemaphoreTake(xRunStartSemaphore, portMAX_DELAY) == pdTRUE) {
                    xSemaphoreGive(xRunStartSemaphore);
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            if (!ucSimulationDone) {
                ulLastUniqueSeq = 0xFFFFFFFF;
            }
            continue;
        }

        LinkItem_t *pItem = NULL;
        if (xQueueReceive(xLinkToRxQueue, &pItem, pdMS_TO_TICKS(200)) != pdPASS) {
            continue;
        }

        Packet_t *pPacket = pItem->pPacket;

        if (pPacket->header.seq_num != ulLastUniqueSeq)
        {
            ulLastUniqueSeq       = pPacket->header.seq_num;
            ulTotalBytesReceived += pPacket->header.length;
            ulPacketsReceived++;

            if ((ulPacketsReceived % 1) == 0 || ulPacketsReceived == 1) {
                trace_printf("[Run %lu/%u | P=%lu%% | T=%lu ms] Received %lu / %u packets\n",
                             gRunIndex, TOTAL_RUNS, gPdropPct, gToutMs, ulPacketsReceived, TARGET_PACKETS);
            }
        }

        ACK_t *pAck = (ACK_t *) pvPortMalloc(sizeof(ACK_t));
        if (pAck != NULL)
        {
            pAck->sender_id = 2;
            pAck->dest_id   = 1;
            pAck->seq_num   = pPacket->header.seq_num;
            memset(pAck->padding, 0, sizeof(pAck->padding));

            LinkItem_t *pAckItem = (LinkItem_t *) pvPortMalloc(sizeof(LinkItem_t));
            if (pAckItem != NULL)
            {
                pAckItem->is_ack   = 1;
                pAckItem->pAck     = pAck;
                pAckItem->pPacket  = NULL;
                pAckItem->delay_ms = ulCalcLinkDelay(K);

                if (xQueueSend(xAckToLinkQueue, &pAckItem, pdMS_TO_TICKS(100)) != pdPASS) {
                    vPortFree(pAck);
                    vPortFree(pAckItem);
                }
            } else {
                vPortFree(pAck);
            }
        }

        vPortFree(pPacket);
        vPortFree(pItem);

        if (ulPacketsReceived >= TARGET_PACKETS && !ucSimulationDone)
        {
            ucSimulationDone = 1;
            uint32_t dur_ms = (xTaskGetTickCount() - xSimulationStartTick) * portTICK_PERIOD_MS;

            uint32_t th_whole = 0, th_frac = 0;
            if (dur_ms > 0) {
                uint32_t th_x100 = (ulTotalBytesReceived * 100000UL) / dur_ms;
                th_whole = th_x100 / 100; th_frac = th_x100 % 100;
            }

            uint32_t av_whole = 0, av_frac = 0;
            if (ulPacketsReceived > 0) {
                uint32_t av_x100 = (ulTotalTransmissions * 100UL) / ulPacketsReceived;
                av_whole = av_x100 / 100; av_frac = av_x100 % 100;
            }

            trace_puts("-------------------------------------------");
            trace_printf("[Run %lu/%u DONE]  P_drop=%lu%%  Tout=%lu ms\n", gRunIndex, TOTAL_RUNS, gPdropPct, gToutMs);
            trace_printf("  Packets received : %lu\n",      ulPacketsReceived);
            trace_printf("  Throughput       : %lu.%02lu bytes/sec\n", th_whole, th_frac);
            trace_printf("  Avg TX attempts  : %lu.%02lu per packet\n", av_whole, av_frac);
            trace_printf("  Pkts dropped(>4) : %lu\n",      ulPacketsDroppedMax);
            trace_puts("-------------------------------------------");

            ulLastUniqueSeq = 0xFFFFFFFF;
        }
    }
}

/* ============================================================
 * TIMER CALLBACK & FreeRTOS HOOKS
 * ============================================================ */
static void prvTimeoutCallback(TimerHandle_t xTimer)
{
    ucTimeoutFlag = 1;
}

void vApplicationMallocFailedHook(void)
{
    trace_puts("FATAL: malloc failed - heap exhausted!");
    for (;;);
}

void vApplicationStackOverflowHook(TaskHandle_t pxTask, char *pcTaskName)
{
    (void) pxTask;
    trace_puts("FATAL: Stack overflow in task:");
    trace_puts(pcTaskName);
    for (;;);
}

void vApplicationIdleHook(void)
{
    volatile size_t xFree = xPortGetFreeHeapSize();
    (void) xFree;
}

void vApplicationTickHook(void) { }

void vApplicationGetIdleTaskMemory(StaticTask_t **ppxIdleTaskTCBBuffer, StackType_t  **ppxIdleTaskStackBuffer, uint32_t *pulIdleTaskStackSize)
{
    *ppxIdleTaskTCBBuffer   = &xIdleTaskTCB;
    *ppxIdleTaskStackBuffer = uxIdleTaskStack;
    *pulIdleTaskStackSize   = configMINIMAL_STACK_SIZE;
}

void vApplicationGetTimerTaskMemory(StaticTask_t **ppxTimerTaskTCBBuffer, StackType_t  **ppxTimerTaskStackBuffer, uint32_t *pulTimerTaskStackSize)
{
    *ppxTimerTaskTCBBuffer   = &xTimerTaskTCB;
    *ppxTimerTaskStackBuffer = uxTimerTaskStack;
    *pulTimerTaskStackSize   = configTIMER_TASK_STACK_DEPTH;
}
