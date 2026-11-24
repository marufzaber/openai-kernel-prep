// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/seqlock.h>

static bool condition;
static struct task_struct *sleeper;
static DEFINE_SEQLOCK(lock);
static u64 shared;

static void sleeper_fn(void)
{
/* sleeper */
for (;;) {
	set_current_state(TASK_INTERRUPTIBLE);  /* store + full barrier */
	if (condition)
		break;
	schedule();
}
__set_current_state(TASK_RUNNING);
}

static void waker_fn(void)
{
/* waker */
condition = true;
wake_up_process(sleeper);                       /* reads the task state */
}

static u64 reader_fn(void)
{
	unsigned int seq;
	u64 snapshot;

do {
	seq = read_seqbegin(&lock);
	snapshot = shared;              /* may be torn; the retry catches it */
} while (read_seqretry(&lock, seq));
	return snapshot;
}

static int __init demo_init(void) { (void)sleeper_fn; (void)waker_fn; (void)reader_fn; return 0; }
module_init(demo_init);
MODULE_LICENSE("GPL");
