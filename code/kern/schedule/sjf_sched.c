#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

/*
 * Lab6 Challenge 1
 * SJF（Shortest Job First）短作业优先调度算法 -lzs
 *
 * 基本思想
 * 1. 使用双向循环链表维护就绪进程。
 * 2. 新进程按照进入就绪队列的先后顺序加入队尾。
 * 3. 每次调度时遍历整个运行队列，
 *    选择 expected_runtime 最小的进程。
 * 4. 如果多个进程的预计执行时间相同，
 *    优先选择最早进入当前运行队列的进程。
 * 5. 采用非抢占式调度，普通时钟中断不触发时间片抢占。
 *
 * expected_runtime 由用户程序通过系统调用设置，
 * 单位为 tick，表示进程预计需要的 CPU 执行时间。
 */

/*
 * sjf_init - 初始化 SJF 运行队列 -lzs
 *
 * SJF 和 FIFO 均使用双向循环链表维护就绪进程。
 * 初始化时建立空链表，并将运行队列中的进程数量清零。
 */
static void sjf_init(struct run_queue *rq)
{
    // 初始化运行队列头节点
    list_init(&rq->run_list);

    // 当前运行队列中没有进程
    rq->proc_num = 0;

    /*
     * SJF 不依赖时间片进行抢占。
     * 保留公共运行队列中的最大时间片配置，
     * 使调度类的初始化行为保持一致。
     */
    if (rq->max_time_slice <= 0) {
        rq->max_time_slice = MAX_TIME_SLICE;
    }
}

/*
 * sjf_enqueue - 将进程加入运行队列尾部 -lzs
 *
 * 此处不按照预计执行时间进行排序。
 * 所有进程按照原始入队顺序保存，
 * 在 sjf_pick_next 中统一比较预计执行时间。
 *
 * 这样可以保证入队操作的时间复杂度为 O(1)，
 * 同时便于处理预计执行时间相同的情况。
 */
static void sjf_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    // 空闲进程不参与普通就绪队列的调度
    assert(proc != idleproc);

    /*
     * 检查当前进程尚未加入其他运行队列，
     * 并确认 run_link 处于独立的自环状态，
     * 防止重复入队破坏链表。
     */
    assert(proc->rq == NULL && list_empty(&proc->run_link));

    /*
     * 将新进程插入双向循环链表尾部，
     * 保留各个进程进入就绪队列的先后顺序。
     *
     * expected_runtime 已经由进程初始化逻辑
     * 或用户程序调用 lab6_set_expt() 设置。
     * 调度器入队时不能重新修改这个字段。
     */
    list_add_before(&rq->run_list, &proc->run_link);

    // 记录进程所属的运行队列
    proc->rq = rq;

    // 更新运行队列中的进程数量
    rq->proc_num++;
}

/*
 * sjf_dequeue - 从运行队列中移除指定进程 -lzs
 *
 * SJF 选中的进程可能位于队首、队尾或链表中间。
 * 因此需要根据传入的 proc 删除对应节点，
 * 不能直接删除队首节点。
 */
static void sjf_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    // 确认进程属于当前运行队列，并且节点已经在链表中
    assert(proc->rq == rq && !list_empty(&proc->run_link));

    // 防止队列进程数量发生下溢
    assert(rq->proc_num > 0);

    /*
     * 双向链表支持通过指定节点直接进行删除，
     * 即使该进程位于链表中间，也只需要 O(1) 时间。
     *
     * 删除后重新初始化节点，方便该进程后续再次入队。
     */
    list_del_init(&proc->run_link);

    // 清除进程所属运行队列的信息
    proc->rq = NULL;

    // 更新队列进程计数
    rq->proc_num--;
}

/*
 * sjf_pick_next - 选择预计执行时间最短的进程 -lzs
 *
 * 遍历当前运行队列中的所有进程，
 * 比较各自的 expected_runtime 字段，
 * 选择预计 CPU 执行时间最短的进程。
 *
 * 如果预计执行时间相同，保持原有入队顺序，
 * 即在相同预计执行时间的进程之间采用 FIFO 规则。
 *
 * 时间复杂度为 O(n)，额外空间复杂度为 O(1)。
 */
static struct proc_struct *sjf_pick_next(struct run_queue *rq)
{
    // 获取双向循环链表的头节点，作为遍历结束的标志
    list_entry_t *head = &rq->run_list;

    /*
     * best 用于保存当前找到的预计执行时间最短的进程。
     *
     * 初始值为 NULL，表示尚未找到候选进程。
     * 如果运行队列为空，循环不会执行，最终直接返回 NULL。
     */
    struct proc_struct *best = NULL;

    /*
     * 从头节点之后的第一个实际进程开始遍历，
     * 当再次访问到头节点时，说明已经遍历完整个循环链表。
     */
    for (list_entry_t *le = list_next(head);
         le != head;
         le = list_next(le)) {

        /*
         * 当前获得的是进程控制块中的 run_link 节点地址。
         * 通过 le2proc 转换得到对应的 proc_struct 地址，
         * 从而访问该进程的预计执行时间。
         */
        struct proc_struct *p = le2proc(le, run_link);

        /*
         * 以下两种情况需要更新候选进程。
         *
         * 1. best == NULL
         *    当前进程是遍历到的第一个进程，先将其作为候选。
         *
         * 2. 当前进程的预计执行时间小于已有候选进程。
         *    找到了更短的任务，更新 best。
         *
         * 这里必须使用严格小于号，不能使用小于等于号。
         * 当两个进程的预计执行时间相同时，
         * 保留先遍历到的进程，从而保证先入队者优先。
         *
         * 未设置预计执行时间的进程默认值为 (uint32_t)-1，
         * 在无符号比较中它大于所有合法的预计执行时间，
         * 因此会自然排在已设置预计时间的进程之后。
         */
        if (best == NULL ||
            p->expected_runtime < best->expected_runtime) {
            best = p;
        }
    }

    /*
     * 返回预计执行时间最短的进程。
     * 此处不删除链表节点，也不修改队列中的进程数量。
     * 后续由 schedule() 统一调用 sjf_dequeue 完成出队。
     */
    return best;
}

/*
 * sjf_proc_tick - 处理时钟节拍 -lzs
 *
 * 本实验实现的是非抢占式 SJF。
 *
 * 即使运行期间有预计执行时间更短的进程进入就绪队列，
 * 也不会因为普通时钟中断而抢占当前运行进程。
 *
 * 当前进程退出、阻塞或主动让出 CPU 后，
 * 调度器才会重新比较就绪队列中各进程的预计执行时间。
 *
 * expected_runtime 是调度时使用的估计值，
 * 无须在每次时钟中断时进行递减。
 */
static void sjf_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    // 不消耗时间片，也不改变已有的重新调度请求
    (void)rq;
    (void)proc;
}

/*
 * 注册 SJF 调度类 -lzs
 *
 * 将 SJF 的五个调度接口绑定到统一调度框架。
 * 选择 SCHED=SJF 时，sched_init() 会使用该调度类。
 */
struct sched_class sjf_sched_class = {
    .name      = "SJF_scheduler",
    .init      = sjf_init,
    .enqueue   = sjf_enqueue,
    .dequeue   = sjf_dequeue,
    .pick_next = sjf_pick_next,
    .proc_tick = sjf_proc_tick,
};
