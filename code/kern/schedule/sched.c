#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>
#include <stdio.h>
#include <default_sched.h>

// The regular build can still boot before the Lab6 exercises define a class.
extern struct sched_class default_sched_class __attribute__((weak));

static list_entry_t timer_list;
static struct sched_class *sched_class;
static struct run_queue rq;

void
sched_init(void)
{
    list_init(&timer_list);
    rq.max_time_slice = MAX_TIME_SLICE;
    sched_class = &default_sched_class;
    if (sched_class != NULL) {
        sched_class->init(&rq);
        cprintf("sched class: %s\n", sched_class->name);
    } else {
        cprintf("sched class: Lab5 scheduler\n");
    }
}

void
sched_class_proc_tick(struct proc_struct *proc)
{
    if (sched_class != NULL && proc != idleproc) {
        sched_class->proc_tick(&rq, proc);
    } else {
        proc->need_resched = 1;
    }
}

void wakeup_proc(struct proc_struct *proc) {
    assert(proc->state != PROC_ZOMBIE);
    bool intr_flag;
    local_intr_save(intr_flag);
    if (proc->state != PROC_RUNNABLE) {
        proc->state = PROC_RUNNABLE;
        proc->wait_state = 0;
        if (sched_class != NULL && proc != current && proc != idleproc) {
            sched_class->enqueue(&rq, proc);
        }
    } else {
        warn("wakeup runnable process.\n");
    }
    local_intr_restore(intr_flag);
}

// Lab5 process-list selection keeps the skeleton runnable until RR is defined.
static struct proc_struct *
pick_next_from_proc_list(void)
{
    list_entry_t *start = current == idleproc ? &proc_list : &current->list_link;
    list_entry_t *entry = start;
    do {
        entry = list_next(entry);
        if (entry != &proc_list) {
            struct proc_struct *proc = le2proc(entry, list_link);
            if (proc->state == PROC_RUNNABLE) {
                return proc;
            }
        }
    } while (entry != start);
    return NULL;
}

void schedule(void) {
    bool intr_flag;
    struct proc_struct *next;
    local_intr_save(intr_flag);
    current->need_resched = 0;

    if (sched_class == NULL) {
        next = pick_next_from_proc_list();
    } else {
        if (current != idleproc && current->state == PROC_RUNNABLE) {
            sched_class->enqueue(&rq, current);
        }
        next = sched_class->pick_next(&rq);
        if (next != NULL) {
            sched_class->dequeue(&rq, next);
        }
    }
    if (next == NULL) {
        next = idleproc;
    }

    next->runs++;
    if (next != current) {
        proc_run(next);
    }
    local_intr_restore(intr_flag);
}
