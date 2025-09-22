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

/** Acquire lock, blocking if necessary.
   Implements priority donation.
   Must not be called in interrupt handler. */
void
lock_acquire (struct lock *lock)
{
    struct thread *cur = thread_current ();
    struct thread *holder;
    
    ASSERT (lock != NULL);
    ASSERT (!intr_context ());
    ASSERT (!lock_held_by_current_thread (lock));
    
    /* PRIORITY DONATION: If lock is held, donate our priority */
    if (lock->holder != NULL)
    {
        cur->waiting_on_lock = lock;
        holder = lock->holder;
        
        /* Recursively donate priority up the chain */
        while (holder)
        {
            if (holder->priority < cur->priority)
            {
                holder->priority = cur->priority;
                /* Follow the chain if holder is also waiting */
                holder = holder->waiting_on_lock ? 
                        holder->waiting_on_lock->holder : NULL;
            }
            else
            {
                break; /* No need to continue if priority is already high enough */
            }
        }
    }
    
    /* Actually acquire the lock */
    sema_down (&lock->semaphore);
    
    /* Update bookkeeping after acquiring lock */
    cur->waiting_on_lock = NULL;
    lock->holder = cur;
    list_push_back (&cur->locks_held, &lock->elem);
}

/** Release lock held by current thread.
   Recalculates priority after releasing.
   Cannot be called in interrupt handler. */
void
lock_release (struct lock *lock) 
{
    struct thread *cur = thread_current ();
    int max_priority;
    
    ASSERT (lock != NULL);
    ASSERT (lock_held_by_current_thread (lock));
    
    /* Remove lock from list of held locks */
    list_remove (&lock->elem);
    
    /* PRIORITY DONATION: Recalculate thread's priority */
    max_priority = cur->base_priority;
    
    /* Check if we're still holding locks with waiting threads */
    if (!list_empty(&cur->locks_held))
    {
        struct list_elem *e = list_front(&cur->locks_held);
        struct lock *highest_lock = list_entry(e, struct lock, elem);
        
        /* Find highest priority among waiters on our remaining locks */
        if (!list_empty(&highest_lock->semaphore.waiters))
        {
            struct thread *highest_waiter = list_entry(
                list_front(&highest_lock->semaphore.waiters), 
                struct thread, elem);
            
            if (highest_waiter->priority > max_priority)
            {
                max_priority = highest_waiter->priority;
            }
        }
    }
    
    /* Update our priority */
    cur->priority = max_priority;
    
    /* Release the lock */
    lock->holder = NULL;  
    sema_up (&lock->semaphore);
    
    /* Yield if necessary after priority change */
    thread_yield_if_needed ();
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