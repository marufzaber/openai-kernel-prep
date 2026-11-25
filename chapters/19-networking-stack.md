# Chapter 19: The networking stack

> **Why it matters:** Networking is one of the subsystems the Linux Kernel role names, and every device design question ("why does the voice stream stutter?", "why does Wi-Fi drain the battery in standby?") runs through it. Expect "walk me through what happens when a packet arrives" and "where can a packet get dropped, and how would you find out?"

## At a glance

Data crosses a network in small chunks called **packets**, each up to about 1,500 bytes. A video call sends and receives thousands of them a second. This chapter follows one packet from the wire, through the operating system, into an app, and back out, and explains every place it can be delayed or lost.

**Arriving.** The network card writes each arriving packet straight into memory, without the CPU's help, into empty buffers the OS handed it in advance. It then interrupts the CPU to say "packets are waiting". Interrupting once per packet would swamp the CPU at high rates, so the OS switches the interrupt off and collects packets in batches until none are left, then switches it back on.

**Climbing the layers.** A packet is a stack of headers (Ethernet, then IP, then TCP) around the data. Each software layer reads its own header and strips it off. The OS avoids copying the packet at each layer by keeping the bytes in one place and moving a pointer. Most of the cost is per packet, not per byte, so the OS and the card cooperate to handle fewer, bigger packets: the card splits big sends into wire-sized pieces, and the OS merges small arrivals of the same connection into one big packet.

**Spreading the load.** One CPU can't keep up with a fast network card, so packets are spread across CPUs. All packets of one connection go to the same CPU, chosen by hashing the connection's addresses, so they're never processed out of order.

**TCP.** TCP is the protocol that turns lost and reordered packets into a reliable byte stream. It limits how much data is in flight for two reasons: so the receiver's buffer doesn't overflow (flow control) and so the network doesn't (congestion control). The speed of one connection is roughly "bytes in flight ÷ round-trip time", which is why long-distance transfers need big buffers.

**Leaving, and backpressure.** Sending is a chain of queues from the app down to the card. When a lower queue is full it pushes back on the one above, all the way up to the app, whose `send()` call waits. Large dumb queues low in the chain cause **bufferbloat**: seconds of delay for everyone.

**Policy hooks, isolation, virtual NICs.** The OS lets programs inspect packets at fixed points (firewalls, load balancers). The earlier the point, the cheaper a drop. Containers get private copies of the whole network setup, connected with virtual cables. A VM's network card is a ring in guest memory that a host kernel thread services.

**On a phone.** Wi-Fi is a radio, and listening costs battery. So the radio sleeps between scheduled wake-ups while the access point holds its packets, and while the phone is asleep the Wi-Fi chip itself filters packets and wakes the phone only for ones that matter.

**Debugging.** Every place a packet can be dropped has its own counter. Find the counter that increases while the problem happens.

### Key terms

- **Packet / frame** — a unit of data sent across a network: headers followed by payload. "Frame" is the link-layer unit (an Ethernet or Wi-Fi frame); "packet" is the general word.
- **Header** — the fields a protocol layer puts in front of the data (addresses, lengths, sequence numbers) so the matching layer on the other side can handle it.
- **NIC** (network interface card) — the hardware that sends and receives frames: an Ethernet controller, or the Wi-Fi chip.
- **DMA** (direct memory access) — a device reading or writing RAM by itself, without the CPU copying the bytes.
- **Descriptor ring** — a circular array in RAM through which the OS hands the NIC empty buffers and the NIC hands back filled ones.
- **Interrupt** — a hardware signal that stops what the CPU is doing and runs a handler, so the device doesn't have to wait to be asked.
- **Polling with a budget** — instead of one interrupt per packet, the OS checks the ring repeatedly and processes at most a fixed number of packets (the budget) per turn.
- **Socket** — the OS object behind one network endpoint, which an app reads and writes through a file descriptor.
- **TCP / UDP** — the two main transport protocols. TCP gives a reliable, ordered byte stream; UDP sends independent messages that may be lost or reordered.
- **Flow** — all the packets of one conversation, identified by source and destination addresses and ports.
- **Offload** — work the NIC does instead of the CPU, such as computing checksums or splitting a large send into wire-sized packets.
- **Round-trip time (RTT)** — how long it takes a packet to reach the other side and its acknowledgement to come back.
- **Window** — the amount of data TCP may send before it must wait for an acknowledgement.
- **Backpressure** — a full queue making the stage above it wait, so data stops being produced faster than it can be sent.
- **Bufferbloat** — long delays caused by a large queue that fills up and makes every packet wait behind it.
- **Hook** — a fixed point in the packet's path where the OS runs policy code: a firewall rule or a small program.
- **Network namespace** — a private copy of the network setup (interfaces, addresses, routes, firewall) for a group of processes.
- **Access point (AP)** — the Wi-Fi base station (the router) that devices connect to.
- **Beacon** — a short frame the access point broadcasts about ten times a second, announcing itself and saying which sleeping devices have data waiting.
- **Drop counter** — a number the OS or NIC increments each time it throws a packet away at a specific place.

## 19.1 Sockets and the layers

### The concept

**Layers.** Networking is split into layers so each can be replaced without touching the others: Wi-Fi can replace Ethernet without changing TCP. Each layer adds a header on the way out and removes it on the way in.

- The **link layer** moves a **frame** across one physical link (an Ethernet cable, a Wi-Fi channel). Its header carries **MAC addresses**: 6-byte hardware addresses that identify network cards on the same local network.
- The **network layer** is **IP**. Its header carries **IP addresses**, which identify hosts anywhere on the internet, and it chooses the next hop toward the destination (**routing**).
- The **transport layer** delivers to a specific program on that host, chosen by a 2-byte **port** number (443 for HTTPS, for example). **TCP** provides a reliable, ordered byte stream: it numbers bytes, resends what's lost and puts things back in order (19.7). **UDP** sends independent messages (**datagrams**) with no resending and no ordering, which is what real-time voice wants, because a late audio packet is useless anyway.

**A packet, byte by byte.** On Ethernet the largest IP packet allowed is 1,500 bytes, the **MTU** (maximum transmission unit). A full-size TCP packet is:

| Part | Bytes | What it says |
| --- | --- | --- |
| Ethernet header | 14 | Destination MAC, source MAC, "IP inside" |
| IPv4 header | 20 | Source and destination IP, length, protocol = TCP |
| TCP header | 20 | Source and destination port, sequence number, acknowledgement, window |
| Payload | 1,460 | The app's data |

So the frame is 14 + 1,500 = 1,514 bytes, and the most app data one packet can carry is 1,500 − 20 − 20 = 1,460 bytes. That number is TCP's **MSS** (maximum segment size; a TCP packet is called a **segment**).

**Socket.** **What it is:** a **socket** is the OS object behind one network endpoint. **Why it exists:** the app shouldn't deal with headers, resends or the device; it wants "send these bytes to that address". So the app gets a **file descriptor** (a small integer naming an open object; a `SOCKET` handle on Windows), calls `send()`/`recv()` or plain `read()`/`write()`, and waits for data with `poll()`/`epoll` like any file. Behind the descriptor the OS keeps:

- **Protocol state.** For TCP, which stage the connection is in, the sequence numbers, the timers for resending and the window sizes (19.7).
- **A receive queue and a send queue,** each capped in bytes. The receive queue holds data that has arrived but that the app hasn't read yet; the send queue holds data the app has written that isn't yet acknowledged. The caps are where flow control and backpressure begin, because a full queue is the signal to slow down.
- **Addresses**, and the route and device the traffic uses.

**One example all the way through: a browser fetches a page.**

1. The browser creates a TCP socket and calls `connect()` to `93.184.216.34`, port 443. The OS sends a **SYN** packet ("let's connect, my bytes start at number X"), the server answers **SYN-ACK** ("OK, mine start at Y, and I got yours"), and the OS answers **ACK**. That's the **three-way handshake**; it takes one round trip before any data can be sent.
2. The browser calls `send()` with a 300-byte request. The OS copies it into the socket's send queue and returns at once; the app doesn't wait for the network.
3. TCP puts a TCP header on the 300 bytes, IP puts an IP header on that, and the link layer adds an Ethernet header with the MAC address of the local router. The OS learns that MAC address with **ARP** (address resolution protocol: a broadcast asking "who has IP address 192.168.1.1?").
4. The NIC sends the frame. The server's reply arrives as a series of frames; each one climbs the layers on our side, losing a header at each step, and its payload is appended to the socket's receive queue.
5. The browser's thread, sleeping in `recv()` or `epoll_wait()`, is woken and copies the data out of the receive queue into its own buffer.

**The journey of one received packet, in brief.** This is the map of the rest of the chapter:

1. The NIC writes the frame into RAM by **DMA**, into one of the empty buffers the OS gave it in advance, listed in a **descriptor ring** (19.2).
2. The NIC raises an **interrupt**. The OS answers by switching that interrupt off and scheduling a **poll**: a loop that takes up to a fixed number of packets (the **budget**) out of the ring (19.2).
3. The poll loop wraps each frame in a packet buffer (19.3) and merges consecutive packets of the same connection into one big packet (19.4).
4. Firewall rules run (19.8), IP decides "for this host, or forward it?", and TCP or UDP finds the socket by the addresses and ports.
5. The payload goes on the socket's receive queue, and the app's thread copies it out.

```mermaid
flowchart TB
    subgraph HW["1. Hardware and interrupt"]
        direction LR
        W(["Wire / radio"]) --> N["NIC: pick a queue,<br/>DMA frame into a posted buffer"] --> I["Interrupt, then<br/>switched off"]
    end
    subgraph SI["2. Deferred interrupt work, on the CPU that took the interrupt"]
        direction LR
        P["Poll: drain ring<br/>up to a budget"] --> G["Merge packets of<br/>one connection"] --> F["Firewall<br/>rules"] --> R["IP: this host<br/>or forward?"] --> T["TCP/UDP:<br/>find socket"]
    end
    subgraph AP["3. The app's thread"]
        direction LR
        Q["Socket receive queue"] --> A(["recv() copies to user"])
    end
    HW --> SI --> AP
```

*Figure 19.1: the receive path in three contexts. Everything before the socket queue runs as interrupt work that isn't charged to any app; only the final copy runs in the app's own thread.*

### In Linux

- A socket fd points at a **`struct socket`**, the half of the socket that faces the file system and system calls. It wraps a **`struct sock`**, the protocol half: it holds the receive and write queues and their byte limits. For TCP, `struct sock` is embedded at the start of a larger structure that adds the TCP state, so code can treat any socket generically and still reach protocol details.
- An **address family** says what kind of network a socket speaks. The ones you'll meet: `AF_INET`/`AF_INET6` (IPv4/IPv6), `AF_UNIX` (local IPC between processes; Chapter 18), `AF_PACKET` (raw frames, which is what `tcpdump` uses to see every packet), `AF_NETLINK` (a socket for talking to the kernel itself, which is how the `ip`, `ss` and `iw` commands read and change network configuration; section 3.7) and `AF_XDP` (19.8).
- **From the VMM side:** your VMM's event loop already treats sockets, eventfds and tap fds alike under `epoll` (section 3.6). The kernel side of that wakeup: each socket has a **wait queue**, a list of threads sleeping until something happens to it. When data lands in the receive queue, the kernel wakes everyone on that list, and that's what makes `epoll_wait()` return.

## 19.2 The receive ring: interrupts, then polling

### The concept

**What a descriptor ring is.** A **descriptor ring** is a circular array in RAM, shared by the driver and the NIC, through which the driver gives the NIC empty buffers and the NIC gives back full ones. Each slot (a **descriptor**) holds the address of a buffer, a length and a few status flags. Two indexes chase each other around it: where the NIC will write next, and where the driver will read next. It's the same idea as the shared rings in section 3.5 and virtio's virtqueues.

**Why it exists.** The NIC can't ask the CPU for memory each time a frame arrives, because frames arrive every microsecond and the CPU may be busy. So the driver hands over a stock of empty buffers in advance, and the NIC fills them by **DMA** (it writes RAM directly; section 9.5) at its own pace. The ring is the agreement about whose turn each buffer is.

**How it works, step by step.**

1. The driver **posts** empty buffers: it fills slots with buffer addresses and marks each slot "owned by the NIC".
2. A frame arrives. The NIC DMAs it into the next posted buffer and writes the length and a **done** flag into the slot, which hands the slot back to the driver.
3. The NIC raises an interrupt.
4. The driver walks the done slots, hands each frame up the stack, and **refills** each slot with a fresh empty buffer, giving it back to the NIC.

If the driver falls behind, the NIC eventually reaches a slot that hasn't been refilled. It has nowhere to put the frame, and it can't wait (the wire doesn't stop), so it **drops the frame and counts it in a hardware counter**. Nothing above the driver ever knows; only that counter does.

![Figure 19.2: RX descriptor ring](../figures/fig-19-2-rx-ring.svg)

*Figure 19.2: green slots are full and owned by the driver; blue slots are posted and owned by the NIC. The NIC never overwrites a slot the driver hasn't given back.*

**Why not one interrupt per packet.** Every interrupt has a fixed cost, no matter how small the packet: the CPU saves what it was doing, jumps into the kernel, runs the handler and returns, and the caches it was using get disturbed. Roughly, that's a microsecond or more. A 10 Gbit/s link carries about 810,000 full-size frames a second (each 1,500-byte packet takes about 1,538 bytes of wire time with framing, so 10,000,000,000 / (1,538 × 8) ≈ 813,000), and small packets arrive many times faster. At a microsecond each, interrupts alone would eat most of a CPU, and the CPU would spend its time taking interrupts and never get to process the packets. That collapse is called **receive livelock**. Pure polling (checking the ring in a loop forever) has the opposite problem: it burns a whole CPU even when nothing arrives, which on a phone is a dead battery.

**The hybrid every modern OS uses.**

1. A frame arrives and the interrupt fires. The handler **masks** (switches off) this device's interrupt and schedules a poll to run soon, outside the handler (the "top half / bottom half" split of section 9.3: do the minimum in the interrupt, defer the rest).
2. The poll takes at most **budget** frames from the ring, then yields, so one busy NIC can't starve other work on that CPU.
3. If the ring ran empty before the budget was used up, the burst is over: the poll **completes** and unmasks the interrupt, so the next frame will interrupt again. If the budget ran out first, there's probably more waiting, so the poll stays scheduled and runs again later, still with the interrupt off.

Under heavy load the device stays in step 3's polling loop and takes no interrupts at all; when idle it costs nothing until the next interrupt. NICs add **interrupt coalescing** in hardware: wait N microseconds or N frames before raising an interrupt. It's the same trade as the budget: fewer interrupts (less CPU) for a little more latency (the first frame waits for its companions).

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

*Figure 19.3: the interrupt (IRQ, "interrupt request") is unmasked only on the way back to idle. Under load the device stays in the polling loop and takes no interrupts at all.*

**What it costs and how you'd notice.** A ring that's too small, or a poll that runs too rarely, drops frames at the NIC: the hardware counter rises. A poll that keeps running out of budget shows up as a "squeeze" counter (below) and as one CPU busy with network work.

### In Linux

This mechanism is **NAPI** ("New API", the kernel's interrupt-then-poll framework that every modern network driver uses) ([NAPI](https://docs.kernel.org/networking/napi.html)).

- The driver's interrupt handler masks its interrupt and calls **`napi_schedule()`**. That marks the device's poll as pending on this CPU and raises the **`NET_RX` softirq**. A **softirq** is the kernel's mechanism for deferred interrupt work: a function that runs soon after the interrupt handler returns, with interrupts enabled, but still before any normal thread gets the CPU (section 2.2). It exists so the interrupt handler itself can be tiny.
- The softirq calls the driver's **poll method** with a **budget of 64**. The driver handles up to 64 frames and returns how many it handled. If it handled fewer than 64, the ring is empty, so it calls **`napi_complete_done()`** (which tells NAPI "I'm done; stop polling me") and then unmasks its interrupt. If it handled exactly 64, it must not complete, because it can't know whether more are waiting; NAPI will poll it again.
- One softirq round, across all devices, stops after **300 packets** (the setting `net.core.netdev_budget`) or **2 jiffies** (`netdev_budget_usecs`), whichever comes first. A **jiffy** is one tick of the kernel's timer interrupt: 1 ms when the kernel is built with `HZ=1000` (1,000 ticks a second), 4 ms at `HZ=250`, so 2 jiffies is 2 ms or 8 ms. The limit exists because softirqs run ahead of every normal thread, so without it a packet flood would starve all applications on that CPU.
- Work left over when the round stops is handed to **`ksoftirqd`**: one kernel thread per CPU that runs leftover softirq work as an ordinary schedulable thread, so the scheduler can share the CPU fairly between it and applications. Each early stop increments `time_squeeze` in `/proc/net/softnet_stat` ([source](https://github.com/torvalds/linux/blob/master/net/core/hotdata.c)), which is how you see that the CPU couldn't keep up.
- **Threaded NAPI** runs each device's poll in its own kernel thread (named `napi/<dev>-<id>`) instead of a softirq. Because it's a normal thread, you can pin it to a CPU and give it a priority. Enable it by writing 1 to the device's `threaded` file in sysfs (`/sys/class/net/<dev>/threaded`; sysfs is the `/sys` file system where the kernel exposes device settings as files).
- **Busy polling** (the socket option `SO_BUSY_POLL`, or per-epoll settings) lets the app's own thread poll the NIC ring while it waits for data. It gives the lowest latency, because no interrupt and no wakeup sit between the frame and the app, at the cost of a CPU spinning.
- `ethtool -g` / `-G` show and set ring sizes; `ethtool -c` / `-C` show and set interrupt coalescing.

The model below, [`code/c/pkt_ring.c`](../code/c/pkt_ring.c), implements Figures 19.2 and 19.3 in plain C: a ring with ownership flags, an interrupt that masks itself, a budgeted poll that unmasks only when empty, and two separate drop counters. Read `nic_rx()` as the hardware, `rx_irq()` as the interrupt handler and `rx_poll()` as the driver's poll method. The tests show one interrupt per burst, the "used exactly the budget" case, and that every frame is either delivered or counted as a drop.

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

On real hardware there's one race the single-threaded model can't show: a frame that lands after the poll's last look at the ring but before the unmask. Its interrupt was masked when it arrived, so nothing would announce it. Drivers handle it because the NIC re-raises the interrupt on unmask if work is pending, or the driver re-checks the ring after unmasking.

**Interview angle.** "Why not just raise the interrupt rate limit?" Because the cost is per interrupt, not per byte. Masking plus a budget turns N interrupts into one interrupt and a few polls, and the budget keeps one NIC from starving other softirq work and user threads.

## 19.3 The packet buffer

### The concept

**What it is.** A packet buffer is the OS's in-memory object for one packet as it moves through the layers: the packet's bytes plus a description of them.

**Why it needs a special design.** A packet passes through five or more layers (driver, IP, TCP, firewall, socket), and each wants to add or remove a header. Copying 1,500 bytes at each layer would cost more than the processing itself. So every OS uses roughly the same design:

- **Metadata is separate from data.** A small descriptor holds pointers and lengths, which device the packet came from, which socket owns it, the flow hash (19.5) and where each header starts. Layers pass the descriptor around; the bytes stay put.
- **Headroom.** On transmit, the buffer is allocated with free space *in front* of the data. Each layer adds its header by moving the "start of packet" pointer back by the header's size and writing the header there. On receive, each layer removes its header by moving the pointer forward. Nothing is copied.
- **Scatter-gather.** The payload can live in separate pages of memory ("fragments") outside the main buffer, and NICs can DMA from or to such a list of pieces. So a 64 KB send or a merged receive (19.4) doesn't need one large contiguous block, which is hard to find in fragmented memory.
- **Reference counts and clones.** A packet capture tool or TCP's retransmit queue (which keeps sent data until it's acknowledged) needs the same packet. Instead of copying, it gets a second descriptor pointing at the same data, and a count of users keeps the data alive until the last one is done.

**One example all the way through: sending a 100-byte UDP message.**

1. The app calls `sendto()` with 100 bytes. The kernel allocates a buffer with room for the data plus headroom for the headers it knows will come: 8 (UDP) + 20 (IP) + 14 (Ethernet) = 42 bytes, rounded up for alignment.
2. It copies the 100 bytes in after the headroom. The "start of data" pointer points at them.
3. UDP moves the pointer back 8 bytes and writes its header there. IP moves it back 20 and writes its header. The link layer moves it back 14 and writes the Ethernet header.
4. The pointer now marks the start of a complete 142-byte frame (14 + 20 + 8 + 100), and the 100 bytes of data were copied exactly once, from the app.

On receive it runs the other way: the NIC wrote 142 bytes, and each layer moves the pointer forward past its header, until the socket queue holds a pointer to the 100 payload bytes.

### In Linux

The buffer is **`struct sk_buff`** (always called an "skb"): the per-packet descriptor that every part of the network stack passes around ([sk_buff](https://docs.kernel.org/networking/skbuff.html)). It's large, a couple of hundred bytes, because every layer and every offload stores something in it. It has four pointers into one data allocation, the "head buffer":

- `head`: the start of the allocation.
- `data`: the start of the packet as the current layer sees it.
- `tail`: the end of the packet's data inside the head buffer.
- `end`: the end of the head buffer, where a small **shared info** block begins. That block holds the list of page fragments and the count of how many skbs share this data.

![Figure 19.4: sk_buff layout](../figures/fig-19-4-sk-buff.svg)

*Figure 19.4: moving `data` is how headers come and go. Payload beyond the head buffer lives in page fragments.*

- **`skb_reserve()`** makes headroom in an empty buffer by moving `data` and `tail` forward. **`skb_push()`** moves `data` back to prepend a header; **`skb_pull()`** moves it forward to strip one. **`skb_put()`** extends the data at the tail end.
- **`skb_clone()`** makes a second skb that shares the same data. Because the data is shared, code must check that nobody else is using it before writing to a header, or it would change the other user's packet too.
- Modern drivers build the skb *around* a page the NIC already filled, instead of copying the frame into a new buffer, and recycle those pages through a **page pool** (a per-device cache of pages ready to be posted again, so pages don't go through the general memory allocator for every packet). The receive path then allocates metadata but copies nothing.

**Interview angle.** "Why is the skb so big and complicated?" Because it is the one object every layer and every offload touches, and avoiding a copy at each layer is worth a large descriptor.

## 19.4 Offloads: paying per-packet cost less often

### The concept

**Why per packet.** Most of the stack's work is done once per packet, whatever its size: look up the route, find the socket, take locks, parse headers, update counters. A 64-byte packet and a 1,500-byte packet cost about the same. The only per-byte work is copying (avoided, 19.3) and **checksums** (a small number computed over the packet's bytes so the receiver can detect corruption). So the OS wants **fewer, bigger packets**, and lets the NIC do the byte-level work.

- **Checksum offload.** The NIC computes the TCP/UDP/IP checksums on send and verifies them on receive, so the CPU never touches each byte for that.
- **Segmentation offload (send).** TCP hands down one "super-packet" of up to 64 KB as if the MTU were huge. The NIC cuts it into MSS-size segments and writes correct headers on each (incrementing sequence numbers, fixing lengths and checksums). If the NIC can't, the OS does the cut in software, but as late as possible (just before the driver), so all the layers above still paid for only one packet.
- **Receive merging.** On receive, consecutive packets of the same flow are merged into one large packet before the protocol layers run.

**One example: the arithmetic.** A 64 KB send is 65,536 / 1,460 ≈ 45 wire packets. Without segmentation offload, TCP, IP and the firewall would each run 45 times; with it, once. On receive, merging 45 arriving packets into one means TCP processes one big segment and sends one acknowledgement decision instead of 45.

**What it costs.** Merging waits briefly for more packets of the flow to arrive, within one poll. Offloads also confuse packet captures (below).

### In Linux

The four names to know ([segmentation offloads](https://docs.kernel.org/networking/segmentation-offloads.html)):

| Offload | Direction | Done by | What it does |
|---|---|---|---|
| **TSO** (TCP segmentation offload) | send | NIC | Splits a large TCP skb into MSS-size segments |
| **GSO** (generic segmentation offload) | send | kernel | Software fallback for TSO, and for other protocols, done just before the driver |
| **GRO** (generic receive offload) | receive | kernel, in the NAPI poll | Merges same-flow packets so the stack sees one big skb |
| **USO** (UDP segmentation offload) | send | NIC | Splits a large UDP send into separate datagrams |

- `ethtool -k eth0` lists offloads; `-K` toggles them. A packet capture on the host (`tcpdump`) sees packets at the stack's level, so it shows the 64 KB super-packets, not what was on the wire. That's a classic confusion when someone sees "65,000-byte packets on a 1,500-byte link".
- GRO is designed so the merged packet can be split again by GSO into exactly the original packets. That matters whenever the host doesn't consume the packet but forwards it: a router, a bridge, or a VM's virtual NIC (19.11). Without it, forwarding would have to turn GRO off and pay per packet again.

## 19.5 Spreading work across CPUs

### The concept

**Why spread.** At hundreds of thousands of packets a second (19.2), one CPU can't do all the per-packet work, so the NIC's traffic must be split across CPUs.

**Why split by flow, not by packet.** Handing out packets round-robin would split one TCP connection across CPUs, which would then finish them in a slightly different order than they arrived. TCP treats out-of-order arrival as a sign of loss (19.7): the receiver sends duplicate acknowledgements, and the sender may resend data and slow down for no reason. Two CPUs would also contend for the same socket's lock, and the socket's data would bounce between their caches. So the split is by **flow**: the NIC computes a hash of each packet's source and destination address and port, and the hash decides the CPU. Every packet of a flow gives the same hash, so one flow always lands on one CPU: no reordering, no shared lock, warm caches.

**How it works in hardware, step by step.**

1. The NIC has several receive queues (rings), each with its own interrupt, and each interrupt is routed to a different CPU.
2. For each arriving packet, the NIC hashes the addresses and ports.
3. A few bits of the hash index a small **indirection table** whose entries say which queue to use. The table lets the OS rebalance (point more entries at a less busy CPU) without changing the hash.
4. The packet goes into that queue, and that queue's interrupt and poll run on its CPU.

A NIC with only one queue can do the same in software: the CPU that polls the ring computes the hash and passes each packet to the chosen CPU's input queue, then pokes that CPU with an **IPI** (inter-processor interrupt: one CPU interrupting another to make it look at new work).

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

Four mechanisms, one in hardware and three in software ([scaling](https://docs.kernel.org/networking/scaling.html)):

- **RSS** (receive side scaling) is the hardware version above. The NIC usually uses the Toeplitz hash. Each queue has its own **MSI-X** interrupt (MSI-X is the PCI feature that lets one device have many separate interrupt vectors, so each queue can interrupt a different CPU), pinned to a CPU. `ethtool -x` shows the indirection table, `ethtool -l` the number of queues.
- **RPS** (receive packet steering) is the software version, configured per receive queue in `/sys/class/net/<dev>/queues/rx-N/rps_cpus`. The packet goes onto the target CPU's **backlog**: a per-CPU input queue capped by `net.core.netdev_max_backlog` (default 1,000 packets). When it's full, the packet is dropped and counted in column 2 of `/proc/net/softnet_stat`.
- **RFS** (receive flow steering) goes one step further: it steers a flow to the CPU where the app thread that reads it last ran, so the packet is processed in the same CPU cache the app will read it from. **Accelerated RFS** programs the NIC to do that steering in hardware.
- **XPS** (transmit packet steering) works on the send side: it maps each CPU to its own transmit queue, so two CPUs sending at once don't fight over one queue's lock.

On a phone the trade-off differs. Spreading a modest Wi-Fi load across cores wakes more cores, and every awake core costs power, so keeping network work on one small, efficient core can be the right answer.

## 19.6 Transmit, queues and backpressure

### The concept

**What it is.** Sending is a chain of queues from the app down to the wire, and each one can tell the one above it "stop, I'm full". That signal is **backpressure**.

**Why it exists.** The app can produce data far faster than the link can send it (memory copies run at gigabytes per second; a Wi-Fi uplink may do a few megabytes per second). Without backpressure, the difference piles up somewhere and either memory runs out or packets are dropped after the work of making them was already done.

```mermaid
flowchart TD
    A["App: send()"] --> SB["Socket send buffer<br/>full → send() blocks or EAGAIN"]
    SB --> TCP["TCP: send only what<br/>its windows allow"]
    TCP --> IP["IP routing + firewall hooks"]
    IP --> QD["Device queue with a policy<br/>(fair queueing, drop/mark when it grows)"]
    QD --> DR["Driver TX ring<br/>(bytes in flight capped)"]
    DR --> NIC["NIC DMA → wire"]
    NIC -.->|"completion interrupt:<br/>free sent buffers"| DR
    DR -.->|"ring full: stop the queue"| QD
    DR -.->|"freed bytes: this socket<br/>may queue more"| SB
```

*Figure 19.6: solid arrows carry data; dotted arrows carry backpressure. Without the caps, packets pile up in the lowest, dumbest queue.*

**How it works, following one example.** An app uploads a large file over a slow Wi-Fi link.

1. The app calls `send()` in a loop. Each call copies data into the socket's send buffer until the buffer's byte limit is reached.
2. TCP takes data from the send buffer only as fast as its windows allow (19.7) and passes packets down.
3. Packets wait in the device's software queue, where a policy decides which packet goes next and which to drop if the queue grows too long.
4. The driver moves packets from that queue into its transmit ring for the NIC. When the ring is full, the driver tells the kernel to **stop** the device queue: nothing more is handed down.
5. The NIC sends a packet and raises a **completion interrupt**. The driver frees the sent packet's buffer and, if it had stopped the queue, wakes it.
6. Freeing the packet also returns its bytes to the socket's budget. When the send buffer has room again, a blocked `send()` returns. If the socket is non-blocking, `send()` had been returning `EAGAIN` ("try again later") instead, and `epoll` now reports the socket writable.

**What goes wrong: bufferbloat.** If a queue low in the chain is big and simple (first-in first-out, no policy), it fills completely, and every packet waits behind it. The arithmetic: a queue of 1,000 full-size packets holds 1,000 × 1,500 bytes = 1.5 MB = 12 Mbit. On a 10 Mbit/s uplink, a packet entering the back of that queue waits 12 / 10 = 1.2 seconds. Your voice call's packet, queued behind a photo backup, arrives 1.2 s late, which for a call is the same as lost. The cures:

- Keep the hardware queue just big enough that the link never sits idle, and no bigger, because nothing can be reordered or dropped smartly once it's in hardware.
- Keep the real queue in software, where a policy can see it and give each flow a fair turn (**fair queueing**), so a voice packet doesn't wait behind a bulk flow.
- Drop or mark packets early when the *delay* in the queue grows (**active queue management**, AQM). TCP senders treat a drop as congestion and slow down (19.7), so the queue drains instead of staying full.

### In Linux

- A **qdisc** (queueing discipline) is the per-device software queue and its policy: which packet to send next and which to drop. The kernel's built-in default is `pfifo_fast` (simple FIFO queues by priority); systemd-based distributions usually set **`fq_codel`** instead ([net sysctls](https://docs.kernel.org/admin-guide/sysctl/net.html)). `fq_codel` keeps a separate queue per flow (1,024 by default) and applies **CoDel** to each: if packets have been waiting longer than a target of 5 ms for at least 100 ms, it starts dropping ([tc-fq_codel(8)](https://man7.org/linux/man-pages/man8/tc-fq_codel.8.html)). The `fq` qdisc suits servers doing paced TCP (sending packets evenly spaced in time rather than in bursts). `tc -s qdisc` shows each qdisc's drops and backlog.
- **BQL** (byte queue limits) caps how many bytes may sit in the driver's transmit ring at once, and tunes that cap automatically from how fast completions come back. It keeps the ring just big enough to keep the link busy, which pushes the real queue up into the qdisc where `fq_codel` can manage it ([LWN](https://lwn.net/Articles/469652/)). The driver stops the queue when its ring is full and wakes it from the transmit-completion path.
- **TCP small queues** limit how much data one TCP socket may have sitting in the qdisc and driver at once (`tcp_limit_output_bytes`). When a sent skb is freed, the socket may send more ([ip-sysctl](https://docs.kernel.org/networking/ip-sysctl.html)). Without it, one bulk flow could fill the qdisc by itself.
- Backpressure reaches the app as described: a blocking `send()` sleeps, a non-blocking one returns `EAGAIN`, and `epoll` reports `EPOLLOUT` when space frees.

## 19.7 TCP basics an OS engineer must say

### The concept

**What TCP is.** TCP turns an unreliable network, where packets can be lost, duplicated or reordered, into a reliable, ordered byte stream between two sockets.

**Reliability, step by step.**

1. Every byte has a **sequence number**. A segment's header says "these are bytes 1,000 to 2,459".
2. The receiver replies with an **acknowledgement (ACK)**: "I have everything up to byte N; send N next". The ACK is **cumulative**: it names the first missing byte, not each segment.
3. If a segment is lost, later segments still arrive, and each one makes the receiver repeat the same ACK ("still waiting for byte N"). After three of these **duplicate ACKs**, the sender concludes the segment was lost and resends it at once. Modern TCP also uses **selective ACKs** (SACK), which list exactly which later ranges arrived, so the sender resends only the hole.
4. If no ACK comes at all, a **retransmission timer** (sized from the measured round-trip time) fires and the sender resends.

**Round-trip time (RTT)** is the time from sending a segment to getting its ACK back: under a millisecond on a LAN, 50 to 150 ms across a continent.

**Flow control: "don't overflow the receiver".** The receiver puts a **receive window** in every ACK: the free space left in its socket receive buffer. The sender may never have more unacknowledged data in flight than that. If the app on the receiving side stops reading, its buffer fills, the advertised window shrinks to zero, and the sender stops. That's backpressure across the network.

**Congestion control: "don't overflow the network".** Somewhere along the path is a slowest link (the **bottleneck**) with a queue. If every sender sent as fast as it could, that queue would overflow and most packets would be lost. Nobody tells the sender how fast the bottleneck is, so the sender keeps a **congestion window** (**cwnd**): its own estimate of how much data the path can hold.

1. **Slow start.** A new connection starts with a small cwnd, typically 10 segments (about 14 KB) on Linux ([RFC 6928](https://www.rfc-editor.org/rfc/rfc6928)), and grows it by one segment for every segment acknowledged. Every segment sent in one round trip is acknowledged in the next, so cwnd **doubles every round trip**: 10, 20, 40, 80 segments. Exponential growth finds the right size quickly.
2. **Congestion avoidance.** Once cwnd passes a threshold (or after the first loss), growth becomes slow and steady.
3. **On loss**, the sender takes it as a sign the bottleneck queue overflowed and cuts cwnd (Reno halves it). **Loss-based** algorithms such as Reno and **CUBIC** (the usual Linux default, which grows cwnd along a cubic curve to recover quickly on fast links) work this way. **BBR** is **model-based**: it measures the path's bottleneck bandwidth and minimum RTT and paces its sending to match, instead of waiting for loss, so it doesn't need to fill the queue to find the limit.

**The throughput formula, and why.** The sender may have at most `min(cwnd, receive window)` bytes unacknowledged. The ACKs that free that window come back one RTT later. So per round trip it can send at most one window:

**throughput ≈ min(cwnd, receive window) / RTT.**

To keep a path busy, the window, and so both sides' buffers, must hold a full round trip's worth of data: the **bandwidth-delay product (BDP)**. Example: 100 Mbit/s × 50 ms = 5 Mbit = 625 KB. With only 256 KB of window on that path, the best you can do is 256 KB / 50 ms ≈ 5.1 MB/s ≈ 41 Mbit/s, however fast the link is.

```mermaid
sequenceDiagram
    participant C as Client
    participant S as Server
    C->>S: SYN (my bytes start at x)
    S->>C: SYN-ACK (mine start at y, got yours)
    C->>S: ACK
    Note over C,S: One round trip spent before any data
    C->>S: request, bytes 1-300
    S->>C: data bytes 1-1460
    S->>C: data bytes 1461-2920
    C->>S: ACK 2921, window 64 KB
    Note over C,S: The ACK frees the window, so the server may send more
```

*Figure 19.7: a TCP connection in one picture. Every ACK both confirms delivery and says how much more the receiver can take.*

**Small writes: Nagle and delayed ACK.** Sending a 40-byte header for every 1-byte write would waste the link, so **Nagle's algorithm** holds back small segments while earlier data is still unacknowledged, and sends them together once the ACK arrives. Separately, the receiver **delays ACKs** briefly, hoping to combine the ACK with a reply. Together they can deadlock briefly: the sender waits for an ACK, the receiver waits for more data before acknowledging, and a request/response exchange stalls for tens of milliseconds. Latency-sensitive request/response code sets **`TCP_NODELAY`** to turn Nagle off.

### In Linux

- Congestion control is pluggable: one algorithm system-wide with the setting `net.ipv4.tcp_congestion_control`, or per socket with `setsockopt(TCP_CONGESTION)`. The default is chosen when the kernel is built, usually CUBIC.
- Buffers: `net.ipv4.tcp_rmem` and `tcp_wmem` each hold three numbers (minimum, default, maximum) for receive and send buffers. The receive side **autotunes**: the kernel grows a connection's buffer up to the maximum as it measures the connection's BDP. Setting `SO_RCVBUF` by hand locks the size and turns autotuning off for that socket, which is a common way to accidentally cap throughput. The kernel also doubles the value you pass, to leave room for its own bookkeeping ([tcp(7)](https://man7.org/linux/man-pages/man7/tcp.7.html)).
- `ss -tim` (the socket statistics tool) shows per-connection cwnd, RTT, retransmits and buffer memory (19.12).

**Interview angle.** "A download is slow on a long-RTT link but fine nearby." The RTT is in the denominator of the formula, so suspect a window limit. Is the receive buffer smaller than the BDP (fixed `SO_RCVBUF`, low `tcp_rmem` maximum)? Then the fix is the buffer. Or is cwnd collapsing because of loss (check retransmits in `ss -tim`)? Then the fix is on the path, or a different congestion algorithm.

## 19.8 Filtering and programmable hooks

### The concept

**What a hook is.** A **hook** is a fixed point in the packet's path where the OS lets policy code look at each packet and decide: let it through, drop it, change it or send it elsewhere. The usual points: as the packet arrives, before the routing decision, when it's delivered to this host, when it's forwarded to another, and as it leaves.

**Why hooks exist.** Firewalls, address translation, traffic accounting and load balancers all need to see packets, and none of them should require changing the stack's code. So the stack calls out to whatever is attached at each point.

Two ideas a firewall needs:

- **Connection tracking** keeps a table entry for each flow the host has seen. Without it, a rule could only look at one packet at a time and couldn't say "allow replies to connections I started" (a reply looks like any incoming packet unless you remember the request).
- **NAT** (network address translation) rewrites addresses in packets. Many devices share one public IPv4 address, so a home router or a container host rewrites the private source address on the way out and must rewrite the replies back on the way in. Connection tracking is what lets it remember which reply belongs to which inside device.

**Why "earlier is cheaper".** A packet dropped in the driver has cost almost nothing. A packet dropped after the protocol stack has already paid for a packet buffer, merging, IP processing and a firewall lookup. Under a flood of attack traffic, that difference decides whether the machine survives.

### In Linux

- **netfilter** is the kernel's hook framework at the five IP points: `PREROUTING` (just arrived, before routing), `INPUT` (for this host), `FORWARD` (passing through to another host), `OUTPUT` (sent by a local app) and `POSTROUTING` (about to leave). It also provides connection tracking (**conntrack**) and NAT. DNAT rewrites the destination (for example to send port 80 to a container) and must happen before routing, because the new destination changes the route; SNAT rewrites the source and happens last, after routing. **nftables** (the `nft` command) is the current language for writing rules; `iptables` survives mostly as a front end that programs nftables underneath.
- **eBPF** is a way to load small programs into the kernel at run time. A **verifier** checks each program before loading, proving it can't crash the kernel, read memory it shouldn't, or loop forever; the kernel then compiles it to machine code (Chapter 5). That's what makes programmable hooks safe enough to use in production.
- **XDP** (eXpress Data Path) runs an eBPF program inside the driver's poll loop, on the raw frame in the ring buffer, before any skb exists. The program returns a verdict: `XDP_PASS` (continue into the normal stack), `XDP_DROP`, `XDP_TX` (send it back out the same NIC), `XDP_REDIRECT` (to another NIC, another CPU, or an `AF_XDP` socket) or `XDP_ABORTED` (an error). It's used for dropping attack floods and for load balancers. **AF_XDP** is a socket type that hands raw frames to a user-space program through shared rings ([AF_XDP](https://docs.kernel.org/networking/af_xdp.html)), the same producer/consumer rings as section 3.5, now for packets.
- **tc BPF** attaches eBPF programs at the device's traffic-control layer (`tc`), on ingress and egress. It runs later than XDP and costs an skb, but it can read skb metadata and, unlike XDP, it also sees outgoing traffic. Since Linux 6.6 the **tcx** hook attaches tc programs as links owned by a file descriptor, so a program is removed automatically when the process that attached it closes the fd or exits, unless it was deliberately pinned to stay ([kernelnewbies 6.6](https://kernelnewbies.org/Linux_6.6)).

All of these hooks in the order a packet meets them:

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

*Figure 19.8: Linux's hooks in packet order. XDP sees raw frames before any allocation; tc sees skbs at the device; netfilter sees IP packets around the routing decision.*

- **Android** counts each app's traffic and enforces per-app network rules (by the app's user ID) with eBPF programs, replacing the older `xt_qtaguid` module ([AOSP](https://source.android.com/docs/core/data/ebpf-traffic-monitor)).

## 19.9 Network namespaces and virtual links

### The concept

**What it is.** A **network namespace** is a private copy of the whole network view: interfaces, addresses, routing tables, firewall rules, port numbers and socket tables. A process inside one sees only that copy (section 8.3).

**Why it exists.** Containers and sandboxes need their own network: two containers should both be able to listen on port 80, and a sandboxed program shouldn't see or touch the host's interfaces. Copying the network view per group of processes gives that without a VM.

**How two namespaces talk.** A fresh namespace has only a loopback interface, so it can't reach anything. To connect it you need a virtual cable: a pair of virtual interfaces where a frame sent into one end comes out of the other (Linux calls it a **veth pair**, for "virtual Ethernet"). Put one end in the container and the other in the host, then plug the host end into a **bridge**: a software Ethernet switch that learns which MAC address sits behind which port and forwards frames accordingly. Finally, NAT rules on the host let the containers' private addresses reach the outside through the host's real interface.

**One example.** Container A (`10.0.0.2`) fetches a web page.

1. A's packet leaves through its `eth0`, which is one end of a virtual pair, and comes out of the other end, `vethA`, in the host namespace.
2. `vethA` is a port on bridge `br0`; the bridge sees the destination MAC is the host's own bridge address, so the packet goes up to the host's IP layer.
3. The host routes it to the real interface, and on the way out NAT replaces source `10.0.0.2` with the host's own address and records the mapping in connection tracking.
4. The reply comes back to the host's address; connection tracking finds the mapping, NAT rewrites the destination back to `10.0.0.2`, and the bridge delivers it down `vethA` into the container.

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

*Figure 19.9: each container gets one end of a veth pair; the host end plugs into a bridge, and NAT takes traffic out the real interface.*

### In Linux

- `ip netns add`, `unshare -n`, or `clone(CLONE_NEWNET)` create a namespace. The virtual cable is a **veth pair** ("virtual Ethernet"): `ip link add vethA type veth peer name eth0 netns <ns>` creates both ends and puts one in the namespace. Moving an interface between namespaces needs the `CAP_NET_ADMIN` privilege, because it changes the network setup of another namespace.
- This is all container networking is: namespace + veth + bridge + NAT rules. Sandboxed agent workloads (section 8.8) start with "no network" (only loopback) and get a veth only if policy allows.

## 19.10 Wi-Fi and Bluetooth on a device

### The concept

**What Wi-Fi adds over Ethernet.** On Ethernet, plugging in the cable is the whole connection. Wi-Fi has to do in software what a cable does physically, through a set of management steps:

1. **Scan:** listen on each channel for **beacons**, short frames that access points broadcast about ten times a second, each naming its network (the SSID) and capabilities.
2. **Authenticate and associate:** ask the chosen access point to accept this device as a member (a **station**).
3. **Exchange keys:** a WPA2/WPA3 handshake derives the encryption keys for this session. The program that runs it on the device is the **supplicant**.
4. **Roam:** as signal fades, find a better access point of the same network and move to it.

The 802.11 standard calls the part of the stack that handles these steps the **MLME** (MAC sublayer management entity). Hardware splits it two ways: **SoftMAC** chips leave the MLME to the host OS, so the host does most of the protocol work; **FullMAC** chips run it in their own firmware, and the host just configures them ([glossary](https://wireless.docs.kernel.org/en/latest/en/developers/documentation/glossary.html)). FullMAC is common in phones because firmware can keep the connection running while the main processor sleeps.

**Power save: why and how.** A Wi-Fi receiver uses a lot of power just listening, even when no data comes. So the radio sleeps most of the time and wakes on a schedule.

1. The station tells the access point "I'm going to doze". From then on the AP **buffers** frames for it instead of sending them.
2. The AP sends a beacon every **beacon interval**, typically 100 time units of 1,024 µs each = 102.4 ms. Each beacon carries a **TIM** (traffic indication map): a bitmap of which dozing stations have frames waiting.
3. The station's radio wakes just in time for beacons, reads the TIM, and goes back to sleep if its bit is clear. If its bit is set, it stays awake and fetches the waiting frames.
4. Broadcast and multicast frames, meant for everyone, are held until every Nth beacon, the **DTIM** (delivery TIM), so stations can sleep through the others. With a DTIM period of 3, a station wakes about every 3 × 102.4 ≈ 307 ms.

**What it costs:** a frame that arrives just after the station dozed off waits until the next beacon (up to ~100 ms) or, if it's broadcast, the next DTIM beacon. Wi-Fi 6 adds **target wake time** (TWT): the station negotiates its own wake schedule with the AP, so it can sleep longer when it has little traffic.

```mermaid
sequenceDiagram
    participant AP as Access point
    participant R as Phone's Wi-Fi radio
    R->>AP: going to doze
    Note over R: radio asleep
    AP->>AP: frame for the phone arrives, buffer it
    AP->>R: beacon, TIM bit set for the phone
    R->>AP: wake, ask for buffered frames
    AP->>R: buffered frame
    Note over R: back to sleep until the next beacon it must hear
```

*Figure 19.10: Wi-Fi power save. The access point holds frames while the radio sleeps, and the beacon tells the radio whether waking fully is worth it.*

**Wake on packet.** While the whole phone is suspended (section 7.4), the main processor is off, but the Wi-Fi chip stays associated with the AP. To avoid waking the phone for every packet, the chip:

- answers **ARP** and IPv6 **neighbour discovery** requests itself (these are "who has this IP address?" broadcasts that arrive constantly on busy networks),
- sends the periodic keepalives that keep connections and NAT entries alive,
- drops uninteresting packets,
- and raises a wake interrupt only for packets that match a filter, such as a packet on the push-notification connection.

Every unnecessary wake costs battery, because waking means resuming the whole system and suspending it again; every missed one is a late notification.

**Bluetooth** splits into a **host** (the protocols and profiles: L2CAP, the basic channel layer; audio profiles; GATT, the attribute protocol most low-energy devices use) and a **controller** (the radio and the link layer). They talk through **HCI** (host controller interface), a standard command/event protocol over UART, USB or SDIO. Wi-Fi and Bluetooth often share one combo chip and antenna, so the firmware has to take turns giving each one airtime (**coexistence**). A Bluetooth audio glitch during a Wi-Fi scan is the classic symptom: the scan took the antenna.

### In Linux

```mermaid
flowchart TD
    U["wpa_supplicant / iw / NetworkManager<br/>(Android: Wi-Fi HALs + wpa_supplicant)"] -->|"nl80211 (netlink)"| C["cfg80211: config API,<br/>regulatory, scan results"]
    C --> M["mac80211: MLME in the host"]
    M --> SD["SoftMAC driver"] --> R1(["radio"])
    C --> FD["FullMAC driver (e.g. brcmfmac)"] --> FW(["firmware: MLME, power save,<br/>packet filters, wake patterns"])
```

*Figure 19.11: every Linux Wi-Fi driver plugs into cfg80211, either through mac80211 (SoftMAC) or directly (FullMAC).*

- **cfg80211** is the kernel's configuration layer for Wi-Fi: every modern Wi-Fi driver registers with it, and it handles common work such as regulatory rules (which channels and power levels are legal in this country) and scan results. It exposes **nl80211**, a netlink interface, to user space; that's what `wpa_supplicant` (the supplicant), `iw` and NetworkManager use. **mac80211** is shared kernel code that implements the MLME for SoftMAC drivers, so each SoftMAC driver doesn't have to ([cfg80211](https://docs.kernel.org/driver-api/80211/cfg80211.html)). Either way, the data path is still a normal network device with NAPI and skbs.
- `iw dev wlan0 set power_save on|off` toggles power save. `iw phy phy0 wowlan enable magic-packet disconnect` configures **WoWLAN** (wake on wireless LAN) triggers: here, wake on a special "magic packet" or on losing the connection.
- **Android Packet Filter (APF)** is a small BPF-like program the Android framework installs into the Wi-Fi firmware, so the firmware can drop or answer packets without waking the main processor. It installs different programs for screen on and screen off ([APF](https://source.android.com/docs/core/connect/android-packet-filter)).
- Bluetooth: desktop Linux uses **BlueZ**, with HCI, L2CAP and `AF_BLUETOOTH` sockets in the kernel and the `bluetoothd` daemon in user space. Android ships its own user-space Bluetooth stack that reaches the controller through a vendor HAL (hardware abstraction layer, Android's interface between the OS and vendor-specific code) ([AOSP Bluetooth](https://source.android.com/docs/core/connect/bluetooth)).

**Interview angle.** "The phone loses 3% battery per hour in standby on Wi-Fi." Count wakeups by source (section 7.4), then check which packets cause them: broadcast/multicast chatter not filtered in firmware, keepalives sent too often, or a DTIM setting forcing frequent wakes. Fix it in the filter, not by disabling Wi-Fi power save, because turning power save off keeps the radio listening all the time, which costs more.

## 19.11 The VMM bridge: virtio-net, vhost-net, tap

### The concept

**What it is.** A VM's network card is a **virtio-net** device: shared rings in guest memory (virtqueues) where the guest driver posts packets to send and buffers to receive into, with a doorbell each way. You know this side well.

**Why the host side matters.** The host needs an endpoint that looks like a real network interface, so that the host's normal bridging, routing and firewall apply to the VM's traffic like any other. The design question is **who moves the packets** between the virtqueue and that endpoint:

- a **VMM thread**: simple, but every batch of packets crosses into a user-space process and back out, each crossing a system call and often a context switch;
- or a **kernel worker**: no trip through user space, because the kernel can read guest memory and hand packets to the host interface directly.

**One example: a guest sends a packet with a kernel worker** (Figure 19.12).

1. Setup, once: the VMM gives the kernel the guest memory layout, the virtqueue addresses, the two eventfds (the doorbells) and the host interface to use.
2. The guest driver writes the packet's descriptor into the transmit virtqueue and writes the device's notify register.
3. KVM catches that write and signals the "kick" eventfd (ioeventfd), without exiting to the VMM.
4. The kernel worker wakes, reads the descriptor and packet straight from guest memory, and hands the packet to the host interface.
5. It marks the descriptor used and signals the "call" eventfd (irqfd), which makes KVM inject a virtual interrupt into the guest.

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

*Figure 19.12: a guest transmit with vhost-net. The VMM process appears only in the setup note; receive is the mirror image (tap → worker → used ring → irqfd).*

### In Linux

- **tap** is a virtual Ethernet interface whose "wire" is a file descriptor, opened through `/dev/net/tun` with the `IFF_TAP` flag ([tun/tap](https://docs.kernel.org/networking/tuntap.html)). Frames the VMM writes to the fd appear on the host as if they had been received on interface `tapN`; frames the host sends to `tapN` become readable on the fd. Plug `tapN` into a bridge and the VM is on the network like a container.
- **`IFF_VNET_HDR`** makes the tap fd prefix each frame with a small virtio-net header carrying checksum and segmentation information. That's what lets a 64 KB TSO/GRO super-packet (19.4) cross between guest and host as one unit, segmented only at the physical NIC, instead of being cut into 45 wire packets at the VM boundary. **`IFF_MULTI_QUEUE`** gives one fd per queue, to match a multi-queue virtio-net device so each vCPU's traffic has its own path.
- **Without vhost:** a VMM I/O thread waits on the kick eventfd, pops descriptors, `write()`s each frame to the tap fd, and signals the irqfd for completions.
- **vhost-net** is the in-kernel virtio-net backend. The VMM opens `/dev/vhost-net` and, with ioctls, hands it the guest memory map, the virtqueue addresses, the kick and call eventfds, and the tap fd as the backend. A per-device worker then runs the data path (section 4.5). In recent kernels that worker is a thread of the VMM process itself (named `vhost-<pid>`) rather than a separate kernel thread.
- Alternatives: **macvtap**, a tap stacked directly on a physical NIC with its own MAC address, so no bridge is needed; and **vhost-user**, where the backend is another user-space process, such as a software switch built on DPDK (a library for processing packets in user space by polling the NIC directly), connected over a Unix socket.

**How to talk about this as a VMM engineer.** "I've built the user-space side: virtqueues, ioeventfd kicks, irqfd interrupts. vhost-net moves that loop into a kernel worker that talks to a tap socket, and the tap's vnet header carries offload metadata so the guest's 64 KB sends stay one packet until the physical NIC segments them."

## 19.12 Measuring: where did my packet go?

### The concept

**What to do.** Debug a network problem layer by layer, from the bottom up, and find the **counter that increases** while the problem happens: the NIC, the per-CPU input queue, the firewall, the protocol, the socket.

**Why bottom up, and why counters.** Every drop point in this chapter has its own counter, and a packet dropped low in the stack never reaches the higher ones. So the lowest counter that moves is where the packets die, and the layers above it are innocent. Counters tell you *where*; a trace with a kernel stack tells you *why* (which function decided to drop).

### In Linux

| Where it drops | Counter | Typical fix |
|---|---|---|
| NIC ring full (19.2) | `ethtool -S eth0` (names vary by driver: `rx_missed_errors`, `rx_no_buffer_count`, …); `ip -s link` | Bigger ring (`ethtool -G`), more queues, faster poll |
| Softirq out of budget (19.2) | `/proc/net/softnet_stat` column 3 (`time_squeeze`) | Spread with RSS/RPS, threaded NAPI |
| Per-CPU backlog full (19.5) | `softnet_stat` column 2 | Raise `netdev_max_backlog`, fix RPS |
| Firewall / policy (19.8) | `nft list ruleset` counters | Fix the rule |
| Protocol (19.7) | `nstat -az` (reads `/proc/net/snmp` and `/proc/net/netstat`; e.g. `UdpRcvbufErrors`, `TcpExtListenOverflows`) | Bigger buffer or accept backlog, faster reader |
| Socket buffer | `ss -tim` (in `skmem`, `d` = drops) | Read faster, bigger `SO_RCVBUF` |
| Device queue, transmit (19.6) | `tc -s qdisc` | Pick a qdisc, check BQL |

`softnet_stat` has one row per CPU in hexadecimal: column 1 is packets processed, 2 is drops because the backlog was full, 3 is time squeezes ([source](https://github.com/torvalds/linux/blob/master/net/core/net-procfs.c)). Two counters from the table, explained: `UdpRcvbufErrors` counts UDP datagrams dropped because the socket's receive buffer was full, i.e. the app didn't read fast enough. `TcpExtListenOverflows` counts incoming connections dropped because the server's queue of connections waiting for `accept()` was full.

The kernel also records *why* each packet is freed. A **tracepoint** is a fixed, named event in the kernel code that tools can subscribe to (section 5.4). Every dropped skb goes through `kfree_skb_reason()`, which fires the `skb:kfree_skb` tracepoint with a **drop reason**: an enum such as `NO_SOCKET` (no socket was listening on that port), `TCP_CSUM` (bad checksum) or `NETFILTER_DROP` (a firewall rule). The numbers behind the names differ between kernel versions, so print names, not values ([LWN](https://lwn.net/Articles/885729/)).

Recipes (run as root; tracing basics in sections 5.4–5.5):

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

**Interview angle, one example all the way through: "UDP packets go missing under load."**

1. `ethtool -S eth0` twice, a few seconds apart: is a "missed" or "no buffer" counter rising? Then the ring overflowed: the poll isn't keeping up.
2. `/proc/net/softnet_stat`: is column 3 rising on one CPU? That CPU is out of budget; spread the load. Column 2? The backlog is full; check RPS.
3. `nstat -az UdpRcvbufErrors`: rising? Then the packets reached the socket and the app isn't reading fast enough: a bigger buffer buys time, a faster reader fixes it.
4. Confirm with the `kfree_skb` drop reasons.

State which counter moved before proposing a fix.

## Self-test

1. Walk a received TCP segment from the wire to `recv()`.
   <details><summary>Answer</summary>The NIC hashes the flow to a queue and DMAs the frame into a posted buffer → interrupt → the handler masks it and schedules a poll → the poll (in the NET_RX softirq) builds an skb, runs XDP and GRO → tc ingress → netfilter PREROUTING → routing → INPUT → TCP finds the socket, queues the data and wakes the reader → <code>recv()</code> copies it to user memory in the app's thread.</details>
2. What is a descriptor ring, and what happens when it's full?
   <details><summary>Answer</summary>A circular array in RAM where the driver posts empty buffers for the NIC and the NIC hands back filled ones. If the NIC reaches a slot the driver hasn't refilled, it drops the frame and counts it in a hardware counter (<code>ethtool -S</code>); nothing above the driver sees it.</details>
3. Why do NICs not interrupt once per packet at high rates, and what replaces it?
   <details><summary>Answer</summary>Each interrupt has a fixed cost, so at hundreds of thousands of packets a second interrupts would consume the CPU (receive livelock). The handler masks the interrupt and a poll drains the ring with a budget, unmasking only when the ring is empty (NAPI). Hardware coalescing also batches interrupts.</details>
4. In NAPI, what must a poll do if it processed exactly <code>budget</code> packets, and why?
   <details><summary>Answer</summary>Not complete: it can't know whether more are waiting, so it returns the budget and stays scheduled to be polled again. Only a poll that used less than its budget (the ring ran empty) calls <code>napi_complete_done()</code> and unmasks the IRQ.</details>
5. What do <code>netdev_budget</code> and <code>time_squeeze</code> tell you?
   <details><summary>Answer</summary>One softirq round handles at most 300 packets (or 2 jiffies). When it stops with work left, <code>time_squeeze</code> (softnet_stat column 3) increments and the rest goes to <code>ksoftirqd</code>. A rising count means that CPU can't keep up with receive.</details>
6. Why does the packet buffer keep headroom, and what moves when a header is added?
   <details><summary>Answer</summary>So each layer can prepend its header without copying the packet. The <code>data</code> pointer moves back (<code>skb_push</code>); on receive it moves forward to strip a header (<code>skb_pull</code>).</details>
7. Why is per-packet cost, not per-byte cost, the enemy, and what do TSO, GSO and GRO do about it?
   <details><summary>Answer</summary>Route lookup, socket lookup, locks and header parsing are paid once per packet regardless of size, and per-byte work (copies, checksums) is avoided or offloaded. TSO: the NIC segments a large TCP send. GSO: the kernel does the same in software, as late as possible. GRO: on receive, the kernel merges same-flow packets so the stack runs once per batch.</details>
8. Why hash flows to CPUs instead of round-robining packets?
   <details><summary>Answer</summary>One flow on one CPU means no reordering (which TCP would mistake for loss), no cross-CPU contention on the socket lock, and warm caches. RSS does it in the NIC; RPS in software.</details>
9. Flow control vs congestion control?
   <details><summary>Answer</summary>Flow control protects the receiver: it advertises a window of free buffer space. Congestion control protects the network: the sender's cwnd limits data in flight. Throughput ≈ min(cwnd, receive window) / RTT, because at most one window can be sent per round trip.</details>
10. A 1 Gbit/s link with 40 ms RTT tops out at ~50 Mbit/s for one connection. First suspect?
    <details><summary>Answer</summary>A window limit. BDP = 1 Gbit/s × 40 ms = 40 Mbit = 5 MB; a fixed <code>SO_RCVBUF</code> or a low <code>tcp_rmem</code> maximum of ~256 KB gives about 256 KB / 40 ms ≈ 6.4 MB/s ≈ 50 Mbit/s. Setting <code>SO_RCVBUF</code> also disables autotuning.</details>
11. What is bufferbloat and which Linux mechanisms fight it?
    <details><summary>Answer</summary>A large dumb FIFO low in the path fills up and every packet waits behind it (1.5 MB on a 10 Mbit/s link is 1.2 s). BQL keeps the driver ring small, <code>fq_codel</code> keeps per-flow queues and drops when delay grows, and TCP small queues limit each socket's data below the socket.</details>
12. Where would you drop a flood of attack packets most cheaply, and why there?
    <details><summary>Answer</summary>At XDP in the driver (or in NIC hardware): before any sk_buff is allocated or any protocol runs, so a drop costs almost nothing. A netfilter drop has already paid for allocation, GRO and IP processing.</details>
13. What is a network namespace and how do two of them talk?
    <details><summary>Answer</summary>A private copy of interfaces, routes, firewall rules and sockets. Connect them with a veth pair (a virtual cable), usually with the host end on a bridge plus NAT.</details>
14. Why does a sleeping Wi-Fi radio still get its packets, and what does it cost?
    <details><summary>Answer</summary>The access point buffers frames for it and sets its bit in the TIM of the next beacon; the radio wakes for beacons and fetches what's waiting. Cost: up to a beacon interval (~102.4 ms), or a DTIM interval for broadcast, of added latency.</details>
15. How does a suspended phone still get a push notification over Wi-Fi without waking for every packet?
    <details><summary>Answer</summary>The Wi-Fi chip stays associated in power save, answers ARP/neighbour discovery and keepalives itself, drops uninteresting packets with a firmware filter (APF on Android, WoWLAN patterns in Linux), and raises a wake interrupt only for matching packets.</details>
16. SoftMAC vs FullMAC, and where does cfg80211 fit?
    <details><summary>Answer</summary>SoftMAC: the host runs the 802.11 management (MLME), via mac80211. FullMAC: the chip's firmware runs it. Both register with cfg80211, which exposes nl80211 to user space.</details>
17. What does vhost-net change compared with a user-space virtio-net backend?
    <details><summary>Answer</summary>The data path moves from a VMM thread into a kernel worker: it takes kicks from the ioeventfd, reads virtqueues directly, talks to the tap socket, and signals the irqfd. No user-space hop per batch; the VMM only does setup.</details>
18. UDP packets are lost under load. Which counters do you read, in which order?
    <details><summary>Answer</summary>Bottom up: <code>ethtool -S</code> (NIC ring), <code>/proc/net/softnet_stat</code> (backlog drops, time squeeze), <code>nstat</code> <code>UdpRcvbufErrors</code> (socket buffer full), then <code>skb:kfree_skb</code> drop reasons for confirmation.</details>
