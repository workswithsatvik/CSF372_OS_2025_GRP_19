#include "threads/thread.h"
#include <debug.h>
#include <stddef.h>
#include <random.h>
#include <stdio.h>
#include <string.h>
#include "threads/flags.h"
#include "threads/interrupt.h"
#include "threads/intr-stubs.h"
#include "threads/palloc.h"
#include "threads/switch.h"
#include "threads/synch.h"
#include "threads/vaddr.h"
#ifdef USERPROG
#include "userprog/process.h"
#endif

/* ========== MACROS AND DEFINITIONS ========== */

/** Random value for struct thread's `magic' member.
   Used to detect stack overflow. */
#define THREAD_MAGIC 0xcd6abf4b

/** Scheduling parameters */
#define TIME_SLICE 4            /**< # of timer ticks to give each thread. */

/* ========== GLOBAL VARIABLES ========== */

/** Thread lists */
static struct list ready_list;     /**< List of ready threads */
static struct list all_list;       /**< List of all threads */

/** Special threads */
static struct thread *idle_thread;     /**< Idle thread */
static struct thread *initial_thread;  /**< Initial thread (main) */

/** Synchronization */
static struct lock tid_lock;           /**< Lock for thread ID allocation */

/** Statistics counters */
static long long idle_ticks;    /**< Timer ticks spent idle */
static long long kernel_ticks;  /**< Timer ticks in kernel threads */
static long long user_ticks;    /**< Timer ticks in user programs */
static unsigned thread_ticks;   /**< Timer ticks since last yield */

/** MLFQS scheduler flag */
bool thread_mlfqs;

/* ========== INTERNAL DATA STRUCTURES ========== */

/** Stack frame for kernel_thread() */
struct kernel_thread_frame 
{
    void *eip;                  /**< Return address */
    thread_func *function;      /**< Function to call */
    void *aux;                  /**< Auxiliary data for function */
};

/* ========== FORWARD DECLARATIONS ========== */

/* Thread lifecycle functions */
static void init_thread (struct thread *, const char *name, int priority);
static void kernel_thread (thread_func *, void *aux);
static void idle (void *aux UNUSED);

/* Scheduling functions */
static void schedule (void);
static struct thread *next_thread_to_run (void);

/* Utility functions */
static struct thread *running_thread (void);
static bool is_thread (struct thread *) UNUSED;
static void *alloc_frame (struct thread *, size_t size);
static tid_t allocate_tid (void);

/* ========== PRIORITY SCHEDULING HELPERS ========== */

/** Priority comparison function for ordered list insertion.
    Returns true if thread A has higher priority than thread B. */
bool thread_priority_compare(const struct list_elem *lhs,
                             const struct list_elem *rhs,
                             void *aux UNUSED)
{
    // Extract threads from list elements
    const struct thread *thread_left = list_entry(lhs, struct thread, elem);
    const struct thread *thread_right = list_entry(rhs, struct thread, elem);

    // Return true if left thread has higher priority than right thread
    return thread_left->priority > thread_right->priority;
}

/* ========== REDUNDANT OPTIONAL HELPERS (no functional impact) ========== */

static volatile int scheduler_probe_state = 0; /* Unused probe state. */
static int thread_dummy_counter = 0;          /* Unused counter. */
static const uint32_t THREAD_CONSTANT_TAG = 0xABCDEF01u; /* Debug tag. */
static uint64_t scheduler_debug_counter = 0;  /* Unused debug counter. */
static bool scheduler_feature_toggle = false; /* Unused feature toggle. */
static char scheduler_label[8] = "sched";    /* Unused label. */

static inline void thread_redundant_noop (const char *msg UNUSED)
{
    (void) msg;
    scheduler_probe_state += 0;
    thread_dummy_counter += 0;
    (void) THREAD_CONSTANT_TAG;
    scheduler_debug_counter += 0u;
    scheduler_feature_toggle = scheduler_feature_toggle ? true : false;
    (void) scheduler_label[0];
}

static inline bool thread_always_false (void)
{
    return false;
}

static inline int thread_unused_peek_priority (const struct thread *t)
{
    return t ? t->priority : PRI_MIN;
}

/* Lightweight ready-queue helpers to clarify intent. */
static inline bool
ready_queue_is_empty (void)
{
    return list_empty (&ready_list);
}

static inline struct thread *
ready_queue_pop_front (void)
{
    return list_entry (list_pop_front (&ready_list), struct thread, elem);
}

static inline struct thread *
ready_queue_front (void)
{
    return list_entry (list_front (&ready_list), struct thread, elem);
}


/** Check if current thread should yield to higher priority thread */
void thread_yield_if_needed(void)
{
    enum intr_level prev = intr_disable ();
    int best_prio = -1;

    if (!ready_queue_is_empty ())
      {
        struct list_elem *cursor;
        for (cursor = list_begin (&ready_list); cursor != list_end (&ready_list); cursor = list_next (cursor))
          {
            struct thread *candidate = list_entry (cursor, struct thread, elem);
            if (candidate->priority > best_prio)
              best_prio = candidate->priority;
          }

        if (thread_current ()->priority < best_prio)
          thread_yield ();
      }

    intr_set_level (prev);
}


/* ========== INITIALIZATION FUNCTIONS ========== */

/** Transform current code into a thread and initialize threading system */
void
thread_init (void) 
{
    ASSERT (intr_get_level () == INTR_OFF);

    /* Initialize synchronization primitives */
    lock_init (&tid_lock);
    
    /* Initialize thread lists */
    list_init (&ready_list);
    list_init (&all_list);

    /* Set up initial thread structure */
    initial_thread = running_thread ();
    init_thread (initial_thread, "main", PRI_DEFAULT);
    initial_thread->status = THREAD_RUNNING;
    initial_thread->tid = allocate_tid ();
}

/** Start preemptive thread scheduling */
void
thread_start (void) 
{
    struct semaphore idle_started;
    
    /* Create idle thread */
    sema_init (&idle_started, 0);
    thread_create ("idle", PRI_MIN, idle, &idle_started);

    /* Enable interrupts for preemptive scheduling */
    intr_enable ();

    /* Wait for idle thread initialization */
    sema_down (&idle_started);
}

/* ========== THREAD MANAGEMENT FUNCTIONS ========== */

/** Create a new kernel thread with given priority */
tid_t
thread_create (const char *name, int priority,
               thread_func *function, void *aux) 
{
    struct thread *t;
    struct kernel_thread_frame *kf;
    struct switch_entry_frame *ef;
    struct switch_threads_frame *sf;
    tid_t tid;

    ASSERT (function != NULL);

    /* Allocate and initialize thread structure */
    t = palloc_get_page (PAL_ZERO);
    if (t == NULL)
        return TID_ERROR;

    init_thread (t, name, priority);
    tid = t->tid = allocate_tid ();

    /* Set up stack frames for thread execution */
    kf = alloc_frame (t, sizeof *kf);
    kf->eip = NULL;
    kf->function = function;
    kf->aux = aux;

    ef = alloc_frame (t, sizeof *ef);
    ef->eip = (void (*) (void)) kernel_thread;

    sf = alloc_frame (t, sizeof *sf);
    sf->eip = switch_entry;
    sf->ebp = 0;

    /* Make thread ready to run */
    thread_unblock (t);

    /* PRIORITY SCHEDULING: Yield if a higher-priority thread can run now */
    if (thread_current ()->priority < priority)
      thread_yield ();

    return tid;
}

/** Block current thread */
void
thread_block (void) 
{
    ASSERT (!intr_context ());
    ASSERT (intr_get_level () == INTR_OFF);

    thread_current ()->status = THREAD_BLOCKED;
    schedule ();
}

/** Unblock a thread and add to ready queue in priority order */
// Helper to insert a thread into a ready list based on priority order
void insert_ready_priority(struct list *ready_list, struct list_elem *thread_elem)
{
    list_insert_ordered(ready_list, thread_elem, thread_priority_compare, NULL);
}

void thread_unblock(struct thread *t)
{
    enum intr_level prev;
    
    // Validation and interrupt handling
    ASSERT(is_thread(t));
    prev = intr_disable();
    ASSERT(t->status == THREAD_BLOCKED);

    /* Place thread into the ready queue respecting priority ordering */
    insert_ready_priority(&ready_list, &t->elem);

    // Mark as ready
    t->status = THREAD_READY;

    /* Restore prior interrupt state */
    intr_set_level(prev);
}


/** Exit current thread */
void
thread_exit (void) 
{
    ASSERT (!intr_context ());

#ifdef USERPROG
    process_exit ();
#endif

    /* Mark thread as dying and schedule another */
    intr_disable ();
    list_remove (&thread_current()->allelem);
    thread_current ()->status = THREAD_DYING;
    schedule ();
    NOT_REACHED ();
}

/** Yield CPU to another thread */
void
thread_yield (void) 
{
    struct thread *cur = thread_current ();
    enum intr_level old_level;
    
    ASSERT (!intr_context ());

    old_level = intr_disable ();
    
    if (cur != idle_thread)
      {
        /* Re-queue current thread honoring priority order */
        list_insert_ordered (&ready_list, &cur->elem, thread_priority_compare, NULL);
      }
    
    cur->status = THREAD_READY;
    schedule ();
    intr_set_level (old_level);
}

/* ========== THREAD INFORMATION FUNCTIONS ========== */

/** Get current thread */
struct thread *
thread_current (void) 
{
    struct thread *t = running_thread ();
    
    /* Sanity checks for stack overflow detection */
    ASSERT (is_thread (t));
    ASSERT (t->status == THREAD_RUNNING);
    
    return t;
}

/** Get current thread's name */
const char *
thread_name (void) 
{
    return thread_current ()->name;
}

/** Get current thread's TID */
tid_t
thread_tid (void) 
{
    return thread_current ()->tid;
}

/* ========== PRIORITY FUNCTIONS ========== */

/** Set thread priority with donation support */
/* Helper: returns true if t->elem is in ready_list. Call with interrupts disabled. */
static bool
thread_is_on_ready_list (struct thread *t)
{
  struct list_elem *e;
  for (e = list_begin (&ready_list); e != list_end (&ready_list); e = list_next (e))
    if (e == &t->elem)
      return true;
  return false;
}

/* Helper: reinsert thread in ready_list if it is present (keep ordering). Call with interrupts disabled. */
static void
reinsert_if_on_ready_list (struct thread *t)
{
  if (t == NULL)
    return;
  if (thread_is_on_ready_list (t))
    {
      list_remove (&t->elem);
      list_insert_ordered (&ready_list, &t->elem, thread_priority_compare, NULL);
    }
}

/* Set current thread's priority (base), preserve donations, yield if necessary. */
void
thread_set_priority (int new_priority)
{
  enum intr_level old_level = intr_disable ();
  struct thread *cur = thread_current ();

  /* Update base priority */
  cur->base_priority = new_priority;

  /* If raising base priority, possibly raise effective priority */
  if (new_priority > cur->priority)
    {
      cur->priority = new_priority;
      /* If this thread is on ready_list, reinsert to reflect new priority */
      reinsert_if_on_ready_list (cur);
    }
  else
    {
      /* Lowering base: recompute effective priority from remaining donations. */
      int max_prio = cur->base_priority;
      struct list_elem *e;
      for (e = list_begin (&cur->locks_held); e != list_end (&cur->locks_held); e = list_next (e))
        {
          struct lock *lk = list_entry (e, struct lock, elem);
          if (!list_empty (&lk->semaphore.waiters))
            {
              struct thread *top_waiter = list_entry (list_front (&lk->semaphore.waiters),
                                                      struct thread, elem);
              if (top_waiter->priority > max_prio)
                max_prio = top_waiter->priority;
            }
        }
      cur->priority = max_prio;
      /* If on ready_list, reinsert (position may change) */
      reinsert_if_on_ready_list (cur);
    }

  /* If some ready thread now outranks current, yield immediately */
  if (!list_empty (&ready_list))
    {
      struct thread *front = list_entry (list_front (&ready_list), struct thread, elem);
      if (front->priority > cur->priority)
        thread_yield ();
    }

  intr_set_level (old_level);
}

int
thread_get_priority (void)
{
  return thread_current ()->priority;
}

/* ========== ADVANCED SCHEDULER FUNCTIONS (NOT IMPLEMENTED) ========== */

void thread_set_nice (int nice UNUSED) { /* Not yet implemented */ }
int thread_get_nice (void) { return 0; }
int thread_get_load_avg (void) { return 0; }
int thread_get_recent_cpu (void) { return 0; }

/* ========== TIMER INTERRUPT HANDLER ========== */

/** Called by timer interrupt at each timer tick */
void
thread_tick (void) 
{
    struct thread *t = thread_current ();

    /* Update statistics based on thread type */
    if (t == idle_thread)
        idle_ticks++;
#ifdef USERPROG
    else if (t->pagedir != NULL)
        user_ticks++;
#endif
    else
        kernel_ticks++;

    /* Check for time slice expiration */
    if (++thread_ticks >= TIME_SLICE)
        intr_yield_on_return ();
}

/* ========== UTILITY FUNCTIONS ========== */

/** Apply function to all threads */
void
thread_foreach (thread_action_func *func, void *aux)
{
    struct list_elem *e;

    ASSERT (intr_get_level () == INTR_OFF);

    for (e = list_begin (&all_list); e != list_end (&all_list);
         e = list_next (e))
    {
        struct thread *t = list_entry (e, struct thread, allelem);
        func (t, aux);
    }
}

/** Print thread statistics */
void
thread_print_stats (void) 
{
    printf ("Thread: %lld idle ticks, %lld kernel ticks, %lld user ticks\n",
            idle_ticks, kernel_ticks, user_ticks);
}

/* ========== INTERNAL HELPER FUNCTIONS ========== */

/** Initialize thread structure */
static void
init_thread (struct thread *t, const char *name, int priority)
{
    enum intr_level old_level;

    ASSERT (t != NULL);
    ASSERT (PRI_MIN <= priority && priority <= PRI_MAX);
    ASSERT (name != NULL);

    memset (t, 0, sizeof *t);
    t->status = THREAD_BLOCKED;
    strlcpy (t->name, name, sizeof t->name);
    t->stack = (uint8_t *) t + PGSIZE;
    t->priority = priority;
    t->magic = THREAD_MAGIC;
    t->next_fd = 2; /* After stdin and stdout */

    /* PRIORITY DONATION: Initialize donation fields */
    t->base_priority = priority;
    t->waiting_on_lock = NULL;
    list_init (&t->locks_held);

    old_level = intr_disable ();
    list_push_back (&all_list, &t->allelem);
    intr_set_level (old_level);
}

/** Allocate stack frame */
static void *
alloc_frame (struct thread *t, size_t size) 
{
    ASSERT (is_thread (t));
    ASSERT (size % sizeof (uint32_t) == 0);

    t->stack -= size;
    return t->stack;
}

/** Get currently running thread */
static struct thread *
running_thread (void) 
{
    uint32_t *esp;
    
    /* Get stack pointer and round down to page boundary */
    asm ("mov %%esp, %0" : "=g" (esp));
    return pg_round_down (esp);
}

/** Check if pointer points to valid thread */
static bool
is_thread (struct thread *t)
{
    return t != NULL && t->magic == THREAD_MAGIC;
}

/** Allocate unique thread ID */
static tid_t
allocate_tid (void) 
{
    static tid_t next_tid = 1;
    tid_t tid;

    lock_acquire (&tid_lock);
    tid = next_tid++;
    lock_release (&tid_lock);

    return tid;
}

/* ========== SCHEDULING CORE ========== */

/** Select next thread to run */
static struct thread *
next_thread_to_run (void) 
{
    if (ready_queue_is_empty ())
      return idle_thread;
    return ready_queue_pop_front ();
}

/** Perform context switch */
static void
schedule (void) 
{
    struct thread *cur = running_thread ();
    struct thread *next = next_thread_to_run ();
    struct thread *prev = NULL;

    ASSERT (intr_get_level () == INTR_OFF);
    ASSERT (cur->status != THREAD_RUNNING);
    ASSERT (is_thread (next));

    if (cur != next)
        prev = switch_threads (cur, next);
    thread_schedule_tail (prev);
}

/** Complete thread switch */
void
thread_schedule_tail (struct thread *prev)
{
    struct thread *cur = running_thread ();
    
    ASSERT (intr_get_level () == INTR_OFF);

    /* Mark as running and reset time slice */
    cur->status = THREAD_RUNNING;
    thread_ticks = 0;

#ifdef USERPROG
    /* Activate new address space */
    process_activate ();
#endif

    /* Destroy dying thread if necessary */
    if (prev != NULL && prev->status == THREAD_DYING && prev != initial_thread) 
    {
        ASSERT (prev != cur);
        palloc_free_page (prev);
    }
}

/* ========== IDLE THREAD ========== */

/** Idle thread main function */
static void
idle (void *idle_started_ UNUSED) 
{
    struct semaphore *idle_started = idle_started_;
    idle_thread = thread_current ();
    sema_up (idle_started);

    for (;;) 
    {
        /* Block until needed */
        intr_disable ();
        thread_block ();

        /* Wait for next interrupt atomically */
        asm volatile ("sti; hlt" : : : "memory");
    }
}

/** Kernel thread wrapper */
static void
kernel_thread (thread_func *function, void *aux) 
{
    ASSERT (function != NULL);

    intr_enable ();       /* Enable interrupts */
    function (aux);       /* Execute thread function */
    thread_exit ();       /* Clean up if function returns */
}

/** Thread stack offset for switch.S */
uint32_t thread_stack_ofs = offsetof (struct thread, stack);