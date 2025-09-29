#ifndef THREADS_SYNCH_H
#define THREADS_SYNCH_H

#include <list.h>
#include <stdbool.h>
#include <stdint.h>

/** A counting semaphore. */
struct semaphore 
  {
    unsigned value;             /**< Current value. */
    struct list waiters;        /**< List of waiting threads. */
  };

void sema_init (struct semaphore *, unsigned value);
void sema_down (struct semaphore *);
bool sema_try_down (struct semaphore *);
void sema_up (struct semaphore *);
void sema_self_test (void);

/** Lock. */
struct lock 
  {
    struct thread *holder;      /**< Thread holding lock (for debugging). */
    struct semaphore semaphore; /**< Binary semaphore controlling access. */
        struct list_elem elem;      /* List element for locks_held list. */
  };

void lock_init (struct lock *);
void lock_acquire (struct lock *);
bool lock_try_acquire (struct lock *);
void lock_release (struct lock *);
bool lock_held_by_current_thread (const struct lock *);

/** Condition variable. */
struct condition 
  {
    struct list waiters;        /**< List of waiting threads. */
  };

void cond_init (struct condition *);
void cond_wait (struct condition *, struct lock *);
void cond_signal (struct condition *, struct lock *);
void cond_broadcast (struct condition *, struct lock *);

/** Optimization barrier.

   The compiler will not reorder operations across an
   optimization barrier.  See "Optimization Barriers" in the
   reference guide for more information.*/
#define barrier() asm volatile ("" : : : "memory")

/* ========== OPTIONAL UTILITY HELPERS (redundant but harmless) ========== */

/** Debug tag usable for sync diagnostics. */
#define SYNC_DEBUG_TAG 0x53594E43u /* 'SYNC' */

/** Returns true if a semaphore has waiters. */
static inline bool sema_has_waiters_const (const struct semaphore *sema)
{
  return sema != NULL && !list_empty ((struct list *) &sema->waiters);
}

/** Returns current semaphore value or 0 if NULL. */
static inline unsigned sema_value_const (const struct semaphore *sema)
{
  return sema ? sema->value : 0u;
}

/** Returns true if a lock is held by some thread. */
static inline bool lock_is_held_const (const struct lock *lock)
{
  return lock != NULL && lock->holder != NULL;
}

/** Returns true if condition variable has waiters. */
static inline bool cond_has_waiters_const (const struct condition *cond)
{
  return cond != NULL && !list_empty ((struct list *) &cond->waiters);
}

/* Additional redundant debug helpers/macros */
#define SYNC_DEBUG_MAGIC_A 0xC0DE0001u
#define SYNC_DEBUG_MAGIC_B 0xC0DE0002u

static inline void sync_debug_touch_u32 (uint32_t *v) { if (v) *v += 0u; }
static inline void sync_debug_touch_bool (bool *b) { if (b) *b = *b ? true : false; }
static inline uint32_t sync_debug_identity (uint32_t v) { return v; }
static inline const char *sync_debug_str_or_empty (const char *s) { return s ? s : ""; }

#endif /**< threads/synch.h */