#set page("a4", margin: 2.5cm)
#set text(size: 11pt, font: "Libertinus Serif")
#set heading(numbering: "1.")

#figure(
  align(center)[#table(
    columns: (12%, 13%, 24%, 51%),
    align: (center, center, center, center),
    table.header(table.cell(align: center)[BN], table.cell(align: center)[Section], table.cell(align: center)[Student ID], table.cell(align: center)[اسم الطالب]),
    table.hline(),
    table.cell(align: center)[#strong[600]], table.cell(align: center)[#strong[5]], table.cell(align: center)[#strong[91241076]], table.cell(align: center)[#strong[منير محمد علي]],
    table.cell(align: center)[], table.cell(align: center)[], table.cell(align: center)[#strong[91240871]], table.cell(align: center)[#strong[يوسف حجاج فوزي]],
  )],
  kind: table
)

#strong[Important Note: Maximum document length is 5 pages.]

= System Design

== Overview

This project implements the *Send-and-Wait* (S&W) network protocol using FreeRTOS on an STM32F407 emulated target. Two nodes communicate over a lossy link: Node 1 (transmitter) generates data packets, and Node 2 (receiver) acknowledges them. The link randomly drops packets with probability \\(P_d\\) and acknowledgements with probability \\(P_a\\). Senders detect loss via a timeout timer \\(T_{out}\\) and retransmit dropped packets up to 4 times.

The system is decomposed into four FreeRTOS tasks, four queues, and one software timer, as shown in Figure 1.

#figure(
  image("ze_report/figures/task_architecture.png", width: 100%),
  caption: [Figure 1: Task Architecture and Queue Connections]
)

== Data Structures

Five key structures model the protocol entities (Figure 2). Each packet carries a 10-byte header containing source, destination, length, and a 32-bit sequence number. The ACK structure is 6 bytes (src, dst, seq). LinkItem wraps either a packet or ACK for queue transport with a flag distinguishing the type. InboxMsg carries either an ACK or a timeout signal back to the sender.

#figure(
  image("ze_report/figures/data_structures.png", width: 80%),
  caption: [Figure 2: Data Structures (Packet, ACK, LinkItem, InboxMsg)]
)

== Task Descriptions

*Generator Task* (priority 2): Produces packets with random length \\(L \\in [500, 1500]\\) bytes (uniform) at random intervals \\([100, 200]\\) ms. Each packet is dynamically allocated and enqueued into xPacketQueue.

*Sender Task* (priority 2): Dequeues a packet, copies it onto the link via xLinkQueue, and starts a one-shot timeout timer \\(T_{out}\\). It then blocks on xSenderInbox waiting for either a matching ACK or a timeout signal. On timeout, it retransmits (up to 4 total attempts). If all 4 fail, the packet is discarded and the next packet is processed.

*Link Task* (priority 2): Simulates the communication channel. For each item dequeued from xLinkQueue, it rolls a random threshold against \\(P_d\\) (data) or \\(P_a = 1\%\\) (ACK). If not dropped, it delays by the transmission delay \\((L \\cdot 8) / C\\) plus propagation delay \\(D = 5\\) ms, then forwards to the receiver (data) or sender inbox (ACK).

*Receiver Task* (priority 2): Deduplicates by tracking the highest seen sequence number. It sends an ACK for every received packet (new or duplicate). When \\(N = 2000\\) unique packets are received, it records the run's throughput, moves to the next \\((P_d, T_{out})\\) combination, flushes queues, and resets state for the next run.

*Timer Callback*: Posts MSG_TIMEOUT to xSenderInbox when the \\(T_{out}\\) timer fires.

== Message Sequence

Figure 3 illustrates the protocol for a successful exchange and a retransmission scenario. On success, the round-trip time is dominated by transmission delay (\\(\\sim 85\\) ms for 1000-byte packet) plus propagation (5 ms each way), totaling roughly 94 ms. Since \\(T_{out}^{min} = 150\\) ms \\(>\\) RTT, the timer only fires when the data packet or its ACK is dropped. Each dropped attempt adds the full \\(T_{out}\\) to the exchange time.

#figure(
  image("ze_report/figures/sequence_chart.png", width: 100%),
  caption: [Figure 3: Message Sequence Chart — Happy Path and Retransmission]
)

== Parameter Sweep

The simulation runs 16 combinations: \\(P_d \\in \\{1\\%, 2\\%, 4\\%, 8\\%\\}\\) crossed with \\(T_{out} \\in \\{150, 175, 200, 225\\}\\) ms. For each combination, 2000 unique packets are received by the receiver (retransmitted duplicates counted only once). Performance metrics — throughput, average transmissions per packet, and count of packets dropped after 4 failed attempts — are stored for final reporting.

#pagebreak()

= Results and Discussion

== Simulation Parameters

#figure(
  align(center)[#table(
    columns: (32%, 32%, 36%),
    align: (center, center, center),
    [Parameter], [Symbol], [Value],
    table.hline(),
    [Packet length], [\\(L\\)], [\\([500, 1500]\\) bytes (uniform)],
    [ACK length], [\\(K\\)], [40 bytes],
    [Header size], [\\(H\\)], [8 bytes],
    [Link capacity], [\\(C\\)], [100 kbit/s],
    [Propagation delay], [\\(D\\)], [5 ms],
    [Drop probability], [\\(P_d\\)], [\\(\\{1, 2, 4, 8\\}\\%\\)],
    [ACK drop probability], [\\(P_a\\)], [1\%],
    [Timeout period], [\\(T_{out}\\)], [\\(\\{150, 175, 200, 225\\}\\) ms],
    [Generation interval], [\\(T_{gen}\\)], [\\([100, 200]\\) ms (uniform)],
    [Max transmissions], [], [4 (1 original + 3 retries)],
    [Packets per run], [\\(N\\)], [2000],
  )],
  kind: table,
  caption: [Table 1: Simulation Parameters]
)

== Throughput Results

Tables 2 and 3 present the measured throughput (bytes/sec) across all 16 runs.

#figure(
  align(center)[#table(
    columns: (16%, 14%, 14%, 14%, 14%),
    align: (center, center, center, center, center),
    table.header([\\(P_d\\) \\ \\(T_{out}\\)], [150 ms], [175 ms], [200 ms], [225 ms]),
    table.hline(),
    [1\%], [6751], [6659], [6679], [6647],
    [2\%], [6671], [6689], [6695], [6699],
    [4\%], [6646], [6643], [6658], [6644],
    [8\%], [6641], [6626], [6600], [6630],
  )],
  kind: table,
  caption: [Table 2: Throughput (Bytes/sec) vs. \\(P_d\\) for Different \\(T_{out}\\)]
)

#figure(
  align(center)[#table(
    columns: (16%, 14%, 14%, 14%, 14%),
    align: (center, center, center, center, center),
    table.header([\\(T_{out}\\) \\ \\(P_d\\)], [1\%], [2\%], [4\%], [8\%]),
    table.hline(),
    [150 ms], [6751], [6671], [6646], [6641],
    [175 ms], [6659], [6689], [6643], [6626],
    [200 ms], [6679], [6695], [6658], [6600],
    [225 ms], [6647], [6699], [6644], [6630],
  )],
  kind: table,
  caption: [Table 3: Throughput (Bytes/sec) vs. \\(T_{out}\\) for Different \\(P_d\\)]
)

== Transmission Statistics

#figure(
  align(center)[#table(
    columns: (7%, 10%, 14%, 18%, 18%),
    align: (center, center, center, center, center),
    table.header([Run], [\\(P_d\\)], [\\(T_{out}\\)], [Avg Tx/Pkt], [Dropped \\(>\\) 4 Tx]),
    table.hline(),
    [1], [1\%], [150 ms], [1.019], [0],
    [2], [1\%], [175 ms], [1.022], [0],
    [3], [1\%], [200 ms], [1.014], [0],
    [4], [1\%], [225 ms], [1.024], [0],
    [5], [2\%], [150 ms], [1.030], [0],
    [6], [2\%], [175 ms], [1.030], [0],
    [7], [2\%], [200 ms], [1.036], [0],
    [8], [2\%], [225 ms], [1.034], [0],
    [9], [4\%], [150 ms], [1.049], [0],
    [10], [4\%], [175 ms], [1.045], [0],
    [11], [4\%], [200 ms], [1.048], [0],
    [12], [4\%], [225 ms], [1.056], [0],
    [13], [8\%], [150 ms], [1.085], [0],
    [14], [8\%], [175 ms], [1.095], [0],
    [15], [8\%], [200 ms], [1.091], [0],
    [16], [8\%], [225 ms], [1.096], [0],
  )],
  kind: table,
  caption: [Table 4: Average Transmissions per Packet and Packets Dropped After 4 Attempts]
)

#pagebreak()

== Analysis

*Throughput.* All measured throughput values cluster tightly around 6600–6750 bytes/sec regardless of \\(P_d\\) or \\(T_{out}\\). The theoretical explanation:

The maximum round-trip time for a 1500-byte packet is:

\[
t_{RTT}^{max} = \\frac{(1500 + 8 + 40) \\cdot 8}{100{,}000} + 2 \\cdot 0.005 = 0.1238 + 0.010 = 133.8\\ \\text{ms}
\]

Since \\(t_{RTT}^{max} = 133.8\\) ms \\(<\\) \\(T_{out}^{min} = 150\\) ms, the timer never fires on a successful transmission — it serves only as a loss-detection mechanism. Even with retransmissions at \\(P_d = 8\\%\\):

\[
E[X] = \\frac{1}{(1 - P_d)(1 - P_a)} \\approx 1.098, \\quad
T_{cycle} = t_{RTT}^{avg} + (E[X] - 1) \\cdot T_{out} = 93.8 + 0.098 \\cdot 150 = 108.5\\ \\text{ms}
\]

The average generator period is \\(\\bar{T}_{gen} = 150\\) ms. Since \\(T_{cycle}^{max} < \\bar{T}_{gen}\\) in all cases, the sender processes packets faster than the generator produces them. The system is *generator-limited*, not link-limited. The expected throughput is therefore:

\[
\\Gamma \\approx \\frac{\\bar{L}}{\\bar{T}_{gen}} = \\frac{1000}{0.150} = 6667\\ \\text{bytes/sec}
\]

The ±1–2\% jitter in measured throughput is due to the random packet length distribution (\\(L \\sim \\mathcal{U}[500, 1500]\\)).

*Average Transmissions.* The measured values in Table 4 closely match the geometric expectation \\(E[X] = 1 / ((1 - P_d)(1 - P_a))\\):

- \\(P_d = 1\\%\\): predicted 1.020, measured 1.014–1.024
- \\(P_d = 2\\%\\): predicted 1.031, measured 1.030–1.036
- \\(P_d = 4\\%\\): predicted 1.052, measured 1.045–1.056
- \\(P_d = 8\\%\\): predicted 1.098, measured 1.085–1.096

The slight under-prediction at higher \\(P_d\\) arises from the 4-attempt truncation: packets that would require \\(>\\)4 attempts are instead capped at 4, lowering the empirical mean.

*Permanent Loss.* The probability of all 4 attempts failing is \\((1 - p_{succ})^4\\). At \\(P_d = 8\\%\\), this equals \\((0.0892)^4 = 6.3 \\times 10^{-5}\\), corresponding to an expected \\(\\approx 0.13\\) dropped packets over 2000 attempts. Zero packets permanently lost across all runs is consistent with prediction.

*Conclusion.* The throughput is independent of both \\(P_d\\) and \\(T_{out}\\) because the generator (150 ms average inter-arrival) is the system bottleneck. To make the link the limiting factor, one would need a faster generator (\\(\\bar{T}_{gen} < 100\\) ms) or significantly higher \\(P_d\\). The Send-and-Wait protocol's error recovery is highly effective at these parameters — retransmissions absorb loss transparently, and the timeout value merely determines the penalty for a lost packet without affecting steady-state throughput.

= References

#block[
#set enum(numbering: "1.", start: 1)
+ FreeRTOS Real-Time Kernel, https://www.freertos.org
+ ARM Semihosting, ARM Developer Documentation, https://developer.arm.com
+ EECG242 Course Materials, Spring 2026
]
