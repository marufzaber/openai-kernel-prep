# Chapter 19: The networking stack

> **Why it matters:** Networking is one of the subsystems the Linux Kernel role names, and every device design question ("why does the voice stream stutter?", "why does Wi-Fi drain the battery in standby?") runs through it. Expect "walk me through what happens when a packet arrives" and "where can a packet get dropped, and how would you find out?"

## At a glance

**The concepts (any OS)**

- **A socket is a file-like endpoint.** The app reads and writes a byte stream (TCP) or messages (UDP); the OS owns the buffers, the protocol state and the device.
- **Receive path:** NIC copies the frame into RAM by DMA (writes memory itself, without the CPU) into a buffer the driver posted in a **descriptor ring** → interrupt → driver drains the ring → protocol layers → socket queue → app copies it out.
- **Interrupts per packet don't scale.** At high rates the OS masks the interrupt and **polls** the ring with a **budget**, re-arming the interrupt only when the ring is empty. Low latency when idle, no interrupt storm under load.
- **The packet buffer is metadata plus data.** Headers are added and stripped by moving a pointer, never by copying; payload can sit in page fragments.
- **Per-packet cost is the enemy, so batch:** the NIC computes checksums and cuts big sends into wire-size packets; the OS merges received packets of one flow into one big one before the protocol stack.
- **Spread flows across CPUs** by hashing addresses and ports to pick a queue and a CPU. One flow stays on one CPU, so it is never reordered.
- **TCP has two windows:** the receiver's window (flow control: "don't overflow my buffer") and the sender's congestion window (congestion control: "don't overflow the network"). Throughput ≈ min(windows) / round-trip time; buffers must hold bandwidth × RTT.
- **Backpressure** runs from the wire back to the app: full driver ring stops the device queue, a socket with too much queued stops sending, a full send buffer blocks `send()` or returns `EAGAIN`.
- **Packets drop at specific places, each with its own counter:** the NIC ring, the per-CPU input queue, a firewall rule, the socket buffer. Find the counter that moves.
- **Programmable hooks** let you filter or redirect a packet at the driver before any buffer allocation (fastest), at the device queues, or in the firewall.
- **On a device, Wi-Fi power save is a latency trade:** the radio sleeps between beacons and the access point buffers frames meanwhile; while the SoC is suspended, the Wi-Fi chip filters traffic and wakes the host only for packets that matter.

**In Linux**

- The packet buffer is `struct sk_buff`; polling is **NAPI** (budget 64 per poll, 300 packets or ~2 jiffies per softirq round); deferred work runs in the `NET_RX` softirq or `ksoftirqd`.
- Offloads: TSO/GSO on send, GRO on receive. CPU spreading: RSS (hardware), RPS/RFS (software), XPS (transmit).
- Filtering: netfilter hooks with nftables rules; eBPF at XDP (in the driver) and tc (at the device queues). Wi-Fi config goes through nl80211 → cfg80211 (→ mac80211).
- The VMM path: guest virtio-net ↔ vhost-net (a kernel worker) ↔ tap ↔ bridge ↔ NIC.
- Drop triage: `ethtool -S`, `/proc/net/softnet_stat`, `nstat`, `ss -tim`, and the `skb:kfree_skb` tracepoint with a drop reason.

```mermaid
flowchart TB
    subgraph HW["1. Hardware and interrupt"]
        direction LR
        W(["Wire / radio"]) --> N["NIC: hash picks a queue,<br/>DMA frame into a posted buffer"] --> I["Interrupt, then masked"]
    end
    subgraph SI["2. Deferred interrupt work, on the CPU that took the interrupt"]
        direction LR
        P["Poll: drain ring<br/>up to a budget"] --> G["Merge same-flow<br/>packets (GRO)"] --> F["Firewall<br/>hooks"] --> R["IP: this host<br/>or forward?"] --> T["TCP/UDP:<br/>find socket"]
    end
    subgraph AP["3. The app's thread"]
        direction LR
        Q["Socket receive queue"] --> A(["recv() copies to user"])
    end
    HW --> SI --> AP
```

*Figure 19.1: the receive path in three contexts. Everything before the socket queue runs in interrupt or deferred-interrupt context; only the final copy runs in the app's thread.*

## 19.1 Sockets and the layers

### The concept

A **socket** is the OS object behind a network endpoint. The app gets a handle (a file descriptor on Unix, a SOCKET on Windows) and calls `send`/`recv` or plain `read`/`write`; readiness works with `poll`/`epoll` like any file. Behind the handle the OS keeps:

- **Protocol state:** for TCP the connection state machine, sequence numbers, timers and windows.
- **A receive queue and a send queue,** each capped in bytes. These caps are where flow control and backpressure begin.
- **Addresses** and the route/device used.

Layers: the **link layer** (Ethernet or Wi-Fi frames, MAC addresses), the **network layer** (IP: addressing and routing), the **transport layer** (TCP: reliable ordered stream; UDP: unreliable datagrams) and the app. Each layer adds a header on the way out and strips it on the way in.

### In Linux

- A socket fd points at a `struct socket` (the file-facing half) wrapping a `struct sock` (the protocol half: the receive and write queues, buffer limits, and the TCP state in a larger struct that embeds it).
- Families you will meet: `AF_INET`/`AF_INET6`, `AF_UNIX` (local IPC; Chapter 18), `AF_PACKET` (raw frames, what `tcpdump` uses), `AF_NETLINK` (how `ip`, `ss` and `iw` configure the kernel; Chapter 3.7), `AF_XDP` (19.8).
- **From the VMM side:** your VMM's event loop already treats sockets, eventfds and tap fds alike under `epoll` (Chapter 3.6). The kernel side of that wakeup is the socket's wait queue being woken when data lands in its receive queue.

## 19.2 The receive ring: interrupts, then polling

### The concept

A NIC talks to the OS through **descriptor rings** in RAM: arrays of slots, each pointing at a buffer, with a producer index and a consumer index (the same idea as the shared rings in Chapter 3.5 and virtio).

1. The driver **posts** empty buffers: it fills slots and hands them to the NIC.
2. A frame arrives. The NIC DMAs it into the next posted buffer and writes the length and a **done** flag into the slot (Chapter 9.5 covers DMA).
3. The NIC raises an interrupt.
4. The driver walks done slots, hands each frame up, and **refills** the slot with a fresh buffer.

If the driver falls behind and the NIC reaches a slot that isn't refilled, the ring is full: the NIC **drops the frame and counts it in a hardware counter**. Nothing above the driver ever knows.

![Figure 19.2: RX descriptor ring](../figures/fig-19-2-rx-ring.svg)

*Figure 19.2: green slots are full and owned by the driver; blue slots are posted and owned by the NIC. The NIC never overwrites a slot the driver hasn't given back.*

**Interrupts vs polling.** Every interrupt has a fixed cost (entry, exit, disturbed caches); at a million packets a second the CPU would do nothing but take interrupts (**receive livelock**). Pure polling burns a CPU when idle. Every modern OS uses the hybrid:

1. Interrupt arrives → handler **masks** the device's interrupt and schedules a poll (the top half/bottom half split of Chapter 9.3).
2. The poll drains at most **budget** frames, then yields so one busy NIC can't starve everything else.
3. Ring empty with budget left → the poll **completes** and unmasks the interrupt. Ring still busy → stay scheduled and poll again later.

NICs also **coalesce** interrupts in hardware: wait N microseconds or N frames before raising one. Coalescing trades latency for CPU, the same trade as the budget.

```mermaid
stateDiagram-v2
    state "Interrupt armed (idle)" as Armed
    state "Poll scheduled, IRQ masked" as Sched
    state "Polling: clean ≤ budget frames" as Poll
    [*] --> Armed
    Armed --> Sched: frame arrives, IRQ fires,<br/>handler masks IRQ
    Sched --> Poll: deferred work runs
    Poll --> Sched: used the whole budget<br/>(more work)
    Poll --> Armed: ring empty, budget left:<br/>complete, unmask IRQ
```

*Figure 19.3: the interrupt is unmasked only on the way back to idle. Under load the device stays in the polling loop and takes no interrupts at all.*

### In Linux

This mechanism is **NAPI** (the kernel's interrupt-then-poll framework for network devices) ([NAPI](https://docs.kernel.org/networking/napi.html)).

- The interrupt handler calls `napi_schedule()` (mark this device's poll as pending and raise the `NET_RX` softirq, Chapter 2.2).
- The softirq handler calls the driver's poll method with a **budget of 64**. The driver returns how many frames it handled; if it finished early it calls `napi_complete_done()` (stop polling and let the driver unmask its IRQ). If it used the whole budget it must not complete: NAPI polls it again.
- One softirq round stops after **300 packets** (`net.core.netdev_budget`) or **2 jiffies** (`netdev_budget_usecs`, 2 ms at HZ=1000), whichever comes first. Leftover work goes to the per-CPU **`ksoftirqd`** thread (a normal schedulable kernel thread that runs softirqs the interrupt path couldn't finish). Each early stop increments `time_squeeze` in `/proc/net/softnet_stat` ([source](https://github.com/torvalds/linux/blob/master/net/core/hotdata.c)).
- **Threaded NAPI** runs each poll in its own kernel thread (`napi/<dev>-<id>`) that you can pin and prioritise; enable it with the device's `threaded` sysfs file. **Busy polling** (`SO_BUSY_POLL`, or per-epoll settings) lets the app's thread poll the ring itself for the lowest latency at the cost of a spinning CPU.
- `ethtool -g` / `-G` show and set ring sizes; `ethtool -c` / `-C` interrupt coalescing.

The model below, [`code/c/pkt_ring.c`](../code/c/pkt_ring.c), implements Figures 19.2 and 19.3: a ring with ownership flags, an interrupt that masks itself, a budgeted poll that unmasks only when empty, and two separate drop counters. The tests show one interrupt per burst, the "used exactly the budget" case, and that every frame is either delivered or counted.

```c
/* NIC-style receive descriptor ring with NAPI-style budgeted polling.
 * Single-threaded model: nic_rx() plays the hardware, rx_irq() the interrupt
 * handler, rx_poll() the driver's poll method. Every lost frame is counted. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING_SIZE 256u                  /* descriptors; a power of two */
#define RING_MASK (RING_SIZE - 1)
#define BUF_SIZE  64u                   /* bytes per posted receive buffer */

enum { DESC_OWNED_BY_NIC = 1u << 0, DESC_DONE = 1u << 1 };

struct rx_desc {                        /* the slot the NIC reads and writes */
	uint16_t buf;                   /* which posted buffer this slot uses */
	uint16_t len;                   /* written by the NIC */
	uint16_t flags;                 /* OWNED_BY_NIC (empty) or DONE (full) */
};

struct rx_ring {
	struct rx_desc desc[RING_SIZE];
	uint8_t bufs[RING_SIZE][BUF_SIZE];
	unsigned nic_next;              /* next slot the NIC fills */
	unsigned drv_next;              /* next slot the driver cleans */
	bool irq_enabled;               /* may the NIC interrupt the CPU? */
	bool poll_scheduled;            /* a poll is pending ("scheduled") */
	uint64_t irqs, polls, rx_packets;
	uint64_t rx_missed;             /* NIC had no posted buffer: ring full */
	uint64_t rx_dropped;            /* the stack refused it: backlog full */
	uint64_t budget_exhausted;      /* poll stopped with work left */
};

typedef bool (*deliver_fn)(void *ctx, const uint8_t *data, uint16_t len);

static void ring_init(struct rx_ring *r)
{
	memset(r, 0, sizeof(*r));
	for (unsigned i = 0; i < RING_SIZE; i++) {
		r->desc[i].buf = (uint16_t)i;
		r->desc[i].flags = DESC_OWNED_BY_NIC;   /* post every buffer */
	}
	r->irq_enabled = true;
}

/* Interrupt handler ("top half"): mask the interrupt, schedule a poll. */
static void rx_irq(struct rx_ring *r)
{
	r->irqs++;
	r->irq_enabled = false;
	r->poll_scheduled = true;
}

/* Hardware: one frame arrives from the wire. */
static void nic_rx(struct rx_ring *r, const void *frame, uint16_t len)
{
	struct rx_desc *d = &r->desc[r->nic_next & RING_MASK];

	if (!(d->flags & DESC_OWNED_BY_NIC)) {  /* driver hasn't refilled */
		r->rx_missed++;
		return;
	}
	if (len > BUF_SIZE)
		len = BUF_SIZE;
	memcpy(r->bufs[d->buf], frame, len);    /* the DMA write */
	d->len = len;
	d->flags = DESC_DONE;                   /* hand the slot to the driver */
	r->nic_next++;
	if (r->irq_enabled)
		rx_irq(r);
}

/* Driver poll: clean at most 'budget' frames, refill each slot, and unmask
 * the interrupt only when the ring is empty and budget is left over. */
static int rx_poll(struct rx_ring *r, int budget, deliver_fn deliver, void *ctx)
{
	int done = 0;

	r->polls++;
	while (done < budget) {
		struct rx_desc *d = &r->desc[r->drv_next & RING_MASK];

		if (!(d->flags & DESC_DONE))
			break;                          /* nothing more */
		if (deliver(ctx, r->bufs[d->buf], d->len))
			r->rx_packets++;
		else
			r->rx_dropped++;
		d->flags = DESC_OWNED_BY_NIC;           /* refill: repost buffer */
		r->drv_next++;
		done++;
	}
	if (done < budget) {
		r->poll_scheduled = false;              /* "complete" */
		r->irq_enabled = true;
	} else {
		r->budget_exhausted++;                  /* stay scheduled */
	}
	return done;
}

/* ---- test ---- */
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", \
			__LINE__, #c); exit(1); } } while (0)

struct stack {                  /* the protocol stack's input queue */
	uint32_t next_seq;      /* frames must arrive in order */
	unsigned queued, limit;
};

static bool to_stack(void *ctx, const uint8_t *data, uint16_t len)
{
	struct stack *s = ctx;
	uint32_t seq;

	CHECK(len == sizeof(seq));
	memcpy(&seq, data, sizeof(seq));
	CHECK(seq >= s->next_seq);             /* never reordered */
	s->next_seq = seq + 1;
	if (s->queued == s->limit)
		return false;
	s->queued++;
	return true;
}

static uint32_t seq;

static void send_frames(struct rx_ring *r, unsigned n)
{
	for (unsigned i = 0; i < n; i++, seq++)
		nic_rx(r, &seq, sizeof(seq));
}

int main(void)
{
	static struct rx_ring r;
	struct stack s = { .limit = 100000 };

	ring_init(&r);

	/* 10 frames: one interrupt (masked after the first), one poll. */
	send_frames(&r, 10);
	CHECK(r.irqs == 1 && !r.irq_enabled && r.poll_scheduled);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 10);
	CHECK(r.irq_enabled && !r.poll_scheduled);

	/* 100 frames: the first poll uses its whole budget and stays scheduled. */
	send_frames(&r, 100);
	CHECK(r.irqs == 2);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 64 && r.poll_scheduled);
	CHECK(!r.irq_enabled);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 36 && r.irq_enabled);

	/* Exactly 64 frames: a full poll can't tell it is done; one more empty
	 * poll completes it (the NAPI "work == budget" case). */
	send_frames(&r, 64);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 64 && r.poll_scheduled);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 0 && r.irq_enabled);

	/* Nobody polls while 300 frames arrive: the ring holds 256, the NIC
	 * drops 44 and counts them. One interrupt for the whole burst. */
	uint64_t irqs = r.irqs;
	send_frames(&r, 300);
	CHECK(r.rx_missed == 44 && r.irqs == irqs + 1);
	int total = 0, n;
	while ((n = rx_poll(&r, 64, to_stack, &s)) > 0)
		total += n;
	CHECK(total == 256 && r.irq_enabled);

	/* A full stack queue drops after the ring: a different counter. */
	s.limit = s.queued + 5;
	send_frames(&r, 20);
	CHECK(rx_poll(&r, 64, to_stack, &s) == 20);
	CHECK(r.rx_dropped == 15);

	/* Conservation: every frame sent is delivered or counted as a drop. */
	CHECK(r.rx_packets + r.rx_dropped + r.rx_missed == seq);
	CHECK(r.nic_next == r.drv_next);       /* ring empty again */

	printf("pkt_ring: %u frames, %llu irqs, %llu polls, %llu missed, "
	       "%llu dropped, %llu budget-exhausted polls\n", (unsigned)seq,
	       (unsigned long long)r.irqs, (unsigned long long)r.polls,
	       (unsigned long long)r.rx_missed, (unsigned long long)r.rx_dropped,
	       (unsigned long long)r.budget_exhausted);
	return 0;
}
```

On real hardware there is one race the single-threaded model can't show: a frame that lands after the poll's last check but before the unmask. Drivers handle it because the NIC re-raises the interrupt on unmask if work is pending, or the driver re-checks the ring after unmasking.

**Interview angle.** "Why not just raise the interrupt rate limit?" Because the cost is per event, not per byte. Masking plus a budget turns N interrupts into one interrupt and a few polls, and the budget keeps one NIC from starving other softirq work and user threads.

## 19.3 The packet buffer

### The concept

Every OS needs a packet buffer that can move through five layers without copying. The common design:

- **Metadata is separate from data.** A small descriptor holds pointers, lengths, the device, the owning socket, the hash, and offsets of each header.
- **Headroom.** On transmit, the buffer is allocated with free space in front, so each layer *prepends* its header by moving a pointer back. On receive, each layer *strips* its header by moving the pointer forward.
- **Scatter-gather.** Payload can live in page fragments outside the main buffer, so a large send or a merged receive doesn't need one huge contiguous block.
- **Reference counts and clones.** A packet capture or a retransmit queue holds a second descriptor that points at the same data instead of copying it.

### In Linux

The buffer is **`struct sk_buff`** (the kernel's per-packet metadata; usually "skb") ([sk_buff](https://docs.kernel.org/networking/skbuff.html)). Four pointers into one head buffer: `head` (start of allocation), `data` (start of current packet), `tail` (end of data in the head buffer) and `end` (start of the shared info block that holds the page-fragment array and the data refcount).

![Figure 19.4: sk_buff layout](../figures/fig-19-4-sk-buff.svg)

*Figure 19.4: moving `data` is how headers come and go. Payload beyond the head buffer lives in page fragments.*

- `skb_reserve()` makes headroom on an empty buffer; `skb_push()` / `skb_pull()` prepend and strip headers; `skb_put()` extends the data at the tail.
- `skb_clone()` makes a second `sk_buff` sharing the data. Before writing a header, code must check that the data isn't shared.
- Drivers increasingly build the skb *around* a page the NIC already filled (and recycle pages through a **page pool**), so the receive path allocates metadata but copies nothing.

**Interview angle.** "Why is the skb so big and complicated?" Because it is the one object every layer and every offload touches, and avoiding a copy at each layer is worth a large header struct.

## 19.4 Offloads: paying per-packet cost less often

### The concept

The stack's cost is mostly **per packet** (lookups, locks, header parsing), not per byte. So the OS tries to process **fewer, bigger packets**, and lets the NIC do byte-level work.

- **Checksum offload:** the NIC computes and verifies TCP/UDP/IP checksums.
- **Segmentation offload (send):** TCP hands down one 64 KB "super-packet"; the NIC cuts it into MTU-size segments with correct headers. If the NIC can't, the OS does the cut as late as possible (just before the driver), so the layers above still saw one packet.
- **Receive merging:** consecutive packets of the same flow are merged into one large packet before the protocol layers, which then run once instead of 40 times.

### In Linux

The four names to know ([segmentation offloads](https://docs.kernel.org/networking/segmentation-offloads.html)):

| Offload | Direction | Done by | What it does |
|---|---|---|---|
| **TSO** | send | NIC | Splits a large TCP skb into MSS-size segments |
| **GSO** | send | kernel | Software fallback for TSO and other protocols, done late |
| **GRO** | receive | kernel (in NAPI poll) | Merges same-flow packets so the stack sees one big skb |
| **USO** | send | NIC | Splits a large UDP send into separate datagrams |

- `ethtool -k eth0` lists offloads; `-K` toggles them. A packet capture on the host shows the 64 KB super-packets, not wire packets: a classic confusion.
- GRO is designed so the merged packet can be re-segmented by GSO into the same packets, which is what makes forwarding (and VM bridging, 19.11) work.

## 19.5 Spreading work across CPUs

### The concept

One CPU can't keep up with a fast NIC, so work is split by **flow** (source/destination address and port). Hashing keeps each flow on one CPU: no reordering, no shared lock, warm caches.

```mermaid
flowchart LR
    subgraph RSS["RSS: in the NIC"]
        direction LR
        P(["Packets of<br/>many flows"]) --> H["Hash addresses<br/>+ ports"] --> T["Indirection table:<br/>hash bits → queue"]
        T --> Q0["RX queue 0 → IRQ → CPU 0"]
        T --> Q1["RX queue 1 → IRQ → CPU 1"]
        T --> Q2["RX queue 2 → IRQ → CPU 2"]
    end
    subgraph RPS["RPS: in software"]
        direction LR
        S(["Single-queue<br/>NIC"]) --> C0["CPU 0 polls,<br/>hashes each packet"] -->|"enqueue + IPI"| B["CPU 2's<br/>backlog queue"]
    end
```

*Figure 19.5: hardware spreading (RSS) and its software version (RPS) for NICs with one queue. Either way, one flow always lands on one CPU.*

### In Linux

Four mechanisms, one hardware and three software ([scaling](https://docs.kernel.org/networking/scaling.html)):

- **RSS** (receive side scaling): the NIC hashes (often Toeplitz) and indexes an indirection table to pick a queue; each queue has its own MSI-X interrupt pinned to a CPU. `ethtool -x` shows the table, `ethtool -l` the queue count.
- **RPS** (receive packet steering): the same in software, configured in `/sys/class/net/<dev>/queues/rx-N/rps_cpus`. The packet goes onto the target CPU's **backlog** queue (capped by `net.core.netdev_max_backlog`, default 1000); overflow is counted in column 2 of `/proc/net/softnet_stat`.
- **RFS** steers a flow to the CPU where the app thread that reads it last ran; accelerated RFS programs the NIC to do it.
- **XPS** picks a transmit queue per CPU, so the sending CPU doesn't contend on another CPU's queue lock.

On a phone the trade-off differs: spreading a modest Wi-Fi load wakes more cores and costs power, so keeping network work on one small core can be the right answer.

## 19.6 Transmit, queues and backpressure

### The concept

Sending is a chain of queues, each smaller than the one above it, each able to push back:

```mermaid
flowchart TD
    A["App: send()"] --> SB["Socket send buffer<br/>full → send() blocks or EAGAIN"]
    SB --> TCP["TCP: send what cwnd and<br/>the receive window allow"]
    TCP --> IP["IP routing + firewall hooks"]
    IP --> QD["Device queue with a policy<br/>(fair queueing, drop/mark when it grows)"]
    QD --> DR["Driver TX ring<br/>(bytes in flight capped)"]
    DR --> NIC["NIC DMA → wire"]
    NIC -.->|"completion interrupt:<br/>free sent buffers"| DR
    DR -.->|"ring full: stop the queue"| QD
    DR -.->|"freed bytes: this socket<br/>may queue more"| SB
```

*Figure 19.6: solid arrows carry data; dotted arrows carry backpressure. Without the caps, packets pile up in the lowest, dumbest queue.*

**Bufferbloat** is the failure mode: a big FIFO low in the stack (driver ring, modem, router) fills up, and every packet, including your voice call's, waits behind seconds of bulk data. Cures: keep the hardware queue just big enough to avoid idling the link, keep the real queue in software where a smart policy can see it, and drop or mark early when delay grows (active queue management).

### In Linux

- **qdisc** (queueing discipline: the per-device software queue and its scheduling/drop policy). The kernel default is `pfifo_fast`; systemd-based distributions usually set `fq_codel` (fair queueing per flow plus CoDel delay-based dropping), and `fq` suits paced TCP ([net sysctls](https://docs.kernel.org/admin-guide/sysctl/net.html)). `tc -s qdisc` shows drops and backlog.
- **BQL** (byte queue limits: caps the bytes outstanding in the driver's TX ring, tuned automatically from completion rates) ([LWN](https://lwn.net/Articles/469652/)). The driver stops the queue when its ring is full and wakes it from the TX-completion path.
- **TCP small queues:** each socket may have only a limited amount of data in the qdisc and driver (`tcp_limit_output_bytes`); freeing a sent skb lets it send more ([ip-sysctl](https://docs.kernel.org/networking/ip-sysctl.html)).
- Backpressure to the app: a blocking `send()` sleeps; a non-blocking one returns `EAGAIN`, and `epoll` reports `EPOLLOUT` when space frees.

## 19.7 TCP basics an OS engineer must say

### The concept

- **Reliability:** every byte has a sequence number; the receiver acknowledges what arrived in order; the sender retransmits after a timeout or after duplicate/selective ACKs show a hole.
- **Flow control:** the receiver advertises a **receive window** = free space in its socket receive buffer. A slow app shrinks it to zero and the sender stops. This is backpressure across the network.
- **Congestion control:** the sender keeps a **congestion window** (cwnd), its guess of what the path can hold. It grows fast at start (slow start: doubles per round trip), then slowly; it shrinks on loss. **Loss-based** algorithms (Reno, CUBIC) back off on drops; **model-based** BBR estimates bottleneck bandwidth and minimum RTT and paces to them.
- **Throughput ≈ min(cwnd, receive window) / RTT.** To fill a path, buffers must hold the **bandwidth-delay product**: 100 Mbit/s × 50 ms = 625 KB.
- **Small writes:** Nagle's algorithm holds small segments while data is unacknowledged; combined with the peer's delayed ACK it can add tens of ms. Latency-sensitive request/response sets `TCP_NODELAY`.

### In Linux

- Congestion control is pluggable: `net.ipv4.tcp_congestion_control`, or per socket with `setsockopt(TCP_CONGESTION)`. The default is a build-time choice, usually CUBIC.
- Buffers: `net.ipv4.tcp_rmem` / `tcp_wmem` (min, default, max). The receive side **autotunes** up to the max. Setting `SO_RCVBUF` by hand locks the size and turns autotuning off for that socket, a common way to accidentally cap throughput. The kernel doubles the value you pass to cover bookkeeping ([tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html)).
- `ss -tim` shows per-connection cwnd, RTT, retransmits and buffer memory (19.12).

**Interview angle.** "A download is slow on a long-RTT link but fine nearby." Suspect a window limit: is the receive buffer smaller than the BDP (fixed `SO_RCVBUF`, low `tcp_rmem` max)? Is cwnd collapsing because of loss (check retransmits)? Different fixes for each.

## 19.8 Filtering and programmable hooks

### The concept

An OS lets policy code look at packets at fixed **hook points**: as the packet arrives, before routing, when delivered locally, when forwarded, as it leaves. A firewall attaches rules there; **connection tracking** remembers flows so a rule can say "allow replies to connections I started" and NAT can rewrite addresses consistently. The earlier the hook, the cheaper a drop: dropping in the driver costs almost nothing; dropping after the protocol stack wasted all the work.

```mermaid
flowchart TD
    NIC(["NIC RX"]) --> XDP["XDP program in driver,<br/>before any sk_buff"]
    XDP -->|"DROP / TX / REDIRECT"| X(["never enters the stack"])
    XDP -->|PASS| TCI["tc ingress (BPF)"]
    TCI --> PRE["netfilter PREROUTING<br/>(conntrack, DNAT)"]
    PRE --> RT{"Route: for this host?"}
    RT -->|yes| IN["INPUT"] --> SK(["local socket"])
    RT -->|no| FWD["FORWARD"] --> POST["POSTROUTING (SNAT)"]
    APP(["local app send"]) --> OUT["OUTPUT"] --> POST
    POST --> TCE["tc egress (BPF)"] --> TX(["driver TX"])
```

*Figure 19.7: hooks in packet order. XDP sees raw frames before allocation; tc sees skbs at the device; netfilter sees IP packets around the routing decision.*

### In Linux

- **netfilter** (the kernel's hook framework at the five IP points above, plus conntrack and NAT). **nftables** (`nft`) is the current rule language; `iptables` survives mostly as a front end that programs nftables.
- **XDP** (eXpress Data Path: an eBPF program run by the driver on the raw frame) returns `XDP_PASS`, `XDP_DROP`, `XDP_TX` (bounce out the same NIC), `XDP_REDIRECT` (another NIC, another CPU, or an `AF_XDP` socket) or `XDP_ABORTED`. Used for DDoS drops and load balancers. **AF_XDP** hands frames to user space through shared rings ([AF_XDP](https://docs.kernel.org/networking/af_xdp.html)): the same producer/consumer rings as Chapter 3.5, now for packets.
- **tc BPF** runs on the skb at ingress and egress, so it can see metadata and also act on outgoing traffic. Since 6.6 the **tcx** hook attaches tc programs as fd-owned links ([kernelnewbies 6.6](https://kernelnewbies.org/Linux_6.6)).
- **Android** counts per-app traffic and enforces per-UID network policy with eBPF programs instead of the old `xt_qtaguid` module ([AOSP](https://source.android.com/docs/core/data/ebpf-traffic-monitor)).

## 19.9 Network namespaces and virtual links

### The concept

A **network namespace** is a private copy of the whole network view: interfaces, addresses, routing tables, firewall rules, port numbers, socket tables. A process inside sees only that copy (Chapter 8.3). To connect two namespaces you need a virtual cable: a pair of virtual interfaces where a frame sent into one end comes out of the other.

```mermaid
flowchart LR
    subgraph A["netns: container A"]
        A0["eth0 10.0.0.2"]
    end
    subgraph B["netns: container B"]
        B0["eth0 10.0.0.3"]
    end
    subgraph H["host netns"]
        VA["vethA"] --> BR["bridge br0"]
        VB["vethB"] --> BR
        BR --> NAT["nftables NAT"] --> E["physical eth0 / wlan0"]
    end
    A0 <-->|"veth pair"| VA
    B0 <-->|"veth pair"| VB
```

*Figure 19.8: each container gets one end of a veth pair; the host end plugs into a bridge, and NAT takes traffic out the real interface.*

### In Linux

- `ip netns add`, `unshare -n`, or `clone(CLONE_NEWNET)` create one; `ip link add vethA type veth peer name eth0 netns <ns>` makes the cable. Moving an interface between namespaces needs `CAP_NET_ADMIN`.
- This is all container networking is: namespace + veth + bridge + NAT rules. Sandboxed agent workloads (Chapter 8.8) start with "no network" (only loopback) and add a veth only if policy allows.

## 19.10 Wi-Fi and Bluetooth on a device

### The concept

Wi-Fi adds a management layer Ethernet doesn't have: **scan, authenticate, associate**, roam, and negotiate keys (the **MLME**, MAC sublayer management entity, plus a supplicant for WPA keys). Hardware splits this two ways: **SoftMAC** chips leave MLME to the host OS; **FullMAC** chips run it in firmware and the host just configures them ([glossary](https://wireless.docs.kernel.org/en/latest/en/developers/documentation/glossary.html)).

**Power save** is the device-level story:

1. The station tells the access point it is going to doze. The AP **buffers** frames for it.
2. The radio wakes for beacons (typically every 102.4 ms). A beacon's traffic map says "you have frames waiting"; the station wakes fully and fetches them. Broadcast/multicast is delivered after every Nth (DTIM) beacon.
3. Cost: up to a beacon interval (or several) of added latency on the first packet. Wi-Fi 6 **target wake time** lets the station negotiate its own wake schedule instead.

**Wake on packet.** While the SoC is suspended (Chapter 7.4) the Wi-Fi chip stays associated, answers ARP/neighbour discovery and keepalives itself, drops uninteresting packets, and raises a wake interrupt only for packets that match a filter (a push notification's TCP connection, say). Every unnecessary wake is battery; every missed one is a late notification.

**Bluetooth** splits into a **host** (protocols and profiles: L2CAP, audio, LE GATT) and a **controller** (radio and link layer), talking over **HCI** across UART, USB or SDIO. Wi-Fi and Bluetooth often share one combo chip and antenna, so firmware arbitrates airtime (**coexistence**); a Bluetooth audio glitch during a Wi-Fi scan is a classic symptom.

### In Linux

```mermaid
flowchart TD
    U["wpa_supplicant / iw / NetworkManager<br/>(Android: Wi-Fi HALs + wpa_supplicant)"] -->|"nl80211 (netlink)"| C["cfg80211: config API,<br/>regulatory, scan results"]
    C --> M["mac80211: MLME in the host"]
    M --> SD["SoftMAC driver"] --> R1(["radio"])
    C --> FD["FullMAC driver (e.g. brcmfmac)"] --> FW(["firmware: MLME, power save,<br/>packet filters, wake patterns"])
```

*Figure 19.9: every Linux Wi-Fi driver plugs into cfg80211, either through mac80211 (SoftMAC) or directly (FullMAC).*

- **cfg80211** (the configuration API every modern Wi-Fi driver uses) exposes **nl80211** to user space; **mac80211** (shared SoftMAC code) implements MLME for SoftMAC drivers ([cfg80211](https://docs.kernel.org/driver-api/80211/cfg80211.html)). The data path is still a normal net device with NAPI and skbs.
- `iw dev wlan0 set power_save on|off`; `iw phy phy0 wowlan enable magic-packet disconnect` configures WoWLAN wake triggers through nl80211.
- **Android Packet Filter (APF):** a small BPF-like program the framework installs into Wi-Fi firmware to drop or answer packets without waking the application processor, with different programs for screen on and off ([APF](https://source.android.com/docs/core/connect/android-packet-filter)).
- Bluetooth: desktop Linux uses **BlueZ** (HCI, L2CAP and `AF_BLUETOOTH` sockets in the kernel; `bluetoothd` in user space). Android ships its own user-space Bluetooth stack that reaches the controller through a vendor HAL ([AOSP Bluetooth](https://source.android.com/docs/core/connect/bluetooth)).

**Interview angle.** "The phone loses 3%/hour in standby on Wi-Fi." Count wakeups by source (Chapter 7.4), then check which packets cause them: broadcast/multicast chatter not filtered in firmware, short keepalives, or a DTIM setting forcing frequent wakes. Fix in the filter, not by disabling Wi-Fi power save.

## 19.11 The VMM bridge: virtio-net, vhost-net, tap

### The concept

A virtual NIC needs a host-side endpoint that looks like a real interface, so the host's normal bridging, routing and firewall apply. The guest and the host exchange packets through shared rings in guest memory (virtqueues), with a doorbell each way. The design question is **who moves the packets**: a VMM thread (simple, but each packet crosses into user space) or a kernel worker (no user-space hop).

```mermaid
sequenceDiagram
    participant D as Guest virtio-net driver
    participant VQ as Virtqueue (guest RAM)
    participant K as KVM
    participant V as vhost-net worker
    participant T as tap → bridge → NIC
    Note over D,T: Setup, once, by the VMM: memory table, kick/call eventfds, tap fd as backend
    D->>VQ: add TX descriptors
    D->>K: notify write (doorbell)
    K->>V: signal ioeventfd (no exit to the VMM)
    V->>VQ: read descriptors and packet data
    V->>T: hand packet to the tap socket
    V->>VQ: mark buffers used
    V->>K: signal irqfd
    K->>D: inject virtual interrupt
```

*Figure 19.10: a guest transmit with vhost-net. The VMM process appears only in the setup note; receive is the mirror image (tap → worker → used ring → irqfd).*

### In Linux

- **tap** (a virtual Ethernet interface whose "wire" is a file descriptor; opened through `/dev/net/tun` with `IFF_TAP`) ([tun/tap](https://docs.kernel.org/networking/tuntap.html)). Frames the VMM writes to the fd arrive on the host as if received on `tapN`; frames routed to `tapN` become readable on the fd.
- `IFF_VNET_HDR` prefixes each frame with a virtio-net header carrying checksum and GSO metadata, so 64 KB TSO/GRO super-packets cross guest ↔ host unsegmented (19.4). `IFF_MULTI_QUEUE` gives one fd per queue to match multi-queue virtio-net.
- **Without vhost:** a VMM I/O thread wakes on the ioeventfd, pops descriptors, `write()`s to the tap fd, and signals the irqfd for completions.
- **vhost-net** (the in-kernel virtio-net backend): the VMM opens `/dev/vhost-net` and hands it the guest memory map, the virtqueue addresses, the kick ioeventfd and call irqfd, and the tap fd as the backend. A per-device worker thread then runs the data path (Chapter 4.5). In recent kernels that worker is a thread of the VMM process itself (named `vhost-<pid>`) rather than a separate kernel thread.
- Alternatives: macvtap (a tap stacked directly on a physical NIC, no bridge), vhost-user (backend in another user-space process such as a DPDK switch).

**How to talk about this as a VMM engineer.** "I've built the user-space side: virtqueues, ioeventfd kicks, irqfd interrupts. vhost-net moves that loop into a kernel thread that talks to a tap socket, and the tap's vnet header carries offload metadata so the guest's 64 KB sends stay one packet until the physical NIC segments them."

## 19.12 Measuring: where did my packet go?

### The concept

Debug a network problem layer by layer, bottom up, and find the **counter that moves** while the problem happens: the NIC, the per-CPU input queue, the firewall, the protocol, the socket. Counters tell you *where*; a trace with a stack tells you *why*.

### In Linux

| Where it drops | Counter | Typical fix |
|---|---|---|
| NIC ring full | `ethtool -S eth0` (driver-specific: `rx_missed_errors`, `rx_no_buffer_count`, …); `ip -s link` | Bigger ring (`ethtool -G`), more queues, faster poll |
| Softirq out of budget | `/proc/net/softnet_stat` column 3 (`time_squeeze`) | Spread with RSS/RPS, threaded NAPI |
| Per-CPU backlog full | `softnet_stat` column 2 | Raise `netdev_max_backlog`, fix RPS |
| Firewall / policy | `nft list ruleset` counters | Fix the rule |
| Protocol | `nstat -az` (reads `/proc/net/snmp` and `/proc/net/netstat`; e.g. `UdpRcvbufErrors`, `TcpExtListenOverflows`) | Bigger buffer or accept backlog, faster reader |
| Socket buffer | `ss -tim` (`skmem` … `d` = drops) | Read faster, bigger `SO_RCVBUF` |
| Device queue (TX) | `tc -s qdisc` | Pick qdisc, check BQL |

`softnet_stat` has one hex row per CPU: column 1 packets processed, 2 dropped (backlog full), 3 time squeezes ([source](https://github.com/torvalds/linux/blob/master/net/core/net-procfs.c)).

Recipes (root; tracing basics in Chapter 5.4–5.5):

```sh
# Every dropped skb, with the kernel's reason, counted per reason
bpftrace -e 'tracepoint:skb:kfree_skb { @[args->reason] = count(); }'

# ...and the kernel stacks that drop, to see which function did it
perf record -e skb:kfree_skb -a -g -- sleep 10 && perf script | head -50

# Is NAPI hitting its budget? (work == budget means "more to do")
bpftrace -e 'tracepoint:napi:napi_poll { @[str(args->dev_name), args->work == args->budget] = count(); }'

# Per-connection TCP internals: cwnd, rtt, retrans, buffer memory
ss -tim dst 10.0.0.5
```

Drop reasons (an enum passed to `kfree_skb_reason()`) name the cause, e.g. `NO_SOCKET`, `TCP_CSUM`, `NETFILTER_DROP`; the numbers differ between kernel versions, so print names, not values ([LWN](https://lwn.net/Articles/885729/)).

**Interview angle.** "UDP packets go missing under load." Walk the table bottom up: `ethtool -S` (ring), `softnet_stat` (backlog, squeeze), `nstat` `UdpRcvbufErrors` (socket buffer full: the app reads too slowly), then confirm with the `kfree_skb` reasons. State which counter moved before proposing a fix.

## Self-test

1. Walk a received TCP segment from the wire to `recv()`.
   <details><summary>Answer</summary>NIC hashes the flow to a queue and DMAs the frame into a posted buffer → interrupt → handler masks it and schedules a poll → poll (softirq) builds an skb, runs XDP/GRO → tc ingress → netfilter PREROUTING → routing → INPUT → TCP finds the socket, queues the data, wakes the reader → <code>recv()</code> copies it to user memory in the app's thread.</details>
2. Why do NICs not interrupt once per packet at high rates, and what replaces it?
   <details><summary>Answer</summary>Per-interrupt cost would consume the CPU (receive livelock). The handler masks the interrupt and a poll drains the ring with a budget, unmasking only when the ring is empty (NAPI). Hardware coalescing also batches interrupts.</details>
3. In NAPI, what must a poll do if it processed exactly <code>budget</code> packets?
   <details><summary>Answer</summary>Not complete: it returns the budget and stays scheduled, so it is polled again. Only a poll that used less than its budget calls <code>napi_complete_done()</code> and lets the IRQ be unmasked.</details>
4. What do <code>netdev_budget</code> and <code>time_squeeze</code> tell you?
   <details><summary>Answer</summary>One softirq round handles at most 300 packets (or ~2 jiffies). When it stops with work left, <code>time_squeeze</code> (softnet_stat column 3) increments and the rest goes to <code>ksoftirqd</code>. A rising count means the CPU can't keep up with receive.</details>
5. Why does the packet buffer keep headroom, and what moves when a header is added?
   <details><summary>Answer</summary>So each layer can prepend its header without copying the packet. The <code>data</code> pointer moves back (<code>skb_push</code>); on receive it moves forward to strip a header (<code>skb_pull</code>).</details>
6. TSO vs GSO vs GRO?
   <details><summary>Answer</summary>TSO: the NIC segments a large TCP send. GSO: the kernel does the same in software, as late as possible. GRO: on receive, the kernel merges same-flow packets so the stack runs once per batch.</details>
7. Why hash flows to CPUs instead of round-robining packets?
   <details><summary>Answer</summary>One flow on one CPU means no reordering, no cross-CPU lock contention on the socket, and warm caches. RSS does it in the NIC; RPS in software.</details>
8. Flow control vs congestion control?
   <details><summary>Answer</summary>Flow control protects the receiver: it advertises a window of free buffer space. Congestion control protects the network: the sender's cwnd limits data in flight. Throughput ≈ min(cwnd, rwnd) / RTT.</details>
9. A 1 Gbit/s link with 40 ms RTT tops out at ~50 Mbit/s for one connection. First suspect?
   <details><summary>Answer</summary>A window limit. BDP = 1 Gbit/s × 40 ms = 5 MB; a fixed <code>SO_RCVBUF</code> or low <code>tcp_rmem</code> max of ~256 KB gives about 256 KB / 40 ms ≈ 50 Mbit/s. Setting <code>SO_RCVBUF</code> also disables autotuning.</details>
10. What is bufferbloat and which Linux mechanisms fight it?
    <details><summary>Answer</summary>Large dumb FIFOs low in the path add seconds of delay under load. BQL keeps the driver ring small, <code>fq_codel</code> keeps per-flow queues and drops on delay, and TCP small queues limit each socket's data below the socket.</details>
11. Where would you drop a flood of attack packets most cheaply, and why there?
    <details><summary>Answer</summary>At XDP in the driver (or in NIC hardware): before any sk_buff is allocated or any protocol runs, so a drop costs almost nothing. A netfilter drop has already paid for allocation, GRO and IP processing.</details>
12. What is a network namespace and how do two of them talk?
    <details><summary>Answer</summary>A private copy of interfaces, routes, firewall rules and sockets. Connect them with a veth pair (a virtual cable), usually with the host end on a bridge plus NAT.</details>
13. How does a suspended phone still get a push notification over Wi-Fi without waking for every packet?
    <details><summary>Answer</summary>The Wi-Fi chip stays associated in power save, answers ARP/ND and keepalives itself, drops uninteresting packets with a firmware filter (APF on Android, WoWLAN patterns in Linux), and raises a wake interrupt only for matching packets.</details>
14. SoftMAC vs FullMAC, and where does cfg80211 fit?
    <details><summary>Answer</summary>SoftMAC: the host runs the 802.11 management (MLME), via mac80211. FullMAC: the chip's firmware runs it. Both register with cfg80211, which exposes nl80211 to user space.</details>
15. What does vhost-net change compared with a user-space virtio-net backend?
    <details><summary>Answer</summary>The data path moves from a VMM thread into a kernel worker: it takes kicks from the ioeventfd, reads virtqueues directly, talks to the tap socket, and signals the irqfd. No user-space hop per batch; the VMM only does setup.</details>
16. UDP packets are lost under load. Which counters do you read, in which order?
    <details><summary>Answer</summary>Bottom up: <code>ethtool -S</code> (NIC ring), <code>/proc/net/softnet_stat</code> (backlog drops, time squeeze), <code>nstat</code> <code>UdpRcvbufErrors</code> (socket buffer full), then <code>skb:kfree_skb</code> drop reasons for confirmation.</details>
