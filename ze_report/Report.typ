#set page("a4", margin: 2cm)
#set text(size: 10pt, font: "Libertinus Serif")
#set par(justify: true, leading: 0.5em)
#set heading(numbering: "1.")
#show heading: it => {
  set par(leading: 0.65em)
  it
}

#show raw.where(block: true): it => {
  set text(size: 8pt)
  block(stroke: 0.5pt + gray, inset: 6pt, it)
}

#figure(
  align(center)[#table(
    columns: (12%, 13%, 24%, 51%),
    align: (center, center, center, center),
    table.header(
      table.cell(align: center)[BN],
      table.cell(align: center)[Section],
      table.cell(align: center)[Student ID],
      table.cell(align: center)[اسم الطالب],
    ),
    table.hline(),
    table.cell(align: center)[#strong[600]],
    table.cell(align: center)[#strong[5]],
    table.cell(align: center)[#strong[91241076]],
    table.cell(align: center)[#strong[منير محمد علي]],
    table.cell(align: center)[],
    table.cell(align: center)[],
    table.cell(align: center)[#strong[91240871]],
    table.cell(align: center)[#strong[يوسف حجاج فوزي]],
  )],
  kind: table,
)

#strong[Important Note: Maximum document length is 5 pages.]

= System Design

== Overview

This project implements the *Send-and-Wait* (S&W) protocol using FreeRTOS on an STM32F407 emulated via QEMU. Node 1 generates data packets with random length $L in [500, 1500]$ bytes at random intervals $[100, 200]$ ms. Packets traverse a link with drop probability $P_d$ (data) and $P_a = 1%$ (ACKs), transmission delay $(L * 8) / C$ ($C = 100$ kbit/s), and propagation $D = 5$ ms. Node 2 acknowledges each received packet. The sender uses a timeout timer $T_"out"$ for loss detection and retransmits up to 4 times.

The system decomposes into four FreeRTOS tasks, four queues, and one software timer (Figure 1).

== Data Structures, Queues, and Tasks

Key structures and handles (lines 37--87 of main.c):

#figure(
  image("figures/data_structures.png", width: 45%),
  caption: [Figure 1: Core Data Structures],
)

```c
typedef struct {
    uint8_t  src, dst;
    uint16_t length;
    uint32_t seq;
} Header;

typedef struct { Header header; uint8_t payload[1492]; } Packet;

typedef struct { uint8_t src, dst; uint32_t seq; } Ack;

typedef struct {
    uint8_t  isAck;
    void    *payload;   // Packet* or Ack*
    uint16_t length;
} LinkItem;

typedef enum { MSG_ACK, MSG_TIMEOUT } MsgKind;
typedef struct { MsgKind kind; uint32_t seq; } InboxMsg;

static QueueHandle_t xPacketQueue, xLinkQueue, xRxQueue, xSenderInbox;
static TimerHandle_t xToutTimer;
```

Four tasks are created at priority 2, plus a timer at priority `configMAX_PRIORITIES - 1`:

```c
xTaskCreate(vGeneratorTask, "Gen",  configMINIMAL_STACK_SIZE,     NULL, 2, NULL);
xTaskCreate(vSenderTask,    "Send", configMINIMAL_STACK_SIZE * 2, NULL, 2, NULL);
xTaskCreate(vLinkTask,      "Link", configMINIMAL_STACK_SIZE,     NULL, 2, NULL);
xTaskCreate(vReceiverTask,  "Recv", configMINIMAL_STACK_SIZE,     NULL, 2, NULL);

#define configTIMER_TASK_PRIORITY (configMAX_PRIORITIES - 1)
#define configTIMER_QUEUE_LENGTH  20
```

The timer is armed by the sender on each transmission attempt via `xTimerReset`, and the callback posts `MSG_TIMEOUT` to the sender's inbox:

```c
static void vToutCallback(TimerHandle_t xTimer) {
    (void) xTimer;
    InboxMsg m = { MSG_TIMEOUT, 0 };
    xQueueSend(xSenderInbox, &m, 0);
}
```

#figure(
  image("figures/task_architecture.png", width: 75%),
  caption: [Figure 2: Task and Queue Architecture],
)

== Sender: Send-and-Wait with Retransmission

The sender dequeues a packet, copies it to a fresh `LinkItem`, enqueues it onto `xLinkQueue`, and starts the timeout timer. It then blocks on `xSenderInbox` waiting for a matching ACK or a timeout:

```c
for (uint8_t attempt = 1; attempt <= MAX_TX && !acked && run_active; attempt++) {
    Packet *copy = pvPortMalloc(sizeof(Packet));
    memcpy(copy, p, sizeof(Packet));
    LinkItem *item = pvPortMalloc(sizeof(LinkItem));
    item->isAck = 0;  item->payload = copy;  item->length = p->header.length;

    xQueueSend(xLinkQueue, &item, pdMS_TO_TICKS(50));

    xTimerChangePeriod(xToutTimer, pdMS_TO_TICKS(current_tout), portMAX_DELAY);
    xTimerReset(xToutTimer, portMAX_DELAY);

    uint8_t waiting = 1;
    while (waiting && run_active) {
        InboxMsg m;
        if (xQueueReceive(xSenderInbox, &m, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (m.kind == MSG_ACK && m.seq == p->header.seq) {
                xTimerStop(xToutTimer, 0);
                acked = 1;  waiting = 0;   // success
            } else if (m.kind == MSG_TIMEOUT) {
                waiting = 0;                // retry or give up
            }
        }
    }
}
if (!acked && run_active) { ulDroppedMax++; }
```

If all $4$ attempts fail, the packet is discarded and the next one is processed. The sender increments `ulTotalTx` (every attempt) and `ulDroppedMax` (packets abandoned after 4 failures).

== Link: Drop and Delay

The link task simulates the channel by rolling a random threshold against $P_d$ for data or $P_a$ for ACKs, applying the transmission delay, then forwarding:

```c
uint16_t threshold = item->isAck ? P_ACK : current_p_drop;

if (ucRolledDrop(threshold)) {
    vPortFree(item->payload);  vPortFree(item);  continue;   // dropped
}

// Apply delay in 10 ms chunks (allows run_active polling)
uint32_t delay_left_ms = ((uint32_t)item->length * 8u * 1000u) / LINK_CAP + PROP_MS;
while (delay_left_ms > 0 && run_active) {
    uint32_t chunk = (delay_left_ms > 10) ? 10 : delay_left_ms;
    vTaskDelay(pdMS_TO_TICKS(chunk));
    delay_left_ms -= chunk;
}

if (item->isAck) {
    Ack *a = (Ack *) item->payload;
    xQueueSend(xSenderInbox, &(InboxMsg){MSG_ACK, a->seq}, pdMS_TO_TICKS(50));
} else {
    xQueueSend(xRxQueue, &item->payload, pdMS_TO_TICKS(50));    // forward to receiver
}
```

The `ucRolledDrop` function uses `rand() % 100` against the threshold percentage, giving uniform random drop decisions.

== Receiver: Deduplication and Run Orchestration

The receiver tracks `highestSeen` and ACKs every packet (new or duplicate). When $N = 2000$ unique packets are received, it records metrics and either transitions to the next $(P_d, T_"out")$ (sweep mode) or prints a single result and exits (single-run mode, controlled by `SINGLE_RUN`):

```c
if (ulPacketsRx == TARGET && run_active) {
    run_active = 0;
    TickType_t elapsed = xTaskGetTickCount() - xStartTick;
    uint32_t ms  = elapsed * portTICK_PERIOD_MS;
    uint32_t thr = ms ? (uint32_t)(((uint64_t)ulTotalBytes * 1000u) / ms) : 0;
    uint32_t avg_tx_x1000 = (ulTotalTx * 1000u) / TARGET;

#if SINGLE_RUN
    trace_printf("Throughput (Bytes/sec) : %lu\n", thr);
    trace_printf("Avg Tx/Pkt : %lu.%03lu\n", avg_tx_x1000/1000, avg_tx_x1000%1000);
    ucDone = 1;
#else
    results[current_run_idx] = (RunResult){ current_p_drop, current_tout,
                                            thr, avg_tx_x1000, ulDroppedMax };
    current_run_idx++;
    if (current_run_idx < 16) {
        vTaskDelay(pdMS_TO_TICKS(150));  vFlushQueues();
        current_p_drop = P_DROP_VALS[current_run_idx / 4];
        current_tout   = TOUT_VALS[current_run_idx % 4];
        run_active = 1;
    } else { PrintFinalResults();  ucDone = 1; }
#endif
}
```

The `vFlushQueues()` helper frees all remaining `Packet*` and `LinkItem*` elements in the four queues between runs to prevent heap leaks.

== Message Sequence

Figure 3 illustrates the protocol for a successful exchange and a retransmission. On the first attempt, the data packet is dropped by the link. The sender's timer expires after $T_"out"$ ms, triggering a retry which succeeds.

#figure(
  image("figures/sequence_chart.png", width: 70%),
  caption: [Figure 3: Message Sequence — Failed Attempt Followed by Retransmission],
)


FreeRTOS enables SysTick itself in `vTaskStartScheduler`, by which time all task lists are properly initialised.

== Parameter Sweep

The simulation runs 16 combinations: $P_d in {1, 2, 4, 8}%$ crossed with $T_"out" in {150, 175, 200, 225}$ ms. For each, 2000 unique packets are collected. Throughput is computed as $Gamma = "ulTotalBytes" times 1000 / ("ticks" times 1)$ bytes/sec. Average transmissions per packet are also recorded. The sweep is fully automated; a single-run mode is available via compile-time flags `P_DROP_SINGLE` and `TOUT_SINGLE` for targeted testing of individual configurations.

= Results and Discussion

== Simulation Parameters

#figure(
  align(center)[#table(
    columns: (30%, 30%, 40%),
    align: (center, center, center),
    [Parameter], [Symbol], [Value],
    table.hline(),
    [Packet length], [$L$], [$[500, 1500]$ bytes (uniform)],
    [ACK / Header length], [$K$ / $H$], [40 / 8 bytes],
    [Link capacity], [$C$], [100 kbit/s],
    [Propagation delay], [$D$], [5 ms],
    [Data drop probability], [$P_d$], [{1, 2, 4, 8}%],
    [ACK drop probability], [$P_a$], [1%],
    [Timeout period], [$T_"out"$], [{150, 175, 200, 225} ms],
    [Generation interval], [$T_"gen"$], [$[100, 200]$ ms (uniform)],
    [Max transmissions / attempt], [], [4 (1 + 3 retries)],
    [Packets per run], [$N$], [2000],
  )],
  kind: table,
  caption: [Table 1: Simulation Parameters],
)

== Throughput Results

#figure(
  align(center)[#table(
    columns: (16%, 14%, 14%, 14%, 14%),
    align: (center, center, center, center, center),
    table.header([$P_d$ \ $T_"out"$], [150 ms], [175 ms], [200 ms], [225 ms]),
    table.hline(),
    [1%], [6751], [6659], [6679], [6647],
    [2%], [6671], [6689], [6695], [6699],
    [4%], [6646], [6643], [6658], [6644],
    [8%], [6641], [6626], [6600], [6630],
  )],
  kind: table,
  caption: [Table 2: Throughput (Bytes/sec) vs. $P_d$ for Different $T_"out"$],
)

#figure(
  align(center)[#table(
    columns: (16%, 14%, 14%, 14%, 14%),
    align: (center, center, center, center, center),
    table.header([$T_"out"$ \ $P_d$], [1%], [2%], [4%], [8%]),
    table.hline(),
    [150 ms], [6751], [6671], [6646], [6641],
    [175 ms], [6659], [6689], [6643], [6626],
    [200 ms], [6679], [6695], [6658], [6600],
    [225 ms], [6647], [6699], [6644], [6630],
  )],
  kind: table,
  caption: [Table 3: Throughput (Bytes/sec) vs. $T_"out"$ for Different $P_d$],
)

#figure(
  image("figures/throughput_vs_pdrop.png", width: 85%),
  caption: [Figure 4: Throughput vs. $P_d$ for Different $T_"out"$],
)

#figure(
  image("figures/throughput_vs_tout.png", width: 85%),
  caption: [Figure 5: Throughput vs. $T_"out"$ for Different $P_d$],
)

== Transmission Statistics

#figure(
  align(center)[#table(
    columns: (6%, 9%, 13%, 16%, 18%),
    align: (center, center, center, center, center),
    table.header([Run], [$P_d$], [$T_"out"$], [Avg Tx/Pkt], [Dropped > 4 Tx]),
    table.hline(),
    [1], [1%], [150 ms], [1.019], [0],
    [2], [1%], [175 ms], [1.022], [0],
    [3], [1%], [200 ms], [1.014], [0],
    [4], [1%], [225 ms], [1.024], [0],
    [5], [2%], [150 ms], [1.030], [0],
    [6], [2%], [175 ms], [1.030], [0],
    [7], [2%], [200 ms], [1.036], [0],
    [8], [2%], [225 ms], [1.034], [0],
    [9], [4%], [150 ms], [1.049], [0],
    [10], [4%], [175 ms], [1.045], [0],
    [11], [4%], [200 ms], [1.048], [0],
    [12], [4%], [225 ms], [1.056], [0],
    [13], [8%], [150 ms], [1.085], [0],
    [14], [8%], [175 ms], [1.095], [0],
    [15], [8%], [200 ms], [1.091], [0],
    [16], [8%], [225 ms], [1.096], [0],
  )],
  kind: table,
  caption: [Table 4: Average Transmissions per Packet and Packets Dropped After 4 Attempts],
)

== Analysis

*Throughput.* All measured throughput values cluster around $6600 - 6750$ bytes/sec regardless of $P_d$ or $T_"out"$. Two factors explain this flat response.

First, the maximum round-trip time for a 1500-byte packet is:

$ t_"RTT"^"max" = ((1500 + 8 + 40) dot 8) / (100,000) + 2 dot 0.005 = 0.1238 + 0.010 = 133.8 thin "ms" $

Since $t_"RTT"^"max" < T_"out"^"min" = 150$ ms, the timer never fires on a successful transmission --- it only serves loss detection. Each successful exchange is gated by RTT, not by $T_"out"$.

Second, even with retransmissions at $P_d = 8%$, the expected send-and-wait cycle time remains below the generator's average inter-arrival period. The success probability per attempt is:

$ p_"succ" = (1 - P_d) dot (1 - P_a) $

The number of attempts $X$ for a single packet follows a geometric distribution truncated at $N = 4$ (1 original + 3 retries):

$
P(X = 1) = p_"succ" \
P(X = 2) = (1 - p_"succ") dot p_"succ" \
P(X = 3) = (1 - p_"succ")^2 dot p_"succ" \
P(X = 4) = (1 - p_"succ")^3 quad "(all remaining probability mass)" \
E[X] = 1 dot P(X=1) + 2 dot P(X=2) + 3 dot P(X=3) + 4 dot P(X=4)
$

Since $(1 - p_"succ")^4 approx 0$ for all our $P_d$ values, the untruncated geometric mean $E[X] = 1 / p_"succ"$ is an excellent approximation:

#figure(
  align(center)[#table(
    columns: (10%, 18%, 22%, 22%),
    align: (center, center, center, center),
    table.header([$P_d$], [$p_"succ"$], [$1 - p_"succ"$], [$E[X] approx 1 / p_"succ"$]),
    table.hline(),
    [1%], [$0.99 dot 0.99 = 0.9801$], [$0.0199$], [1.020],
    [2%], [$0.98 dot 0.99 = 0.9702$], [$0.0298$], [1.031],
    [4%], [$0.96 dot 0.99 = 0.9504$], [$0.0496$], [1.052],
    [8%], [$0.92 dot 0.99 = 0.9108$], [$0.0892$], [1.098],
  )],
  kind: table,
  caption: [Table 5: Success Probability and Expected Attempts per Unique Packet]
)

Each of the $(E[X] - 1)$ failed attempts costs the full $T_"out"$; the final success costs $t_"RTT"^"avg" approx 93.8$ ms. The expected send-and-wait cycle time is:

$ T_"cycle" = t_"RTT"^"avg" + (E[X] - 1) dot T_"out" $

#figure(
  align(center)[#table(
    columns: (12%, 14%, 28%, 28%),
    align: (center, center, center, center),
    table.header([$P_d$], [$E[X] - 1$], [$T_"cycle"$ at $150$ ms], [$T_"cycle"$ at $225$ ms]),
    table.hline(),
    [1%], [0.020], [$93.8 + 3.0 = 96.8$ ms], [$93.8 + 4.6 = 98.4$ ms],
    [2%], [0.031], [$93.8 + 4.6 = 98.4$ ms], [$93.8 + 6.9 = 100.7$ ms],
    [4%], [0.052], [$93.8 + 7.8 = 101.6$ ms], [$93.8 + 11.8 = 105.4$ ms],
    [8%], [0.098], [$93.8 + 14.7 = 108.5$ ms], [$93.8 + 22.0 = 115.8$ ms],
  )],
  kind: table,
  caption: [Table 6: Expected Send-and-Wait Cycle Time]
)

The generator produces packets at $T_"gen" tilde.op cal(U)[100, 200]$ ms with $overline(T)_"gen" = 150$ ms. Since $T_"cycle" < overline(T)_"gen"$ in all cases, the sender finishes processing each packet before the next one is generated. The system is *generator-limited*, not link-limited. The expected throughput is therefore:

$ Gamma approx overline(L) / overline(T)_"gen" = 1000 / 0.150 = 6667 thin "bytes/sec" $

The measured $plus.minus 1 - 2%$ variation around this value arises from the random packet length distribution ($L tilde.op cal(U)[500, 1500]$, CV $approx 0.3%$) and random generation intervals, each contributing variance over the 2000-packet runs.

*Average Transmissions.* Table 7 compares the predicted $E[X]$ (geometric mean $1 / p_"succ"$) against the measured values, averaged across the 4 $T_"out"$ values for each $P_d$:

#figure(
  align(center)[#table(
    columns: (10%, 16%, 22%, 42%),
    align: (center, center, center, center),
    table.header([$P_d$], [$p_"succ"$], [Predicted $E[X]$], [Measured]),
    table.hline(),
    [1%], [0.9801], [1.020], [$(1.019+1.022+1.014+1.024)\/4 = 1.020$],
    [2%], [0.9702], [1.031], [$(1.030+1.030+1.036+1.034)\/4 = 1.033$],
    [4%], [0.9504], [1.052], [$(1.049+1.045+1.048+1.056)\/4 = 1.050$],
    [8%], [0.9108], [1.098], [$(1.085+1.095+1.091+1.096)\/4 = 1.092$],
  )],
  kind: table,
  caption: [Table 7: Predicted vs. Measured Average Transmissions per Packet]
)

The measured values closely track the geometric distribution ($plus.minus 0.01$). The slight under-prediction at higher $P_d$ arises from the 4-attempt truncation: packets that would require more than 4 attempts are instead capped at 4, lowering the empirical mean.

*Permanent Loss.* The probability of all 4 attempts failing is $(1 - p_"succ")^4$. At $P_d = 8%$, this equals $(0.0892)^4 = 6.33 times 10^(-5)$, corresponding to an expected $approx 0.13$ dropped packets over 2000 unique packets. At $P_d = 4%$, the expected count is $approx 0.01$, and at lower $P_d$ the values are vanishingly small. Zero packets permanently lost across all 16 runs is fully consistent with prediction.

*Conclusion.* The throughput is independent of both $P_d$ and $T_"out"$ because the generator (150 ms average inter-arrival) is the system bottleneck --- the sender processes packets faster than they are produced under all tested parameters. The Send-and-Wait protocol's error recovery is highly effective at these loss rates: retransmissions absorb loss transparently and the timeout value merely determines the penalty for a dropped packet without affecting steady-state throughput. To make the link the limiting factor, one would need either a faster generator ($overline(T_"gen") < 100$ ms) or significantly higher $P_d$ values.

= References

#block[
  #set enum(numbering: "1.", start: 1)
  + FreeRTOS Real-Time Kernel, https://www.freetos.org
  + ARM Semihosting Documentation, https://developer.arm.com
  + EECG242 Course Materials, Spring 2026
]
