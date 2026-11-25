# Chapter 15: Behavioral, project deep dive, and a cloud-design fallback

> **Why it matters:** Every loop has a behavioral round and a 45-minute past-project presentation, and the project round is the one you're most likely to win. Cloud-scale design matters only if this team uses OpenAI's general loop (ask the recruiter); for a device-focused design round, prepare with Chapter 12, not 15.1.

## At a glance

Three rounds in the loop are not about writing kernel code. This chapter prepares all three, plus a fallback for a fourth.

**The project deep dive (45 minutes, your own slides).** You present one past project, then the interviewer digs into it. Yours is **live migration** at Google Cloud: moving a running virtual machine (a whole computer simulated in software) from one physical server to another while it keeps running. That includes VMs with **Local SSD**, a fast disk plugged into the server itself, so its data has to move too. Build an 8-slide deck, present it in about 30 minutes, and leave the rest for questions. Expect questions one layer below your slides: how the kernel learns which pages of guest memory were written (**dirty tracking**), why the copy can fail to catch up with the guest (**convergence**), and what the short pause at the end is made of (**downtime**). Section 15.3 explains each one and gives a short answer.

**The 60-second pitch.** One paragraph you say on the recruiter call and at the start of the behavioral round. It says what you build, which boundary you work at (the line between the kernel and the user-space program that drives it), and why you want to do that on a device "where the OS is the product".

**The behavioral round.** Interviewers ask about past situations: a conflict, a mistake, a deadline. Answer each with a two-minute story in **STAR** shape (Situation, Task, Action, Result). Prepare six stories, each with a number in it. Say "I" for what you did and "we" for the team, because interviewers probe the difference. Also have one honest answer each for "why OpenAI", "why leave Google" and "can a VMM person (someone who builds the user-space program that runs virtual machines) do device kernel work?". Bring one sincere view on AI risk. For devices, a natural one: an assistant with a microphone and your personal data needs strong isolation between apps, privacy by default on the device, and updates whose origin can be checked.

**A cloud-design fallback.** If this team uses OpenAI's general loop, you may get "design Slack" instead of a device prompt. Work through a fixed order: clarify the scope, estimate the numbers, define the API (the requests clients can send), choose the data model, walk the core flow, handle failures, then answer "what if traffic grows 100x?". Three tools come up again and again:

- an **idempotency key**, an ID attached to each request so that a retried request doesn't do the work twice;
- **per-partition sequence numbers**: the data is split into independent pieces (partitions), and one writer per piece numbers the messages in order;
- **leases with fencing tokens**: a time-limited claim on a job, plus a counter that lets storage reject a worker whose claim has already run out.

"Now 100x" has four steps: put numbers on the new load, name what breaks first, change one component and say what that costs, then recheck the failure cases.

### Key terms

- **Virtual machine (VM), guest, host.** A VM is a whole computer simulated by software: the **guest** operating system runs inside it, and the **host** is the real server underneath.
- **VMM (virtual machine monitor).** The user-space program that creates a VM, emulates its devices and runs its virtual CPUs. QEMU and crosvm are public examples; you work on Google Cloud's.
- **KVM.** The Linux kernel module that lets guest code run directly on the real CPU. The VMM drives it by calling `ioctl()` on file descriptors KVM gives it (Chapter 4).
- **ioctl, and "the ioctl boundary".** `ioctl()` is a system call that sends a numbered command to a kernel driver through a file descriptor. "The ioctl boundary" means the set of commands between your VMM and KVM: the place where your code stops and the kernel's starts.
- **vCPU.** A virtual CPU of the guest. In the VMM it is a host thread that sits inside the `KVM_RUN` ioctl while the guest executes.
- **Live migration.** Moving a running VM to another host. The guest keeps running during almost all of it and pauses only briefly at the end.
- **Local SSD.** A solid-state disk physically attached to the host server, offered to the VM for speed. Its data exists only on that host, so migrating the VM means copying the disk as well as memory.
- **Dirty page, dirty tracking.** A page is "dirty" if it was written since you last copied it. Dirty tracking is how the hypervisor records which pages those are.
- **Precopy.** The usual live-migration method: copy all memory while the guest runs, then keep re-copying the pages it dirtied in the meantime, then pause briefly to send the last few.
- **Convergence.** Precopy "converges" when each re-copy round leaves fewer dirty pages than the one before, so the final set gets small. It fails to converge when the guest dirties pages faster than the network sends them.
- **Downtime.** How long the guest is actually paused at the end of a migration. The user notices it as a hiccup.
- **VM lifecycle.** The states a VM goes through (created, running, paused, migrating, stopped, deleted) and the operations that move it between them.
- **Fleet.** All the servers and VMs a cloud operates, often millions of VMs. "At fleet scale" means a rare bug still happens many times a day.
- **STAR.** Situation, Task, Action, Result: the order to tell a behavioral story in.
- **API.** The set of requests a service accepts and what it returns for each.
- **QPS.** Queries (requests) per second, the usual unit of load.
- **Partition, partition key.** A partition is one slice of the data, stored and served independently. The partition key is the field that decides which slice a record goes to (for chat, the channel ID).
- **Sequence number.** A counter stamped on each message so everyone can put messages in the same order and spot gaps.
- **Idempotent, idempotency key.** An operation is idempotent if doing it twice has the same effect as doing it once. An idempotency key is the request ID the server uses to recognise a repeat.
- **Lease.** A lock that expires on its own unless its holder keeps renewing it.
- **Fencing token.** A number that goes up each time a lease is granted. Storage remembers the highest one it has seen and rejects writes carrying an older one.

## 15.1 If you get a cloud-style design prompt

Reported prompts for OpenAI's general loop: Slack-style or ChatGPT-style chat, the OpenAI Playground, a job scheduler, payment processing, a streaming platform, and a GPU scheduler using credits ([Aced](https://www.aced.io/guides/openai-software-engineer-interview), [Exponent](https://www.tryexponent.com/blog/openai-system-design-interview), [IGotAnOffer](https://igotanoffer.com/en/advice/openai-interview-questions)). Graders reportedly look for three things. First, the **bottleneck** as scale grows: the one component that runs out of capacity first. Second, production correctness: idempotency, retries and recovery after crashes. Third, depth on anything you name, and the whole stack from a sketch of the user interface down to the database schema. Confirm the scope early; they won't tell you where to focus.

### The answer frame

A design round is about 60 minutes. Walk through it in this order:

```mermaid
flowchart LR
    A["1. Clarify scope<br/>~5 min"] --> B["2. Numbers:<br/>users, QPS, storage<br/>~3 min"]
    B --> C["3. API<br/>~5 min"]
    C --> D["4. Data model,<br/>partition key<br/>~5 min"]
    D --> E["5. Core flow<br/>end to end<br/>~15 min"]
    E --> F["6. Failures:<br/>retries, crashes<br/>~10 min"]
    F --> G["7. Now 100x<br/>~10 min"]
```

*Figure 15.1: a fixed order keeps you from spending 30 minutes on boxes and none on failures, which is where the grading is.*

1. **Clarify scope.** Ask which features are in and which are out, and who the users are. Write the answer down where the interviewer can see it.
2. **Numbers.** Estimate users, requests per second at peak, and storage per day. These numbers decide whether one machine is enough or you need to split the data.
3. **API.** List the requests clients send and what each returns.
4. **Data model.** Choose the tables or records, and choose the partition key (explained below).
5. **Core flow.** Follow one request from the client to storage and back, naming each component it passes through.
6. **Failures.** For each step, ask "what if this crashes, or the network drops, or the client retries?"
7. **Now 100x.** Scale the numbers up and redesign the part that breaks (the four steps are at the end of this section).

### Building blocks you will reach for

Each block below solves one problem that appears in almost every prompt. Learn what each is for; the worked examples then combine them.

#### Partitioning and the partition key

**What it is.** Partitioning (also called **sharding**) splits one large dataset across many machines, so each machine stores and serves only its slice.

**Why it exists.** One database machine can handle only so many writes per second and hold only so much data. Past that point, the only way to grow is to divide the data.

**How it works, following one example.** A chat service has 1 million channels and 20 machines.

1. You choose the **partition key**, the field that decides where a record lives. For messages, choose the channel ID: every message in one channel then lives on the same machine.
2. Each message's channel ID is hashed and the hash picks a partition, say `hash(channel_id) mod 1024`. Hashing comes first because channel IDs are often sequential or clustered (new channels get nearby IDs), and a hash scatters even neighbouring IDs evenly. There are more partitions than machines on purpose: 1,024 / 20 ≈ 51 partitions per machine. When you add a 21st machine, you move whole partitions to it (about 49 of them) and every channel keeps its partition. With `mod 20` instead, changing to `mod 21` would move almost every channel.
3. Reading a channel's history touches one machine, because all its messages share one key and so one partition. Writing a message touches one machine for the same reason.

A query that needs data from many partitions (for example "all unread messages across every channel I'm in") has to ask many machines and merge the answers. That is a **cross-partition operation**, and it is slower and harder to make consistent.

**What it costs.** Choose the key so that the operations you do most often stay inside one partition. The failure to watch for is a **hot key**: one partition that gets far more traffic than the others, such as a 500,000-member company-wide channel. Its machine saturates while the rest sit idle. You notice it as one machine with high CPU or high latency while the average looks fine. Adding machines also means moving partitions between them (**rebalancing**), and that has to happen while traffic continues.

#### An append-only log

**What it is.** An append-only log is a stored list of records that only ever grows at the end: writers append records, and readers read forward from a position they remember. Kafka is the common example.

**Why it exists.** It lets one service hand events to many others without knowing who they are, and it lets a consumer that crashed carry on from where it stopped instead of losing events.

**How it works.** The log is itself partitioned (for chat, by channel). Each record in a partition gets a position number called an **offset**. Each consumer processes a record and then saves "I'm done up to offset N". If it crashes after processing record N+1 but before saving N+1, it restarts from N and processes N+1 a second time. It never skips one, because it only advances the saved offset after the work is done.

**What it costs.** Events arrive slightly later than a direct call would deliver them. Because consumers can see a record twice, whatever they do with it should be idempotent (below). When consumers fall behind, the gap between the newest offset and their offset grows. That gap is called **lag**, and it is the number you alert on.

#### Sequence numbers from a single writer

**What it is.** A sequence number is a counter stamped on each message: 1, 2, 3, and so on within a channel.

**Why it exists.** Messages reach different clients over different paths and at different times. Without a shared number, two clients can show the same conversation in different orders. With one, every client sorts the same way, and a client that sees 41 followed by 43 knows that 42 is missing and can ask for it.

**How it works.** Exactly one process (the **single writer**) owns each partition. When a message arrives for that channel, the writer increments the channel's counter, stamps the message, stores it, and only then acknowledges it. Because only one process hands out numbers for that partition, no two messages can get the same one.

**What it costs.** The single writer caps the write rate of one partition, which is fine for one channel and a problem for a hot key. If the writer dies, another must take over without both writing at once; that is the job of leases and fencing tokens below.

#### Idempotency and idempotency keys

**What it is.** An operation is **idempotent** if doing it twice leaves the system in the same state as doing it once. "Set balance to 10" is idempotent; "add 10 to balance" is not.

**Why it exists.** Networks lose replies. A client that sent "post this message" and heard nothing cannot tell whether the request was lost or only the reply was. The safe thing is to retry, and retrying must not create a duplicate message or charge a card twice.

**How it works, following one example.**

1. The phone creates a random **client-generated ID**, say `m-7f3a`, and sends "post 'hi' to #general, id `m-7f3a`".
2. The server stores the message together with `m-7f3a`, then replies. The reply is lost.
3. The phone retries the same request with the same ID.
4. The server finds `m-7f3a` already stored, does nothing new, and returns the original result.

The ID that makes this work is the **idempotency key**. It works because the *client* chose it before the first attempt, so every retry carries the same value; a server-chosen ID would be lost along with the lost reply. The server keeps a table of recently seen keys. It can forget a key once no retry can still arrive (for example, clients give up after 24 hours), which keeps the table bounded.

**At-least-once delivery.** Most queues and logs promise that each message arrives *at least* once: under failures it may arrive twice, but it won't be lost. Exactly-once delivery is very hard to build, for the same reason the client above had to retry: a sender that hears nothing can't tell "lost on the way" from "arrived, reply lost". It must either resend (risking a duplicate) or not (risking a loss). Queues choose resend. The usual answer is at-least-once delivery plus idempotent handlers, which together behave as exactly-once.

#### Fan-out: on write or on read

**What it is.** **Fan-out** is the step where one event has to reach many recipients, for example one message posted to a channel with 300 members.

**Why it matters.** It multiplies work. One send becomes 300 deliveries.

**Two ways to do it.**

- **Fan-out on write:** when the message is sent, push a copy (or a pointer) into each recipient's inbox or connection. Reading is cheap; writing costs work proportional to the number of members.
- **Fan-out on read:** store the message once. Each recipient fetches it when they open the channel. Writing is cheap; reading does the work.

**What it costs.** Fan-out on write breaks for huge channels: a 500,000-member channel turns one message into 500,000 writes. The usual mix is to push to members who are connected right now and let everyone else fetch on read when they open the app.

#### Leases, heartbeats and fencing tokens

**What it is.** A **lease** is a lock that expires on its own after a set time unless its holder renews it. A **heartbeat** is the periodic "I'm still alive" message the holder sends to renew it. A **fencing token** is a number, issued with each new lease, that only ever goes up.

**Why it exists.** In a job scheduler, a worker claims a job and then might crash. A plain lock would be held forever by the dead worker, so the job would never run. A lease solves that: if the heartbeats stop, the lease runs out and another worker may take the job. But a worker that has only *paused* (a long garbage-collection pause, or its VM frozen by the host) can wake up still believing it holds the lease. It would then write results on top of the new worker's. The fencing token stops that.

**How it works, following one example** (Figure 15.2):

```mermaid
sequenceDiagram
    participant L as Lease service
    participant A as Worker A
    participant B as Worker B
    participant S as Storage
    A->>L: claim job 7
    L-->>A: lease granted, token 33
    Note over A: A freezes for 40 s<br/>(no heartbeats)
    Note over L: lease expires
    B->>L: claim job 7
    L-->>B: lease granted, token 34
    B->>S: write result, token 34
    S-->>B: OK (highest seen = 34)
    Note over A: A wakes up
    A->>S: write result, token 33
    S-->>A: rejected: 33 < 34
```

*Figure 15.2: the lease lets a second worker take over; the fencing token stops the first worker, which still thinks it owns the job, from overwriting the result.*

1. Worker A claims job 7. The lease service grants a 30-second lease with token 33. A heartbeats every 10 seconds.
2. A freezes for 40 seconds. No heartbeats arrive, so the lease expires.
3. Worker B claims job 7 and gets token 34. B writes its result with token 34. Storage records 34 as the highest token seen for job 7.
4. A wakes up and writes with token 33. Storage sees 33 < 34 and rejects the write.

**What it costs.** Storage must check the token on every write, so this only works with storage you control. The lease length is a trade-off: short leases recover from crashes quickly but expire by mistake during brief pauses. Because a job can be started twice, the job itself should be idempotent. You notice problems as jobs that run twice, or as a pile-up of jobs whose leases keep expiring.

#### An append-only ledger: hold, capture, release

**What it is.** A **ledger** is an append-only list of money or credit movements. You never edit a balance in place; the balance is the sum of the entries.

**Why it exists.** Every change leaves a record you can audit, and replaying the entries always rebuilds the same balance. A crash cannot leave a half-updated number behind, because each change is a single append: after a crash the entry is either fully there or not there at all, and there is no "subtract here, add there" pair that could stop in the middle.

**How it works, following one example.** A customer with 100 GPU credits starts a job estimated at 30.

1. **Hold:** append "hold 30 for job 9". The available balance is now 70, so the same 30 can't be promised to another job.
2. **Capture:** the job finishes having used 22. Append "capture 22 for job 9".
3. **Release:** append "release 8 for job 9". The available balance is 78.

Each entry carries an idempotency key (for example "job 9, capture"), so a retried capture is recognised and not applied twice. The coding question in section 13.5 is the in-memory core of this.

#### Desired state, reported state, and the reconciler

**What it is.** Instead of sending one-shot commands ("turn on now"), you store what you *want* (the **desired state**) next to what the thing last *said* it is (the **reported state**). A **reconciler** is a loop that compares the two and acts to close the gap.

**Why it exists.** Commands get lost when a device is offline or a server crashes halfway. A stored desired state survives both: whenever the reconciler next runs, it sees the gap and tries again. Kubernetes, the common system for running containers across many machines, works this way.

**How it works, following one example** (Figure 15.3): a user turns on a smart heater that is currently offline.

```mermaid
sequenceDiagram
    participant U as User app
    participant C as Cloud: device record
    participant D as Heater
    U->>C: set desired = ON (cmd 51, expires 10 min)
    Note over C: desired ON, reported OFF<br/>gap: heater is offline
    D->>C: reconnects, reports OFF
    C-->>D: desired = ON (cmd 51)
    D->>D: turn on
    D->>C: report ON (cmd 51 done)
    Note over C: desired = reported<br/>nothing left to do
```

*Figure 15.3: the cloud stores the wanted state; the device catches up whenever it is reachable, and the command's ID and expiry keep a retry or a late delivery harmless.*

1. The app sets desired = ON for the heater. The record now shows desired ON, reported OFF.
2. The heater is offline, so nothing happens yet. Nothing is lost either.
3. The heater reconnects and reports OFF. The cloud sees the gap and sends desired = ON.
4. The heater turns on and reports ON. The gap is closed.

**What it costs.** Changes are applied eventually, not instantly, and the UI must show "pending" honestly. Give each command an ID (so a repeat is ignored) and an expiry (so a stale "turn on" isn't applied hours later). This stored pair of desired and reported state for a device is often called a **device shadow**.

#### Backoff with jitter, and admission control

**What it is.** **Exponential backoff** means waiting longer after each failed retry: 1 s, 2 s, 4 s, and so on. **Jitter** adds a random amount to each wait. **Admission control** means a server refuses new work it can't handle (returning "try later") instead of accepting it and falling over.

**Why it exists.** After an outage, a million devices all try to reconnect at the same moment, because they all lost the connection at the same moment. That burst is called a **reconnect storm** (or thundering herd), and it can knock the servers over again just as they recover. Backoff spreads retries out over time: a device that has failed five times waits 32 s, so failing devices retry less and less often. But devices that failed at the same instant would still retry at the same instants (all at 1 s, all at 2 s, all at 4 s). Jitter breaks that lock-step: with a random wait between 0 and 32 s, a million devices arrive about 31,000 per second instead of a million at once. Admission control protects the servers while the storm passes.

**How you'd notice.** Connection attempts per second spike sharply after recovery, followed by a second outage. With jitter, the spike becomes a gentle ramp instead.

### Worked briefly: "Design a chat app like Slack"

Two more terms first. A **WebSocket** is a long-lived two-way connection between a client and a server, so the server can push a message to the client the moment it arrives instead of waiting for the client to ask. A **gateway** is a front-end server whose only job is to hold many such connections and pass traffic between them and the services behind.

- **Scope and numbers:** channels and DMs, real-time delivery, history, several devices per user. Say 10M daily users, 100K messages/s at peak.
- **API:** a WebSocket per device for pushes; a request API to send and to page history. Each send carries a **client-generated ID**, so a retry can't create a duplicate.
- **Data:** messages partitioned by channel, ordered by a per-channel **sequence number** assigned by one writer per partition. Separate tables for membership and each user's read position.
- **Flow:** gateway → message service (assign sequence, persist) → publish to a log partitioned by channel → gateways holding connections for online members push it (Figure 15.4).
- **Failures:** a device reconnects and asks for everything after its last sequence number; push notifications (the phone platform's own wake-up messages, which reach an app that isn't running) cover offline devices. When the log lags, degrade presence (the "online" dot) and typing indicators before messages, because a stale dot or a missed "typing…" harms nobody and is replaced seconds later, while a lost message is lost.
- **At 100x:** huge channels can't fan out on write, so push only to connected members and let the rest fetch. Shard gateways by region, because a user's connection should end at a nearby server (a network round trip across an ocean takes roughly 70–150 ms, and a chat app makes many). Give each workspace a **home region**, the one data centre region that holds its data and orders its messages: ordering needs a single writer, and a single writer can only live in one place.

```mermaid
flowchart LR
    P["Sender's phone"] -->|"WebSocket:<br/>send, id m-7f3a"| G1["Gateway"]
    G1 --> M["Message service:<br/>drop repeat id,<br/>assign seq 42,<br/>store"]
    M --> L["Log partition<br/>for #general"]
    L --> G2["Gateway holding<br/>member B"]
    L --> G3["Gateway holding<br/>member C"]
    L --> N["Push notification<br/>for offline members"]
    G2 --> B["B's laptop"]
    G3 --> C["C's phone"]
```

*Figure 15.4: one message's path. The client ID stops duplicates at the message service; the sequence number lets each receiver detect a gap and fetch what it missed.*

The same toolkit covers the other prompts: a job scheduler is a jobs table + **leases** with heartbeats + **fencing tokens** so an expired worker can't commit, delivering at least once with idempotent jobs; a credits or payments system is an **append-only ledger** with idempotency keys and hold → capture → release (the coding question in section 13.5 is its in-memory core).

### Prompts reported in 2026

[InterviewLegend](https://interviewlegend.com/guides/openai) lists a cloud devbox and power-grid or smart-device telemetry among OpenAI's design prompts; metrics monitoring comes from a [PracHub](https://prachub.com/companies/openai) summary that couldn't be re-checked (the page needs JavaScript). Same frame; the key decisions for each follow. Terms are explained where they first appear.

**Smart-device telemetry and control** (also asked as a power-grid variant): millions of devices send readings ("telemetry") and receive commands.

- *Uplink:* each device keeps one long-lived, authenticated connection. Use MQTT (a lightweight publish/subscribe messaging protocol built for small devices on unreliable networks) or a WebSocket, either one inside TLS (the standard encryption layer for network connections). Each device has its own key, installed at manufacturing, so a stolen key exposes only one device. Devices batch and compress readings, because every transmission wakes the radio, and on a battery device the radio's wake-up costs more energy than the bytes themselves; one send of 60 readings is far cheaper than 60 sends. They buffer readings locally while offline. The buffer has a cap, because device storage is small, and drops the oldest readings first when it fills, because the newest ones describe the device's current state.
- *Ingest:* gateways write to a log partitioned by device ID, so each device's readings stay in order in one partition. From there the data goes to a **time-series store**, a database built for (time, value) points, keyed by (device, time) because nearly every query is "this device, this time range", and that key keeps those points next to each other on disk. Old data is **downsampled**: per-second readings from last year are replaced by per-hour averages, because nobody needs the detail and it costs storage.
- *Commands:* desired state, not fire-and-forget. Store "desired" vs. "reported" state per device (a device shadow); the device reconciles on reconnect. Each command has an ID and an expiry, so a retry is idempotent and a stale "turn on" isn't applied hours later.
- *Failures:* a reconnect storm after an outage (jittered backoff, admission control at gateways). A bad command or firmware rollout: roll it out to one group of devices (a **cohort**) at a time, and halt automatically if the error rate rises. For a grid: safety limits enforced on the device, so a cloud bug can't command something dangerous.
- *Your edge:* you know the device end. Say what the device does when the cloud is gone.

**Metrics monitoring** (a Prometheus/Datadog-style system: services report numbers such as request counts and latencies, and the system stores them, graphs them and raises alerts):

- *Data:* a **series** = metric name + **labels** (key-value tags such as `host="web7"`, `status="500"`). Points are (time, value). **Cardinality**, the number of distinct label combinations and so the number of separate series, is the real limit, not points per second. The reason is that every series needs its own in-memory buffer and its own index entries, whether it receives one point or a million. One careless label like `user_id` multiplies the series count: one metric × 2 status codes × 1 million users = 2 million series. Cap labels per metric.
- *Ingest and storage:* agents push, or the server **scrapes** (fetches each target's current numbers every few seconds). Writes go first to a **write-ahead log**, a file each write is appended to before it is applied, so a crash can replay it. Recent points sit in an in-memory **head block**. Points are packed into compressed **chunks**, which are flushed to object storage (cheap, durable file storage such as S3 or GCS). The compression uses two tricks. Timestamps are stored as **delta-of-delta**. A scrape every 15 s gives timestamps 1000, 1015, 1030, 1045: the gaps (deltas) are 15, 15, 15, and the change between gaps is 0, 0. A run of zeros can be stored as about one bit each, instead of 64 bits per timestamp. Values are stored as the **XOR** of each value with the previous one. A value that didn't change XORs to all zeros (one bit to store). A value that changed a little shares its sign, exponent and top digits with the previous one, so the XOR has long runs of zero bits at both ends, and only the short middle part is stored. Downsample old data.
- *Queries and alerts:* an **inverted index** maps each label value to the list of series that have it (like a book index from word to pages), so "all series with `status="500"`" is a lookup. Alert rules are evaluated on a schedule. "For 5 minutes" **debouncing** means the condition must hold that long before anyone is paged, so a single spike doesn't wake someone up. Deduplication merges repeated firings of the same alert into one page.
- *Failures:* the monitoring system must stay up when what it watches is down: run it separately, and alert on missing data ("absent"), not only on bad values.

**Cloud devbox** (on-demand development machines, like GitHub Codespaces):

- *Control plane:* the **control plane** is the part that manages devboxes (create, start, stop, delete), as opposed to the machines that run user code. Model each devbox as a state machine driven by a reconciler. The request returns quickly and the client polls or streams progress.
- *Fast start:* booting a VM and its OS takes seconds to tens of seconds, too long to make a user wait, so keep a **warm pool** of pre-booted VMs or **microVMs** (VMs with only a handful of emulated devices, which boot in a fraction of a second; Firecracker is the usual example). Cache base images on hosts, and attach the user's disk on assignment. Start time is the metric users feel.
- *Isolation and state:* one VM per devbox. Containers alone are a weak boundary for untrusted code because all containers share one host kernel, so one kernel bug lets code escape into every other container on the host. Each VM has its own guest kernel, so an attacker who breaks it must then also break the hypervisor. The home directory lives on a persistent volume (a network disk that outlives any one VM); everything else is disposable. Idle auto-stop saves cost.
- *Your edge:* this is your world: VM lifecycle, boot time, snapshots, **noisy neighbours** (one VM hogging a shared resource such as disk bandwidth and slowing others on the same host), and what happens to a devbox when its host must be **drained** (emptied of VMs for maintenance).

### "Now 100x" in four steps

1. **Quantify** the new load: requests per second, storage per day, concurrent connections.
2. **Name what breaks first**: usually a single writer, a hot key, or connections per machine.
3. **Change one component** and say what it costs. The usual four moves: **partition** (split the data across more machines), **replicate** (keep copies on several machines so reads spread out and a failure loses nothing), **cache** (keep hot results in memory in front of the database), or **queue** (accept work into a buffer and process it at a steady rate).
4. **Recheck failure modes**: partitioning adds rebalancing (moving partitions while traffic continues) and cross-partition operations (which can now half-succeed, one partition updated and another not). A cache can serve stale data; a queue can grow without bound if consumers stay slower than producers.

## 15.2 The 60-second pitch

Use it on the recruiter call and to open the behavioral round:

> "I build the userspace core of GCP's KVM-based VMM. I own live migration, including Local SSD instances, and the work is all about the kernel/userspace boundary: dirty-page tracking, migration downtime, and VM lifecycle across a huge fleet. I want to move that depth onto a device where the OS is the product."

What each phrase tells the interviewer:

- **"Userspace core of GCP's KVM-based VMM"**: you write the user-space program that drives KVM on Google Cloud Platform, not the kernel module itself. This marks your boundary honestly from the first sentence.
- **"Live migration, including Local SSD instances"**: your project, and its hardest variant, where a disk's data lives only on the source host.
- **"Dirty-page tracking, migration downtime, VM lifecycle"**: three places where your code depends on what the kernel does. These are the topics they will drill (section 15.3).
- **"A device where the OS is the product"**: why you're moving: on a consumer device, the OS is what the user experiences, not plumbing under someone else's workload.

Two follow-ups to have ready:

- **Role:** the Linux Kernel role fits best because virtualization is one of the subsystems its job posting lists; you're open to the OS Engineer role.
- **Why OpenAI devices:** building a new OS end to end is rare. Bring one concrete reason that's your own.

## 15.3 The project deep dive

Build the 45-minute past-project presentation once, as 8–10 slides around the Local SSD live-migration work, and present it in about 30 minutes so the rest is questions. Interviewers probe the impact, the trade-offs, and exactly what you did versus the team.

**Deck outline:**

1. **The problem:** why migrating VMs with Local SSD is hard (state lives on the host).
2. **Constraints:** downtime budget (the longest pause the guest may see), fleet scale, guest transparency (the guest OS must not notice or need changes).
3. **Architecture:** VMM components, the kernel interfaces used, and the data path (the route the copied memory and disk data take from source to destination).
4. **Your two or three key decisions** and the alternatives you rejected.
5. **Numbers:** before and after on downtime, success rate and fleet coverage (the share of VMs that can be migrated) (public-safe figures only).
6. **The hardest bug**, debugged across the kernel/userspace boundary.
7. **What you'd do differently.**
8. **How it maps to a device OS:** lifecycle, state and latency.

**Reported probes** ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)): did you own it end to end, how long did it take, what were the hard technical problems, who did you work with, what would you do differently.

### Background for the drill-down

A kernel interviewer will ask what happens underneath your ioctls. You use these mechanisms every day from the VMM side; this is the same material told from the kernel side, so the answers below read cleanly.

**Guest memory and memory slots.** The guest's RAM is ordinary memory in your VMM process, allocated with `mmap()`. You tell KVM about it with the `KVM_SET_USER_MEMORY_REGION` ioctl, which registers a **memory slot**: "guest physical addresses from X to X+size are backed by my process's memory at address Y". A VM usually has several slots (main RAM, video memory, and so on).

**Second-stage page tables.** The guest has its own page tables, which translate its virtual addresses to what it believes are physical addresses. The hardware then applies a second set of page tables, owned by KVM, which translate those "guest physical" addresses to real host memory. These are the **second-stage** (stage-2) tables, called EPT on Intel and stage 2 on Arm (section 4.4). Because KVM owns them and the guest can only see its own tables, KVM can mark any guest page read-only in stage 2 and the guest has no way to notice.

**How dirty tracking works** (Figure 15.5).

- *What it is:* recording which guest pages were written since you last collected the list.
- *Why it exists:* precopy (below) must re-send exactly the pages that changed after they were copied. Re-sending everything every round would never finish.
- *When it happens:* from the moment the VMM sets the `KVM_MEM_LOG_DIRTY_PAGES` flag on a memory slot (the flag that tells KVM "track writes in this slot") until the migration ends.

```mermaid
sequenceDiagram
    participant V as VMM (your code)
    participant K as KVM
    participant G as Guest vCPU
    V->>K: set KVM_MEM_LOG_DIRTY_PAGES on slot
    K->>K: mark the slot's pages read-only<br/>in the stage-2 tables
    G->>K: write to page 5: stage-2 fault
    K->>K: record page 5 as dirty,<br/>make page 5 writable again
    K-->>G: resume. Later writes to page 5<br/>run at full speed
    V->>K: KVM_GET_DIRTY_LOG(slot)
    K-->>V: bitmap: page 5 dirty<br/>(page 5 read-only again)
    V->>V: send page 5 to the destination
```

*Figure 15.5: only the first write to each page after a collection costs a fault; collecting the list re-arms the trap for the next round.*

1. The VMM sets the flag on the slot. KVM marks every page in the slot read-only in the stage-2 tables. Read-only is the trick: the hardware already stops any write to a read-only page, so KVM gets control at exactly the moment a page is first written, without checking anything itself.
2. The guest writes to page 5. The hardware finds the page read-only and stops the vCPU with a stage-2 fault. The fault goes to KVM, because KVM owns the stage-2 tables; the guest and your VMM never see it.
3. KVM records "page 5 is dirty", makes page 5 writable again, and resumes the guest. Making it writable again matters: one record per page per round is all the VMM needs, and faulting on every later write would slow the guest for no new information. So further writes to page 5 run at full speed until the next collection.
4. The VMM asks for the list. With `KVM_GET_DIRTY_LOG` it gets a **bitmap** for the slot, one bit per page, with bit 5 set. KVM clears the bits and re-protects those pages ([KVM API](https://docs.kernel.org/virt/kvm/api.html)). Re-protecting is needed because the VMM is about to copy page 5; a write that lands after the copy must be caught again, or the destination would keep a stale page.
5. The VMM sends page 5 to the destination.

*What it costs:* one fault per page per round. Each fault is an exit from the guest into KVM and back, costing far more than the write itself, so a write-heavy guest runs noticeably slower while migration is on. On x86, Intel's **PML** (Page Modification Logging) avoids most of those faults: the CPU itself writes the address of each newly dirtied page into a small log, and KVM reads the log.

**Bitmap vs. dirty ring.** These are the two ways to collect the list.

- The **bitmap** has one bit per page of the slot. Scanning it costs time proportional to guest memory size, even if only a few pages changed, because every bit must be read to find the set ones. For 64 GB of 4 KB pages: 64 GB / 4 KB = 16 million pages = 16 million bits = 2 MB of bitmap to fetch and scan every round. `KVM_CLEAR_DIRTY_LOG` lets the VMM re-protect a chosen range later instead of all at once.
- The **dirty ring** is a per-vCPU circular buffer, shared with the VMM through `mmap()`. Each entry names one dirtied page (slot and offset). The VMM reads entries, marks them harvested, and calls `KVM_RESET_DIRTY_RINGS` so KVM re-protects those pages. Cost is proportional to pages actually dirtied, because entries exist only for those pages: 1,000 dirtied pages means 1,000 entries to read, however large the guest. If a ring fills up, KVM has nowhere to record the vCPU's next dirty page, so it must stop that vCPU: its `KVM_RUN` returns with exit reason `KVM_EXIT_DIRTY_RING_FULL`, and the vCPU stays out of the guest until the VMM empties the ring ([KVM API](https://docs.kernel.org/virt/kvm/api.html)). That is why a full ring slows exactly the vCPU that is dirtying fastest.

**Precopy, step by step** (Figure 15.6).

- *What it is:* the standard live-migration method: copy memory while the guest runs, then pause briefly to send what's left.
- *Why it exists:* stopping the guest for the whole copy (tens of GB over a network) would mean seconds to minutes of outage. Precopy moves almost all of the work to while the guest is still running.

```mermaid
flowchart TD
    B["Turn on dirty tracking.<br/>Round 1: send all memory<br/>while the guest runs"] --> C["Collect pages dirtied<br/>during the last round"]
    C --> D{"Few enough left to<br/>send within the<br/>downtime budget?"}
    D -->|"no, but shrinking"| E["Send them;<br/>guest keeps running"]
    E --> C
    D -->|"no, not shrinking"| F["Not converging:<br/>throttle vCPUs, send faster,<br/>accept a longer pause,<br/>or switch to post-copy"]
    D -->|yes| G["Pause guest. Send the last<br/>pages, vCPU and device state"]
    G --> H["Resume on destination"]
```

*Figure 15.6: precopy repeats "send what changed" until the remainder fits in the pause; the risk is the middle loop never shrinking.*

Take a 64 GB guest, a link that sends about 1 GB/s, and a guest that dirties about 70 MB/s.

1. Turn on dirty tracking, then send all of memory while the guest keeps running: 64 GB at 1 GB/s is about 60 seconds. During those 60 seconds the guest dirties 60 × 70 MB ≈ 4 GB.
2. Send those 4 GB. That takes about 4 seconds, during which the guest dirties 4 × 70 MB ≈ 300 MB.
3. Send those 300 MB: about 0.3 s, during which the guest dirties about 20 MB. Each round is shorter than the one before, so less gets dirtied during it. Here each round leaves 70 / 1000 = 7% of the previous one. Repeat until what remains can be sent within the downtime budget: 20 MB at 1 GB/s is about 20 ms.
4. Pause the guest. Send the last dirty pages plus the **vCPU and device state** (register values, interrupt controller state, the state of each emulated device).
5. Resume the guest on the destination. This handover moment is the **switchover**.

*What can go wrong:* the shrink factor per round is (dirty rate) / (send rate). If the guest dirties 1.2 GB/s on a 1 GB/s link, each round leaves *more* than the last, and step 3 never ends. That is a failure to **converge**. **Auto-converge** is a VMM feature that slows the guest's vCPUs down (throttles them) until the dirty rate drops below the network speed.

**Post-copy.** The alternative: switch over first, then fetch memory. It always finishes, because each page crosses the network exactly once, however fast the guest writes. The guest starts on the destination with most of its memory still on the source. Each time it touches a page that hasn't arrived, the destination VMM fetches it from the source. The VMM catches those touches with `userfaultfd`, a Linux feature that delivers page faults on chosen memory to a user-space handler instead of resolving them in the kernel (section 1.12).

**Downtime.** The time between pausing on the source and resuming on the destination. The drill question below breaks it into its parts. One of them, re-announcing the network address, means telling the network switches that the VM's address now lives behind a different host, so its packets go to the right place.

### The drill-down questions

Have a crisp answer to each:

- **How does KVM know a page is dirty, and what does collecting the dirty set cost: bitmap vs. dirty ring?**
  <details><summary>Answer</summary>When dirty logging is on for a memory slot, KVM write-protects the guest's pages in the second-stage page tables (x86 can instead let the CPU log written addresses, Intel PML). The first write to each page faults into KVM, which records the page as dirty and makes it writable again. User space collects the set in one of two ways. A per-slot <b>bitmap</b> (<code>KVM_GET_DIRTY_LOG</code>, which also re-protects the pages, or <code>KVM_CLEAR_DIRTY_LOG</code> to re-protect a chosen range later) costs time proportional to guest memory size on every pass. A per-vCPU <b>dirty ring</b> costs time proportional to pages actually dirtied, and a full ring forces that vCPU to exit to user space until it is harvested, which throttles exactly the vCPU doing the dirtying.</details>
- **Why might precopy not converge, and what do you do then?**
  <details><summary>Answer</summary>Precopy sends all memory, then keeps resending pages dirtied meanwhile. If the guest dirties pages faster than the link sends them, the remaining set stops shrinking. Options: throttle the vCPUs (auto-converge) so the dirty rate drops below bandwidth; send faster (compression, more bandwidth); accept a longer pause; or switch to <b>post-copy</b>: start the VM on the destination now and fetch each missing page on first touch, caught with <code>userfaultfd</code> (page faults delivered to a user-space handler). Post-copy's risk: once the VM runs on the destination, losing the source or the network loses the VM, because its memory is split across two hosts.</details>
- **What makes up the final downtime?**
  <details><summary>Answer</summary>Three parts: the last dirty set divided by bandwidth; saving, sending and loading vCPU and device state; and the switchover itself (stop on the source, resume on the destination, re-announce the network address). Precopy shrinks the first; the other two are fixed costs you measure and optimise separately.</details>
- **How were guest writes to the Local SSD tracked and copied while the guest kept running?**
  <details><summary>Answer</summary>Answer with what your system actually did. The general pattern is the same as memory: track written blocks in a bitmap at the I/O path, copy the whole disk in the background, then iterate over the blocks written since, and send the final set during the pause. State where the tracking lived (VMM, host kernel, storage layer) and why.</details>
- **What happens if migration fails halfway? Who owns the VM, and how do you roll back?**
  <details><summary>Answer</summary>Exactly one side runs the VM at any moment, and a handshake decides the switchover. Before it, the source keeps running and the destination is discarded: rollback is free. After it, the destination owns the VM. In post-copy there is no clean rollback, because neither host has all the memory; that is the main reason to prefer precopy when it converges.</details>
- **What would change on a device?**
  <details><summary>Answer</summary>There's no second host, but the same lifecycle problem appears in suspend/resume and in updates (section 12.1): capture state consistently, switch over atomically, and always have a way back.</details>

Prepare more detail and trade-offs than the slides show; interviewers push past the prepared material.

## 15.4 Behavioral rounds

**Reported questions** ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)):

- What draws you to OpenAI's mission, and why OpenAI and not another AI lab?
- How could AI go wrong, and what part do engineers play in preventing it?
- Tell me about a conflict with a coworker or stakeholder.
- Tell me about a time you disagreed with your manager.
- Tell me about working with a non-engineering function, such as legal.

**STAR** is the shape of each story:

- **S**ituation: one sentence of context.
- **T**ask: what you owned.
- **A**ction: what *you* did. This is most of the time.
- **R**esult: a number, plus what you learned.

Interviewers use the structure to check that you acted, not just watched. A story with no number in the Result sounds like it had no outcome.

**Stories to prepare (2 minutes each, a number in every one):**

- [ ] **The hardest cross-boundary bug** (one where the cause was on the other side of the kernel/userspace line from the symptom): symptom, the dead end, the tooling, the root cause. (Also answers Chapter 14, Q26.)
- [ ] **A disagreement with another team** where you pushed back with data.
- [ ] **A regression you caught or prevented** (a change that made something worse than it was before), and how you made sure it stayed fixed.
- [ ] **A time you were wrong** and changed course.
- [ ] **Leading without authority:** driving a change across teams that don't report to you.
- [ ] **Delivering under a hard deadline:** what you cut, and why.

One story can answer several questions: the disagreement story usually covers both "conflict with a coworker" and "disagreed with your manager".

**Questions to have one honest answer for:**

- **Why OpenAI, why devices, why now?** Read OpenAI's Charter (its public statement of mission and principles) and one recent safety post. One honest sentence on AI safety; for this team, a natural one is about devices: an assistant with a microphone and access to personal data needs strong isolation, on-device privacy defaults and verifiable updates (Chapters 8 and 12).
- **Why leave Google?** Toward something (building a device OS end to end), never away from something.
- **"You're a VMM person; can you do device kernel work?"** The overlap is real, and every piece of it is an OS concept you use daily:
  - the kernel/userspace boundary: `KVM_RUN` and its exits (the reasons the guest stops and control returns to your VMM), and ioctl ABIs (the binary layout of each command's arguments) you couldn't change once shipped;
  - memory: guest RAM is an `mmap`, and every first touch is a page fault;
  - devices and interrupts: virtio rings (shared-memory queues of buffers between a guest driver and your emulated device), ioeventfd (KVM signals a file descriptor when the guest writes a device register, without stopping in your VMM) and irqfd (your VMM writes a file descriptor to raise an interrupt in the guest), and vhost worker threads (kernel threads that process virtio queues without leaving the kernel). That is a driver seen from the other side.
  - lifecycle: pause, resume and snapshot are suspend/resume in miniature.

  Then the evidence that you're closing the gap: what you've studied and built for drivers, power and Arm.

## Self-test

1. Say the 60-second pitch out loud. Did it name the boundary and end on why a device?
   <details><summary>Check</summary>VMM userspace core → live migration incl. Local SSD → kernel/userspace boundary: dirty tracking, downtime, lifecycle at fleet scale → "a device where the OS is the product."</details>
2. Name the 8 slides of the deck in order.
   <details><summary>Answer</summary>Problem, constraints, architecture, key decisions, numbers, hardest bug, what you'd do differently, mapping to a device OS.</details>
3. An interviewer asks how KVM tracks dirty pages for your migration. What's your two-sentence answer?
   <details><summary>Answer</summary>KVM write-protects guest memory in the second-stage page tables and records the first write to each page. User space collects the set as a per-slot bitmap (cost grows with guest size) or a per-vCPU dirty ring (cost grows with pages dirtied, and a full ring throttles the vCPU doing the dirtying).</details>
4. Which story answers "a time you disagreed with your manager", and what's its number?
   <details><summary>Check</summary>Usually the disagreement-with-data story. If you can't say its number, the story isn't ready.</details>
5. What are the four steps of "now 100x"?
   <details><summary>Answer</summary>Quantify the new load, name what breaks first, change one component and state its cost, recheck failure modes.</details>
6. In a chat design, how do you stop a retried send from creating a duplicate?
   <details><summary>Answer</summary>A client-generated message ID used as an idempotency key; the server drops a second message with the same ID.</details>
7. A worker holding a lease freezes, its lease expires, and another worker takes the job. What stops the first worker from overwriting the result when it wakes up?
   <details><summary>Answer</summary>A fencing token: each new lease carries a higher number, storage remembers the highest it has seen, and it rejects the old worker's write because its token is lower.</details>
8. Why does precopy sometimes never finish, and what is the cheapest fix?
   <details><summary>Answer</summary>The guest dirties pages faster than the network sends them, so the remaining set stops shrinking. Throttle the vCPUs (auto-converge) until the dirty rate drops below the send rate.</details>
9. A metrics system runs out of memory after someone adds a `user_id` label. Why?
   <details><summary>Answer</summary>Cardinality: each distinct label combination is a separate series with its own memory and index entries, so one label with millions of values creates millions of series.</details>
10. Fan-out on write or on read for a 500,000-member channel?
    <details><summary>Answer</summary>Not pure fan-out on write: that's 500,000 writes per message. Push to the members connected now and let the rest fetch on read when they open the channel.</details>
