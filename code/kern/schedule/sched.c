#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <assert.h>
#include <stdio.h>
#include <default_sched.h>
#include <clock.h>

#include <string.h>
#include <error.h>
#include <unistd.h>

// 2413073 thc -- 性能统计
static uint64_t schedule_count = 0;
static uint64_t switch_count = 0;
// 2413073 thc Lab6 固定窗口统计
#if TEST_WINDOW_MODE

#define SAMPLE_NUM 7

static uint64_t test_start_time = 0;

static uint32_t test_run_time[TEST_PROC_NUM];

static const uint32_t sample_points[SAMPLE_NUM] = {
    10, 25, 50, 100, 200, 300, TEST_WINDOW_SIZE
};

static uint32_t samples[SAMPLE_NUM][TEST_PROC_NUM];

static int sample_index = 0;

static bool test_finished = 0;
static bool test_started = 0;

#endif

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

// lab6 新增窗口状态观测器
#if TEST_WINDOW_MODE
static void sched_sample(struct proc_struct *proc)
{
    if (!test_started || test_finished) {
        return;
    }

    uint64_t elapsed = ticks - test_start_time;

    // 累计当前测试进程获得的CPU时间
    if (proc->test_active && proc->test_id < TEST_PROC_NUM) {
        test_run_time[proc->test_id]++;
    }

    // 到达采样时刻，保存当前状态
    if (sample_index < SAMPLE_NUM && elapsed >= sample_points[sample_index]) {
        for (int i = 0; i < TEST_PROC_NUM; i++) {
            samples[sample_index][i] =
                test_run_time[i];
        }
        sample_index++;
    }

    // 到达观察窗口终点
    if (elapsed >= TEST_WINDOW_SIZE) {
        test_finished = 1;
    }
}
#endif

void sched_class_proc_tick(struct proc_struct *proc)
{
    #if TEST_WINDOW_MODE
        sched_sample(proc); // 观察状态
    #endif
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
        if (current != idleproc && current->state == PROC_RUNNABLE && current->rq == NULL) {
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
    #if TEST_WINDOW_MODE
    if (test_started) {
        cprintf("\n===== CPU Allocation =====\n");
        for (int i = 0; i < sample_index; i++) {
            cprintf("[SAMPLE] time=%u ", sample_points[i]);
            for (int j = 0; j < TEST_PROC_NUM; j++) {
                cprintf("P%d=%u ", j, samples[i][j]);
            }
            cprintf("\n");
        }
        cprintf("==========================\n");
    }
    #endif
}

// 2413073 thc Lab6 同步屏障
int sched_barrier(uint32_t id, uint32_t workload)
{
    if (id >= TEST_PROC_NUM || workload == 0 ||
        current->parent == NULL || current->test_active) {
        return -E_INVAL;
    }

    bool intr_flag;
    local_intr_save(intr_flag);

    struct proc_struct *test_procs[TEST_PROC_NUM] = {NULL};
    int count = 0;

    // 查找已经到达屏障的兄弟进程
    struct proc_struct *p;

    for (p = current->parent->cptr;p != NULL;p = p->optr) {
        if (p->state == PROC_SLEEPING &&
            p->wait_state == WT_BARRIER) {

            if (p->test_id == id) {
                local_intr_restore(intr_flag);
                return -E_INVAL;
            }

            test_procs[p->test_id] = p;
            count++;
        }
    }

    // 保存当前进程的测试参数
    current->test_id = id;
    current->workload = workload;
    test_procs[id] = current;
    count++;

    // 尚未全部到达，当前进程阻塞
    if (count < TEST_PROC_NUM) {
        current->state = PROC_SLEEPING;
        current->wait_state = WT_BARRIER;
        schedule();
    }
    else {
        // 所有测试进程已经准备完成
        cprintf("[TEST] All processes ready!\n");

        // 重置全局统计
        schedule_count = 0;
        switch_count = 0;
        #if TEST_WINDOW_MODE
            test_start_time = ticks; // 设置实验时间轴原点

            memset(test_run_time, 0, sizeof(test_run_time));
            memset(samples, 0, sizeof(samples));

            sample_index = 0;
            test_finished = 0;
            test_started = 1;
        #endif
        for (int i = 0; i < TEST_PROC_NUM; i++) {
            p = test_procs[i];

            assert(p != NULL);

            // 清除测试准备阶段的统计数据
            memset(&p->stats, 0, sizeof(struct sched_stats));

            p->stats.arrived = 1;
            p->stats.arrival_time = ticks;
            p->stats.ready_time = ticks;

            // 重置调度状态
            p->time_slice = 0;
            p->lab6_stride = 0;
            p->need_resched = 0;

            p->test_active = 1;

            // 统一进入就绪状态
            p->state = PROC_RUNNABLE;
            p->wait_state = 0;

            // 按照测试编号顺序入队
            sched_class->enqueue(&rq, p);
        }

        // 当前进程也已入队，重新选择运行进程
        schedule();
    }

    local_intr_restore(intr_flag);
    return 0;
}

bool sched_test_finished(void)
{
#if TEST_WINDOW_MODE
    return test_finished;
#else
    return 0;
#endif
}