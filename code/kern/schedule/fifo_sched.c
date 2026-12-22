#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

/*
 * Lab6 Challenge 1
 * FIFO（First In First Out）先来先服务调度算法 -lzs
 *
 * 基本思想
 * 1. 使用双向循环链表维护就绪进程的入队顺序。
 * 2. 新创建或被唤醒的进程统一加入运行队列尾部。
 * 3. 每次调度时选择队首进程，即最早进入当前队列的进程。
 * 4. 采用非抢占式调度，不因时间片耗尽而强制切换进程。
 *
 * 当前进程退出、阻塞或主动让出 CPU 时，
 * 由公共调度框架 schedule() 重新选择进程。
 */

/*
 * fifo_init - 初始化 FIFO 运行队列 -lzs
 *
 * rq 为公共调度框架传入的运行队列。
 *
 * FIFO 使用双向循环链表保存处于就绪状态的进程。
 * 初始化时，链表头节点的 prev 和 next 均指向自身，
 * 表示当前运行队列为空。
 */
static void fifo_init(struct run_queue *rq)
{
    // 初始化双向循环链表头节点，建立一个空运行队列
    list_init(&rq->run_list);

    // 初始状态下没有任何进程在运行队列中等待
    rq->proc_num = 0;

    /*
     * FIFO 不依赖时间片进行抢占。
     * 为保持与公共调度框架中运行队列结构的一致性，
     * 当最大时间片尚未设置时，使用系统默认值。
     */
    if (rq->max_time_slice <= 0) {
        rq->max_time_slice = MAX_TIME_SLICE;
    }
}

/*
 * fifo_enqueue - 将可运行进程加入运行队列尾部 -lzs
 *
 * rq   为目标运行队列。
 * proc 为需要加入运行队列的进程。
 *
 * FIFO 按照进程进入就绪队列的先后顺序进行调度，
 * 因此所有新加入的进程都应插入队尾。
 */
static void fifo_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    /*
     * idleproc 是系统空闲进程。
     * 只有当不存在其他可运行进程时，公共调度框架才会选择它。
     * 因此不能将 idleproc 加入普通运行队列。
     */
    assert(proc != idleproc);

    /*
     * 检查进程是否已经属于某个运行队列。
     *
     * proc->rq == NULL 表示该进程当前不属于任何运行队列。
     * list_empty 检查 run_link 是否处于独立的自环状态。
     *
     * 两个条件同时成立才能安全入队，防止重复插入同一个节点，
     * 导致双向循环链表结构被破坏。
     */
    assert(proc->rq == NULL && list_empty(&proc->run_link));

    /*
     * 在双向循环链表中，头节点的前一个节点就是队尾节点。
     * 因此将新节点插入头节点之前，等价于将进程插入队尾。
     *
     * FIFO 不依赖剩余时间片决定进程是否继续执行，
     * 所以这里不需要像 RR 一样重新分配时间片。
     */
    list_add_before(&rq->run_list, &proc->run_link);

    // 记录当前进程所属的运行队列
    proc->rq = rq;

    // 维护运行队列中的进程数量
    rq->proc_num++;
}

/*
 * fifo_dequeue - 将指定进程从运行队列中移除 -lzs
 *
 * 当调度器选中某个进程准备执行时，
 * 公共调度框架会调用该函数将进程从就绪队列中摘除。
 */
static void fifo_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    /*
     * 确认当前进程确实属于目标运行队列，
     * 并且对应的链表节点已经加入链表。
     */
    assert(proc->rq == rq && !list_empty(&proc->run_link));

    // 队列中至少存在一个进程，避免无符号计数发生下溢
    assert(rq->proc_num > 0);

    /*
     * 将进程对应的链表节点从运行队列中删除。
     *
     * list_del_init 会在删除节点后重新初始化该节点，
     * 使其 prev 和 next 再次指向自身，
     * 方便后续判断节点状态以及重新入队。
     */
    list_del_init(&proc->run_link);

    // 进程已经离开运行队列，清除所属队列指针
    proc->rq = NULL;

    // 同步更新运行队列中的进程数量
    rq->proc_num--;
}

/*
 * fifo_pick_next - 选择下一个需要运行的进程 -lzs
 *
 * FIFO 遵循先来先服务原则。
 * 由于所有进程均从队尾加入，队首进程就是最早入队的进程。
 *
 * 时间复杂度为 O(1)。
 */
static struct proc_struct *fifo_pick_next(struct run_queue *rq)
{
    /*
     * 如果运行队列为空，说明当前没有等待运行的普通进程。
     * 返回 NULL，由公共调度框架决定是否运行 idleproc。
     *
     * 必须先判断队列是否为空，避免将链表头节点
     * 错误地转换成一个实际的进程控制块。
     */
    if (list_empty(&rq->run_list)) {
        return NULL;
    }

    /*
     * list_next 获取运行队列头节点之后的第一个节点。
     * le2proc 根据 run_link 在 proc_struct 中的偏移量，
     * 从链表节点地址反推出对应的进程控制块地址。
     *
     * 这里只负责选择进程，不执行出队操作。
     * schedule() 会在选中进程后统一调用 fifo_dequeue。
     */
    return le2proc(list_next(&rq->run_list), run_link);
}

/*
 * fifo_proc_tick - 处理时钟节拍 -lzs
 *
 * FIFO 属于非抢占式调度算法。
 * 普通时钟中断到来时，当前进程可以继续执行，
 * 无须递减时间片，也无须设置 need_resched。
 *
 * 进程的 CPU 运行时间由公共调度框架统一统计。
 *
 * 注意不能主动将 need_resched 清零，
 * 否则可能覆盖进程主动让出 CPU 等原因产生的调度请求。
 */
static void fifo_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    // 显式标记参数未使用，保留统一的调度接口
    (void)rq;
    (void)proc;
}

/*
 * 注册 FIFO 调度类 -lzs
 *
 * 将 FIFO 实现的五个接口绑定到 sched_class 结构体。
 * 选择 SCHED=FIFO 时，sched_init() 会使用该调度类。
 */
struct sched_class fifo_sched_class = {
    .name      = "FIFO_scheduler",
    .init      = fifo_init,
    .enqueue   = fifo_enqueue,
    .dequeue   = fifo_dequeue,
    .pick_next = fifo_pick_next,
    .proc_tick = fifo_proc_tick,
};
