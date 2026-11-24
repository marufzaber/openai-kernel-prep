# Chapter 15: OpenAI question bank: system design and behavioral

OpenAI's general software loops ask cloud-scale design questions and then push on scale. If the Consumer Devices loop uses device prompts instead, Chapter 12 is your preparation. If it uses the general loop, this chapter is. Ask the recruiter which one applies.

## 15.1 Reported prompts

| Prompt | Reported follow-ups | Source |
| --- | --- | --- |
| Design Slack or another high-scale chat app | 100x and 1000x users, presence, global users | [Aced](https://www.aced.io/guides/openai-software-engineer-interview), [Exponent](https://www.tryexponent.com/blog/openai-system-design-interview) |
| Design a ChatGPT-like chat application | Streaming, scale | Aced |
| Design the OpenAI Playground | UI wireframes, API layer, schema for threads and messages | Aced, Exponent |
| Design a job scheduler | Distributed execution, fault tolerance | Aced, Exponent |
| Design a payment-processing system | Retries, idempotency, failure recovery | Aced |
| Design a streaming platform | Rapid growth, varying frame rates, global distribution | Aced, Exponent |
| Design a GPU scheduling system using credits | Related to the credit-calculator coding question | [IGotAnOffer](https://igotanoffer.com/en/advice/openai-interview-questions) |

What interviewers are reported to grade: finding the bottleneck as scale grows, production correctness (idempotency, retries, recovery), depth on any technology you name, and designing the whole stack from UI sketch to storage schema. They won't tell you where to focus, so confirm scope early.

## 15.2 Outline: chat system

- **Requirements:** direct and channel messages, real-time delivery, history, presence, several devices per user. State an example scale, such as 10 million daily users and 100,000 messages a second at peak.
- **API:** a WebSocket per device for pushes. A request API for sending and for paging history. Each send carries a client-generated ID so a retry can't create a duplicate.
- **Storage:** messages partitioned by channel and ordered by a per-channel sequence number. Separate tables for membership and for each user's read position.
- **Send path:** gateway, then a message service that assigns the sequence number and persists the message, then a publish to a log partitioned by channel. Gateways that hold connections for the channel's online members push it out.
- **Ordering:** one writer per channel partition assigns sequence numbers. Clients order by sequence and drop duplicates by message ID.
- **Offline devices:** on reconnect, a device asks for everything after its last sequence number. A push notification covers the gap.
- **Presence:** heartbeats with a time-to-live in an in-memory store. Deliver presence only to users who are looking at it.
- **At 100x:** very large channels can't be fanned out on write, so push only to connected members and let the rest fetch. Shard gateways by region. Give each workspace a home region and replicate asynchronously.
- **Failures:** a gateway crash means clients reconnect and resync by sequence number. When the log lags, degrade typing indicators and presence before messages.
- **ChatGPT variant:** add token streaming from the model over a server-sent stream, cancellation, per-user rate limits, and a queue with backpressure in front of the model servers.

## 15.3 Outline: job scheduler

- **Requirements:** one-off and recurring jobs, at-least-once execution, retries with backoff, priorities, visibility into state.
- **Storage:** a strongly consistent jobs table: ID, schedule, payload, state, next run time, attempt count, lease owner, lease expiry. Index it by state and next run time.
- **Components:** an API; schedulers that find due jobs and enqueue them; a queue; workers that take a job under a **lease**, extend the lease with heartbeats, and acknowledge on completion.
- **Correctness:** exactly-once execution can't be guaranteed across failures. Deliver at least once and require jobs to be idempotent, keyed by a run ID. Give each lease a fencing token so a worker whose lease expired can't commit a stale result.
- **Failures:** a dead worker's lease expires and the job is retried. Schedulers own shards of the job space through leases too, so another takes over. Jobs that keep failing go to a dead-letter queue after a maximum number of attempts.
- **At 100x:** shard by job ID, add jitter so jobs don't all fire on the hour, and separate queues per tenant so one customer can't starve the others.

## 15.4 Outline: credits, payments and GPU scheduling

- **Ledger:** an append-only table of entries (grant, hold, capture, release, expire). The balance is the sum. Never update a balance in place.
- **Idempotency:** every request carries a unique key with a uniqueness constraint in the ledger, so a retried request has no second effect.
- **Two phases:** place a hold when a job starts, capture the real usage when it ends, and release the remainder. A reconciliation job expires holds whose owner disappeared.
- **Consistency:** serialize writes per account. Balance checks on the write path read the authoritative store, not a cache.
- **Scheduling:** a queue per organization. Admission places the credit hold. Fair sharing between organizations, priorities, and preemption with job checkpoints. Pack jobs onto GPUs to limit fragmentation.
- **Failure recovery:** a crash between hold and capture is repaired by reconciliation. A crash after capture but before the reply is safe, because the retry carries the same idempotency key.
- The coding question in section 13.5 is the in-memory core of this ledger.

## 15.5 Handling the "now 100x" follow-up

Answer in this order every time:

1. **Quantify** the new load: requests per second, storage per day, concurrent connections.
2. **Name what breaks first**, which is usually a single writer, a hot key, or the number of connections per machine.
3. **Change one component** to fix it: partition, replicate, cache, or queue. Say what the change costs.
4. **Recheck the failure modes**, since partitioning adds new ones such as rebalancing and cross-partition operations.

## 15.6 Behavioral and project questions

Reported questions ([Aced](https://www.aced.io/guides/openai-software-engineer-interview)):

- What draws you to OpenAI's mission, and why OpenAI and not another AI lab?
- How could AI go wrong, and what part do engineers play in preventing it?
- Tell me about a conflict with a coworker or stakeholder.
- Tell me about a time you disagreed with your manager.
- Tell me about working with a non-engineering function, such as legal.

For the project deep dive, reported probes are: did you own it end to end, how long did it take, what were the hard technical problems, who did you work with, and what would you do differently. Prepare more detail and more trade-offs than your slides show, because interviewers push past the prepared material.

For the AI question, have a specific, sincere view. For this team a natural one is about devices: an assistant with a microphone and access to personal data needs strong isolation, on-device privacy defaults and verifiable updates, which is the work in Chapters 8 and 12.
