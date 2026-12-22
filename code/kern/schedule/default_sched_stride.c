#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>
#include <stdio.h>

//lab6 function3 2413523

/*
 * Stride 调度器
 *
 * 每个进程维护一个 lab6_stride 和一个 lab6_priority：
 *   - 每次被调度运行时，stride += BIG_STRIDE / priority；
 *   - 每次调度选择当前可运行进程中 stride 最小的那个。
 *
 * 在足够长的时间里，各进程被选中的次数与其 priority 成正比。
 *
 * 溢出处理：
 * 在 priority >= 1 的前提下，最大 stride 与最小 stride 之差
 * 不会超过最大的一次 pass（<= BIG_STRIDE）。
 * 取 BIG_STRIDE = 0x7fffffff，则二者之差落在有符号 int32_t
 * 的可表示范围内，因此用无符号相减后强制转换为 int32_t 即可
 * 正确比较（即便 stride 发生回绕）。
 */
#define BIG_STRIDE 0x7fffffffU

/*
 * proc_stride_comp_f - 比较两个进程的 stride
 *
 * 作为 skew_heap 的比较函数，a 和 b 实际指向进程内嵌的
 * skew_heap_entry_t（即 &proc->lab6_run_pool）。
 * 返回 -1 表示 a < b，0 表示相等，1 表示 a > b。
 *
 * 通过 (int32_t) 转换无符号差来处理 32 位回绕问题。
 */
static int proc_stride_comp_f(void *a, void *b)
{
    struct proc_struct *p = le2proc(a, lab6_run_pool);
    struct proc_struct *q = le2proc(b, lab6_run_pool);

    int32_t diff = (int32_t)(p->lab6_stride - q->lab6_stride);
    if (diff < 0) {
        return -1;
    } else if (diff > 0) {
        return 1;
    }
    return 0;
}

/*
 * stride_init - 初始化 stride 调度器的运行队列
 */
static void stride_init(struct run_queue *rq)
{
    if (rq->max_time_slice <= 0) {
        rq->max_time_slice = MAX_TIME_SLICE;
    }
    list_init(&rq->run_list);
    rq->lab6_run_pool = NULL;
    rq->proc_num = 0;
}

/*
 * stride_enqueue - 将可运行进程插入斜堆
 *
 * 首次入队时（alloc_proc 已将 lab6_stride 清零）stride 从 0 开始；
 * 之后再次入队保留已经累计的 stride，以保证长期的公平性。
 * 同时约束时间片不超过 rq->max_time_slice。
 */
static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc != idleproc);
    assert(proc->rq == NULL);

    if (proc->lab6_priority == 0) {
        proc->lab6_priority = 1;
    }

    // 保证进程拥有合法的时间片，且不超过运行队列允许的最大值。
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice) {
        proc->time_slice = rq->max_time_slice;
    }

    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool,
                                         &proc->lab6_run_pool,
                                         proc_stride_comp_f);
    proc->rq = rq;
    rq->proc_num++;
}

/*
 * stride_dequeue - 将进程从斜堆中删除
 */
static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq);
    assert(rq->proc_num > 0);

    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool,
                                         &proc->lab6_run_pool,
                                         proc_stride_comp_f);
    // 清除该节点残留的堆指针，便于后续再次入队。
    skew_heap_init(&proc->lab6_run_pool);
    proc->rq = NULL;
    rq->proc_num--;
}

/*
 * stride_pick_next - 选择 stride 最小的进程并更新其 stride
 *
 * 斜堆堆顶即为 stride 最小的进程。
 */
static struct proc_struct *stride_pick_next(struct run_queue *rq)
{
    skew_heap_entry_t *le = rq->lab6_run_pool;
    if (le == NULL) {
        return NULL;
    }

    struct proc_struct *proc = le2proc(le, lab6_run_pool);

    if (proc->lab6_priority == 0) {
        proc->lab6_priority = 1;
    }

    uint32_t pass = BIG_STRIDE / proc->lab6_priority;
    // priority 极大时保证 pass 至少为 1，避免 stride 永不增长。
    if (pass == 0) {
        pass = 1;
    }
    proc->lab6_stride += pass;

    return proc;
}

/*
 * stride_proc_tick - 时钟中断处理
 *
 * 递减当前进程的时间片，耗尽后请求重新调度。
 */
static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    (void)rq;
    if (proc->time_slice > 0) {
        proc->time_slice--;
    }
    if (proc->time_slice == 0) {
        proc->need_resched = 1;
    }
}

struct sched_class stride_sched_class = {
    .name      = "stride_scheduler",
    .init      = stride_init,
    .enqueue   = stride_enqueue,
    .dequeue   = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
