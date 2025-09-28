/** This file is derived from source code for the Nachos
   instructional operating system.  The Nachos copyright notice
   is reproduced in full below. */

/** Copyright (c) 1992-1996 The Regents of the University of California.
   All rights reserved.

   Permission to use, copy, modify, and distribute this software
   and its documentation for any purpose, without fee, and
   without written agreement is hereby granted, provided that the
   above copyright notice and the following two paragraphs appear
   in all copies of this software.

   IN NO EVENT SHALL THE UNIVERSITY OF CALIFORNIA BE LIABLE TO
   ANY PARTY FOR DIRECT, INDIRECT, SPECIAL, INCIDENTAL, OR
   CONSEQUENTIAL DAMAGES ARISING OUT OF THE USE OF THIS SOFTWARE
   AND ITS DOCUMENTATION, EVEN IF THE UNIVERSITY OF CALIFORNIA
   HAS BEEN ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

   THE UNIVERSITY OF CALIFORNIA SPECIFICALLY DISCLAIMS ANY
   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
   WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
   PURPOSE.  THE SOFTWARE PROVIDED HEREUNDER IS ON AN "AS IS"
   BASIS, AND THE UNIVERSITY OF CALIFORNIA HAS NO OBLIGATION TO
   PROVIDE MAINTENANCE, SUPPORT, UPDATES, ENHANCEMENTS, OR
   MODIFICATIONS.
*/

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

/* ========== SEMAPHORE IMPLEMENTATION ========== */

/** Initialize semaphore to given value.
   A semaphore is a nonnegative integer with two atomic operations:
   - down/P: wait for value to become positive, then decrement
   - up/V: increment value (and wake one waiting thread) */
void
sema_init (struct semaphore *sema, unsigned value) 
{
    ASSERT (sema != NULL);
    
    sema->value = value;
    list_init (&sema->waiters);
}

/** Try to decrement semaphore without blocking.
   Returns true if successful, false if would block.
   Can be called from interrupt handlers. */
bool
sema_try_down (struct semaphore *sema) 
{
    enum intr_level old_level;
    bool success;
    
    ASSERT (sema != NULL);
    
    old_level = intr_disable ();
    if (sema->value > 0) 
    {
        sema->value--;
        success = true; 
    }
    else
    {
        success = false;
    }
    intr_set_level (old_level);
    
    return success;
}

/** P/down operation on semaphore.
   Waits for value to become positive, then atomically decrements.
   May sleep, so must not be called in interrupt handler. */
void
sema_down (struct semaphore *sema) 
{
    enum intr_level old_level;
    
    ASSERT (sema != NULL);
    ASSERT (!intr_context ());
    
    old_level = intr_disable ();
    while (sema->value == 0) 
    {
        /* PRIORITY SCHEDULING: Insert waiter in priority order */
        list_insert_ordered (&sema->waiters, 
                            &thread_current ()->elem, 
                            thread_priority_compare, 
                            NULL);
        thread_block ();
    }
    sema->value--;
    intr_set_level (old_level);
}

/** V/up operation on semaphore.
   Increments value and wakes one waiting thread.
   Can be called from interrupt handlers. */
void
sema_up (struct semaphore *sema) 
{
    enum intr_level old_level;
    
    ASSERT (sema != NULL);
    
    old_level = intr_disable ();
    if (!list_empty (&sema->waiters)) 
    {
        thread_unblock (list_entry (list_pop_front (&sema->waiters),
                                   struct thread, elem));
    }
    sema->value++;
    intr_set_level (old_level);
}

/* ========== LOCK IMPLEMENTATION ========== */

/** Initialize a lock.
   A lock is a binary semaphore with ownership - only the thread
   that acquires it can release it. Not recursive. */
void
lock_init (struct lock *lock)
{
    ASSERT (lock != NULL);
    
    lock->holder = NULL;
    sema_init (&lock->semaphore, 1);
}

/** Try to acquire lock without blocking.
   Returns true if successful, false if would block.
   Can be called from interrupt handlers. */
bool
lock_try_acquire (struct lock *lock)
{
    bool success;
    
    ASSERT (lock != NULL);
    ASSERT (!lock_held_by_current_thread (lock));
    
    success = sema_try_down (&lock->semaphore);
    if (success)
    {
        lock->holder = thread_current ();
    }
    return success;
}

/** Acquire a lock, blocking as needed.
    Handles recursive priority donation across lock chains.
    Not permitted in interrupt context. */
void lock_acquire(struct lock *lock)
{
    struct thread *current = thread_current();
    struct thread *next_holder;

    ASSERT(lock);
    ASSERT(!intr_context());
    ASSERT(!lock_held_by_current_thread(lock));

    // If lock is busy, initiate priority handoff up the waiting chain
    if (lock->holder)
    {
        current->waiting_on_lock = lock;
        next_holder = lock->holder;

        // Pass priority up the chain recursively
        for (;;)
        {
            if (next_holder->priority < current->priority)
            {
                next_holder->priority = current->priority;
                // Step up the chain if lock waiting, otherwise exit
                next_holder = next_holder->waiting_on_lock ?
                              next_holder->waiting_on_lock->holder : NULL;
                if (!next_holder) break;
            }
            else
            {
                break; // If donation isn't needed, exit chain
            }
        }
    }

    // Semaphore: acquire lock now available
    sema_down(&lock->semaphore);

    // Clean up after acquiring lock
    current->waiting_on_lock = NULL;
    lock->holder = current;
    list_push_back(&current->locks_held, &lock->elem);
}


// Helper to determine the highest priority among waiters for a set of locks
int get_highest_waiter_priority(struct thread *th)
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
}

// Helper to update the thread's priority
void update_thread_priority_after_release(struct thread *th)
{
    th->priority = get_highest_waiter_priority(th);
}

/** Release ownership of lock and recalculate priority.
    Should not be in interrupt context. */
void lock_release(struct lock *lock)
{
    struct thread *current = thread_current();

    ASSERT(lock);
    ASSERT(lock_held_by_current_thread(lock));

    // Remove this lock from current thread’s held set
    list_remove(&lock->elem);

    // Update effective priority using helpers
    update_thread_priority_after_release(current);

    // Relinquish lock and wake any waiters
    lock->holder = NULL;
    sema_up(&lock->semaphore);

    // Reschedule if necessary after priority change
    thread_yield_if_needed();
}


/** Check if current thread holds the given lock.
   Testing if another thread holds a lock would be racy. */
bool
lock_held_by_current_thread (const struct lock *lock) 
{
    ASSERT (lock != NULL);
    
    return lock->holder == thread_current ();
}

/* ========== CONDITION VARIABLE IMPLEMENTATION ========== */

/** Initialize condition variable.
   Allows signaling between threads cooperating on a condition. */
void
cond_init (struct condition *cond)
{
    ASSERT (cond != NULL);
    
    list_init (&cond->waiters);
}

/** Wait on condition variable.
   Atomically releases lock and waits for signal.
   Reacquires lock before returning.
   Mesa-style monitor (not Hoare-style). */
void
cond_wait (struct condition *cond, struct lock *lock) 
{
    struct semaphore_elem waiter;
    
    ASSERT (cond != NULL);
    ASSERT (lock != NULL);
    ASSERT (!intr_context ());
    ASSERT (lock_held_by_current_thread (lock));
    
    /* Create a semaphore for this waiter */
    sema_init (&waiter.semaphore, 0);
    list_push_back (&cond->waiters, &waiter.elem);
    
    /* Release lock and wait */
    lock_release (lock);
    sema_down (&waiter.semaphore);
    
    /* Reacquire lock before returning */
    lock_acquire (lock);
}

/** Signal one thread waiting on condition variable.
   Lock must be held when calling this function. */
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

/** Wake all threads waiting on condition variable.
   Lock must be held when calling this function. */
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