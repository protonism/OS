#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>
#include <stdio.h>
#include <default_sched.h>
#include <clock.h>

// 2413073 thc -- 性能统计
static uint64_t schedule_count = 0;
static uint64_t switch_count = 0;

// The regular build can still boot before the Lab6 exercises define a class.
extern struct sched_class default_sched_class __attribute__((weak));

static list_entry_t timer_list;
static struct sched_class *sched_class;
static struct run_queue rq;

void
sched_init(void)
{
    list_init(&timer_list);
    #if defined(SCHED_FIFO)
        sched_class = &fifo_sched_class;
    #elif defined(SCHED_SJF)
        sched_class = &sjf_sched_class;
    #elif defined(SCHED_PRIORITY)
        sched_class = &priority_sched_class;
    #elif defined(SCHED_STRIDE)
        sched_class = &stride_sched_class;
    #else
        sched_class = &default_sched_class;
    #endif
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
        // Lab6 累计 CPU 运行时间
        proc->stats.run_time++;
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
            // Lab6 首次进入就绪状态
            if (!proc->stats.arrived) {
                proc->stats.arrival_time = ticks;
                proc->stats.arrived = 1;
            }
            // Lab6 记录本次入队时间
            proc->stats.ready_time = ticks;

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

    // Lab6 累计调度次数
    schedule_count++;

    current->need_resched = 0;

    if (sched_class == NULL) {
        next = pick_next_from_proc_list();
    } else {
        if (current != idleproc && current->state == PROC_RUNNABLE) {
            // Lab6 当前进程重新进入就绪队列
            current->stats.ready_time = ticks;
            sched_class->enqueue(&rq, current);
        }
        next = sched_class->pick_next(&rq);
        if (next != NULL) {
            sched_class->dequeue(&rq, next);
            // Lab6 累计等待时间
            next->stats.wait_time += ticks - next->stats.ready_time;
            // Lab6 记录首次运行时间
            if (!next->stats.started) {
                next->stats.first_run_time = ticks;
                next->stats.started = 1;
            }
            // Lab6 累计被调度选中的次数
            next->stats.dispatch_count++;
        }
    }
    if (next == NULL) {
        next = idleproc;
    }

    next->runs++;
    if (next != current) {
        // Lab6 实际上下文切换次数
        switch_count++;
        proc_run(next);
    }
    local_intr_restore(intr_flag);
}

// Lab6 输出单个进程统计信息
void print_sched_stats(struct proc_struct *proc)
{
    struct sched_stats *stats = &proc->stats;

    cprintf("[STATS] pid=%d ", proc->pid);

    cprintf("arrival=%llu ", stats->arrival_time);
    cprintf("first=%llu ", stats->first_run_time);
    cprintf("finish=%llu ", stats->finish_time);

    cprintf("run=%llu ", stats->run_time);
    cprintf("wait=%llu ", stats->wait_time);

    cprintf("dispatch=%u\n", stats->dispatch_count);
}

// Lab6 输出全局调度统计
void print_sched_summary(void)
{
    cprintf("[SUMMARY] schedule=%llu switch=%llu\n",
            schedule_count, switch_count);
}