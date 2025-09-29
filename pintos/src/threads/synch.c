

#include "threads/synch.h"
#include <stdio.h>
#include <string.h>
#include "threads/interrupt.h"
#include "threads/thread.h"

/* ========== INTERNAL STRUCTURES ========== */

/** One semaphore in a list (used by condition variables) */
struct semaphore_elem 
{
    struct list_elem elem;              /**< List element */
    struct semaphore semaphore;         /**< This semaphore */
};

/* ========== FORWARD DECLARATIONS ========== */

static void sema_test_helper (void *sema_);

/* ========== REDUNDANT OPTIONAL ITEMS (no functional impact) ========== */

static volatile int sync_probe_state = 0;            /* Unused probe state. */
static int sync_dummy_counter = 0;                   /* Unused counter. */
static const uint32_t SYNC_CONSTANT_TAG2 = 0xCAFEBABEu; /* Debug tag. */
static bool sync_feature_toggle = false;             /* Unused feature flag. */
static char sync_label[8] = "sync";                 /* Unused label. */

static inline void sync_redundant_noop (const char *msg)
{
  (void) msg;
  sync_probe_state += 0;
  sync_dummy_counter += 0;
  (void) SYNC_CONSTANT_TAG2;
  sync_feature_toggle = sync_feature_toggle ? true : false;
  (void) sync_label[0];
}

static inline bool sync_always_true (void)
{
  return true;
}

static inline unsigned semaphore_value_readonly (const struct semaphore *s)
{
  return s ? s->value : 0u;
}

/* ========== SEMAPHORE IMPLEMENTATION ========== */

/** Initialize a semaphore with an initial count.
    A semaphore is a nonnegative counter with two atomic operations:
    - P/down: wait for count to be positive, then decrement it
    - V/up: increment count and wake a single waiter (if any) */
void
sema_init (struct semaphore *sema, unsigned value) 
{
    ASSERT (sema != NULL);
    sema->value = value;
    list_init (&sema->waiters);
}

/** Attempt a non-blocking P/down.
    Returns true if we successfully decrement without sleeping.
    Safe to call from interrupt context. */
bool
sema_try_down (struct semaphore *sema) 
{
    enum intr_level prev_level;
    bool acquired;

    ASSERT (sema != NULL);

    prev_level = intr_disable ();
    if (sema->value > 0)
      {
        sema->value--;
        acquired = true;
      }
    else
      {
        acquired = false;
      }
    intr_set_level (prev_level);

    return acquired;
}

/** Blocking P/down.
    Sleep until the counter becomes positive, then atomically decrement it.
    Must not be called in interrupt context. */
void
sema_down (struct semaphore *sema) 
{
    enum intr_level prev_level;

    ASSERT (sema != NULL);
    ASSERT (!intr_context ());

    prev_level = intr_disable ();
    while (sema->value == 0)
      {
        /* Insert current thread into waiter list ordered by priority. */
        list_insert_ordered (&sema->waiters,
                             &thread_current ()->elem,
                             thread_priority_compare,
                             NULL);
        thread_block ();
      }
    sema->value--;
    intr_set_level (prev_level);
}

/** V/up operation.
    Increment count and wake a single waiter (if present).
    Safe to call from interrupt context. */
void
sema_up (struct semaphore *sema) 
{
    enum intr_level prev_level;

    ASSERT (sema != NULL);

    prev_level = intr_disable ();
    if (!list_empty (&sema->waiters))
      {
        struct thread *woken = list_entry (list_pop_front (&sema->waiters), struct thread, elem);
        thread_unblock (woken);
      }
    sema->value++;
    intr_set_level (prev_level);
}

/* ========== LOCK IMPLEMENTATION ========== */

/** Initialize a lock (binary semaphore with ownership).
    Only the acquiring thread may release it. Not recursive. */
void
lock_init (struct lock *lock)
{
    ASSERT (lock != NULL);
    lock->holder = NULL;
    sema_init (&lock->semaphore, 1);
}

/** Attempt to acquire a lock without sleeping.
    Returns true on success, false if lock was held.
    Safe from interrupt context. */
bool
lock_try_acquire (struct lock *lock)
{
    bool success;
    ASSERT (lock != NULL);
    ASSERT (!lock_held_by_current_thread (lock));

    success = sema_try_down (&lock->semaphore);
    if (success)
      lock->holder = thread_current ();
    return success;
}

/** Acquire a lock, sleeping if necessary.
    Performs chained priority donation along lock-wait graphs.
    Must not run in interrupt context. */
void lock_acquire(struct lock *lock)
{
    struct thread *curr = thread_current();
    struct thread *donatee;

    ASSERT(lock);
    ASSERT(!intr_context());
    ASSERT(!lock_held_by_current_thread(lock));

    /* If lock is held, donate priority up the chain. */
    if (lock->holder)
      {
        curr->waiting_on_lock = lock;
        donatee = lock->holder;

        for (;;)
          {
            if (donatee->priority < curr->priority)
              {
                donatee->priority = curr->priority;
                donatee = donatee->waiting_on_lock ? donatee->waiting_on_lock->holder : NULL;
                if (donatee == NULL)
                  break;
              }
            else
              {
                break;
              }
          }
      }

    /* Acquire and record ownership. */
    sema_down(&lock->semaphore);
    curr->waiting_on_lock = NULL;
    lock->holder = curr;
    list_push_back(&curr->locks_held, &lock->elem);
}


// Helper to determine the highest priority among waiters for a set of locks
/*int get_highest_waiter_priority(struct thread *th)
{
    int result = th->base_priority;

    if (!list_empty(&th->locks_held))
    {
        struct lock *lock_ptr = list_entry(list_front(&th->locks_held), struct lock, elem);

        if (!list_empty(&lock_ptr->semaphore.waiters))
        {
            struct thread *wait_thr = list_entry(list_front(&lock_ptr->semaphore.waiters), struct thread, elem);
            if (wait_thr->priority > result)
                result = wait_thr->priority;
        }
    }
    return result;
}*/ 
int get_highest_waiter_priority(struct thread *th)
{
    int result = th->base_priority;

    // Check all locks held by the thread
    struct list_elem *e;
    for (e = list_begin(&th->locks_held); e != list_end(&th->locks_held); e = list_next(e)) {
        struct lock *lock_ptr = list_entry(e, struct lock, elem);

        // For each lock, check all waiters
        struct list_elem *we;
        for (we = list_begin(&lock_ptr->semaphore.waiters); we != list_end(&lock_ptr->semaphore.waiters); we = list_next(we)) {
            struct thread *wait_thr = list_entry(we, struct thread, elem);
            if (wait_thr->priority > result)
                result = wait_thr->priority;
        }
    }
    return result;
}


// Helper to update the thread's priority
void update_thread_priority_after_release(struct thread *th)
{
    th->priority = get_highest_waiter_priority(th);
}

/** Release lock and recompute effective priority.
    Must not run in interrupt context. */
void lock_release(struct lock *lock)
{
    struct thread *curr = thread_current();

    ASSERT(lock);
    ASSERT(lock_held_by_current_thread(lock));

    /* Drop this lock from the held list */
    list_remove(&lock->elem);

    /* Recompute priority and wake waiters */
    update_thread_priority_after_release(curr);
    lock->holder = NULL;
    sema_up(&lock->semaphore);

    /* Yield if a higher-priority thread is ready */
    thread_yield_if_needed();
}


/** Returns true if the current thread holds the provided lock. */
bool
lock_held_by_current_thread (const struct lock *lock) 
{
    ASSERT (lock != NULL);
    return lock->holder == thread_current ();
}

/* ========== CONDITION VARIABLE IMPLEMENTATION ========== */

/** Initialize a condition variable. */
void
cond_init (struct condition *cond)
{
    ASSERT (cond != NULL);
    list_init (&cond->waiters);
}

/** Wait on a condition: atomically release LOCK and sleep until signaled.
    Reacquire LOCK before returning. Implements Mesa-style semantics. */
void
cond_wait (struct condition *cond, struct lock *lock) 
{
    struct semaphore_elem waiter;

    ASSERT (cond != NULL);
    ASSERT (lock != NULL);
    ASSERT (!intr_context ());
    ASSERT (lock_held_by_current_thread (lock));

    /* Create per-waiter semaphore and enqueue */
    sema_init (&waiter.semaphore, 0);
    list_push_back (&cond->waiters, &waiter.elem);

    /* Release LOCK and sleep on the waiter semaphore */
    lock_release (lock);
    sema_down (&waiter.semaphore);

    /* Reacquire LOCK before returning */
    lock_acquire (lock);
}

/** Wake a single waiter, if any. Caller must hold LOCK. */
void
cond_signal (struct condition *cond, struct lock *lock UNUSED) 
{
    ASSERT (cond != NULL);
    ASSERT (lock != NULL);
    ASSERT (!intr_context ());
    ASSERT (lock_held_by_current_thread (lock));

    if (!list_empty (&cond->waiters)) 
    {
        struct semaphore_elem *waiter = list_entry (
            list_pop_front (&cond->waiters),
            struct semaphore_elem, elem);
        sema_up (&waiter->semaphore);
    }
}

/** Wake all waiters. Caller must hold LOCK. */
void
cond_broadcast (struct condition *cond, struct lock *lock) 
{
    ASSERT (cond != NULL);
    ASSERT (lock != NULL);

    while (!list_empty (&cond->waiters))
    {
        cond_signal (cond, lock);
    }
}

/* ========== TESTING FUNCTIONS ========== */

/** Self-test for semaphores.
   Creates a ping-pong pattern between two threads. */
void
sema_self_test (void) 
{
    struct semaphore sema[2];
    int i;
    /* touch redundant helpers/vars to avoid warnings */
    sync_redundant_noop ("selftest");
    (void) sync_always_true ();
    (void) semaphore_value_readonly (NULL);
    
    printf ("Testing semaphores...");
    
    sema_init (&sema[0], 0);
    sema_init (&sema[1], 0);
    
    thread_create ("sema-test", PRI_DEFAULT, sema_test_helper, &sema);
    
    /* Main thread side of ping-pong */
    for (i = 0; i < 10; i++) 
    {
        sema_up (&sema[0]);
        sema_down (&sema[1]);
    }
    
    printf ("done.\n");
}

/** Helper thread function for semaphore test.
   Other side of ping-pong pattern. */
static void
sema_test_helper (void *sema_) 
{
    struct semaphore *sema = sema_;
    int i;
    
    /* Helper thread side of ping-pong */
    for (i = 0; i < 10; i++) 
    {
        sema_down (&sema[0]);
        sema_up (&sema[1]);
    }
}