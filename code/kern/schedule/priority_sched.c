#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

// lab6 challenge1 2413523

/*
 * 静态优先级调度算法
 *
 * 1. 使用双向循环链表维护就绪进程，复用 lab6_priority 字段。
 * 2. 每次调度从所有可运行进程中选择 priority 最大的进程。
 * 3. 同优先级进程之间采用 RR 轮转：
 *    - 新入队或被唤醒的进程加入队尾；
 *    - 时间片耗尽的进程在 schedule() 中重新入队到队尾并补满时间片；
 *    - pick_next 遍历队列，遇到相同最高优先级时保留先入队的进程，
 *      从而实现同级进程的轮转。
 */

/*
 * priority_init - 初始化静态优先级运行队列
 */
static void priority_init(struct run_queue *rq)
{
    if (rq->max_time_slice <= 0) {
        rq->max_time_slice = MAX_TIME_SLICE;
    }
    list_init(&rq->run_list);
    rq->proc_num = 0;
}

/*
 * priority_enqueue - 将进程加入运行队列尾部
 *
 * 与 RR 类似，若时间片已耗尽或非法则重新填满，
 * 主动让出或阻塞后仍保留有效的时间片余量。
 */
static void priority_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != idleproc);
    assert(proc->rq == NULL && list_empty(&proc->run_link));

    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice) {
        proc->time_slice = rq->max_time_slice;
    }

    // 插入队尾，使同优先级进程按入队顺序轮转。
    list_add_before(&rq->run_list, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}

/*
 * priority_dequeue - 将进程从运行队列中删除
 */
static void priority_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && !list_empty(&proc->run_link));
    assert(rq->proc_num > 0);

    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}

/*
 * priority_pick_next - 选择 priority 最大的进程
 *
 * 遍历整个就绪链表，选择 lab6_priority 最大的进程；
 * 若存在多个相同最高优先级的进程，则选择链表中靠前的
 * （即等待时间最长的）进程，实现同级 RR 轮转。
 * 时间复杂度 O(n)，空间复杂度 O(1)。
 */
static struct proc_struct *priority_pick_next(struct run_queue *rq)
{
    list_entry_t *head = &rq->run_list;
    struct proc_struct *best = NULL;

    for (list_entry_t *le = list_next(head);
         le != head;
         le = list_next(le)) {
        struct proc_struct *p = le2proc(le, run_link);
        if (best == NULL || p->lab6_priority > best->lab6_priority) {
            best = p;
        }
    }

    return best;
}

/*
 * priority_proc_tick - 时钟中断处理
 *
 * 递减当前进程时间片，耗尽后请求重新调度。
 */
static void priority_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    (void)rq;
    if (proc->time_slice > 0) {
        proc->time_slice--;
    }
    if (proc->time_slice == 0) {
        proc->need_resched = 1;
    }
}

struct sched_class priority_sched_class = {
    .name      = "priority_scheduler",
    .init      = priority_init,
    .enqueue   = priority_enqueue,
    .dequeue   = priority_dequeue,
    .pick_next = priority_pick_next,
    .proc_tick = priority_proc_tick,
};
