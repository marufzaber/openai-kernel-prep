// SPDX-License-Identifier: GPL-2.0
#include <linux/hashtable.h>
#include <linux/interrupt.h>
#include <linux/kref.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

/* ---- 1. RCU-protected pointer: lock-free readers, serialized updaters ---- */
struct cfg {
	int threshold;
	struct rcu_head rcu;
};

static struct cfg __rcu *cur_cfg;
static DEFINE_SPINLOCK(cfg_lock);              /* serializes updaters only */

int cfg_threshold(void)
{
	struct cfg *c;
	int v;

	rcu_read_lock();                        /* no sleeping until unlock */
	c = rcu_dereference(cur_cfg);
	v = c ? c->threshold : 0;
	rcu_read_unlock();                      /* c must not be used after this */
	return v;
}

int cfg_update(int threshold)
{
	struct cfg *new, *old;

	new = kmalloc(sizeof(*new), GFP_KERNEL);
	if (!new)
		return -ENOMEM;
	new->threshold = threshold;             /* initialize fully, then publish */

	spin_lock(&cfg_lock);
	old = rcu_dereference_protected(cur_cfg, lockdep_is_held(&cfg_lock));
	rcu_assign_pointer(cur_cfg, new);       /* readers now see old or new */
	spin_unlock(&cfg_lock);

	if (old)
		kfree_rcu(old, rcu);            /* free after a grace period */
	return 0;
}

/* ---- 2. Lookup that races with the final put: kref_get_unless_zero ---- */
struct session {
	u32 id;
	struct kref ref;
	struct hlist_node node;
	struct rcu_head rcu;
};

static DEFINE_HASHTABLE(sessions, 6);
static DEFINE_SPINLOCK(sessions_lock);

static void session_release(struct kref *ref)
{
	struct session *s = container_of(ref, struct session, ref);

	spin_lock(&sessions_lock);
	hash_del_rcu(&s->node);                 /* new lookups can't find it */
	spin_unlock(&sessions_lock);
	kfree_rcu(s, rcu);                      /* current RCU readers finish first */
}

struct session *session_get(u32 id)
{
	struct session *s;

	rcu_read_lock();
	hash_for_each_possible_rcu(sessions, s, node, id) {
		/* The object may be on its way out: only take a live reference. */
		if (s->id == id && kref_get_unless_zero(&s->ref)) {
			rcu_read_unlock();
			return s;
		}
	}
	rcu_read_unlock();
	return NULL;
}

void session_put(struct session *s)
{
	kref_put(&s->ref, session_release);
}

/* ---- 3. Data shared with a hard IRQ handler: spin_lock_irqsave ---- */
struct stats {
	spinlock_t lock;
	u64 events;
};

static struct stats st = { .lock = __SPIN_LOCK_UNLOCKED(st.lock) };

static irqreturn_t demo_irq(int irq, void *data)
{
	spin_lock(&st.lock);                    /* IRQs are already off here */
	st.events++;
	spin_unlock(&st.lock);
	return IRQ_HANDLED;
}

u64 stats_read_and_clear(void)                  /* process context */
{
	unsigned long flags;
	u64 v;

	/* Without irqsave, the IRQ could fire on this CPU and deadlock. */
	spin_lock_irqsave(&st.lock, flags);
	v = st.events;
	st.events = 0;
	spin_unlock_irqrestore(&st.lock, flags);
	return v;
}

static int __init demo_init(void)
{
	(void)demo_irq;
	return cfg_update(1);
}
module_init(demo_init);
MODULE_LICENSE("GPL");
