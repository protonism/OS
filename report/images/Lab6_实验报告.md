# Lab 6 实验报告 · 进程调度

| 成员 | 姓名与学号 | 负责内容 |
| --- | --- | --- |
| A | 唐涵城 2413073 | 前序代码迁移、调度框架、RR、公共接口、测试与评价 |
| B | | FIFO、SJF |
| C | 尤祺乐 2413523 | Stride、Priority |

## 1. 对本章整体逻辑的理解

我用一个问题串起本章的实现：**如何决定每一时刻由哪个进程使用 CPU？**

把 CPU 的使用情况画成时间轴后，我发现只要知道最开始选谁、哪些事件会改变当前选择，以及每次事件发生后如何决定下一位，就能解释整条时间轴。两个决策点之间，当前进程可以继续运行。即使发生了调度，下一位也可能还是它自己。

沿着这个思路，我按以下顺序完成实验。

1. **确定管理对象。** 迁移 Lab 5 的进程创建、切换和退出逻辑。保留全局进程表，另外维护就绪队列，让调度器能够找到当前可以运行的进程。
2. **确定决策需要的状态。** 在进程控制块中记录队列归属、剩余时间片等信息。不同算法对信息的需求不同，例如 RR 用队列顺序表示轮转次序，SJF 需要独立的预计运行时间。
3. **确定状态变化的时机。** 新建和唤醒会增加候选进程，阻塞和退出会使当前进程失去竞争资格，时钟中断为抢占提供时间依据。
4. **实现选择规则。** 由框架处理进程状态和上下文切换，由调度类实现入队、出队、选择和节拍处理。我先用 RR 将这条路径跑通，再通过同一套接口接入其他策略。
5. **检验设计动机。** 根据每种算法希望改善的指标构造负载。第一组实验固定每个进程需要完成的工作量，第二组固定可供分配的 CPU 时间，分别观察完成任务的代价和持续竞争时的资源分配。

## 2. 功能模块一 · 调度框架

### 2.1 任务一：进程控制块初始化

在 `kern/process/proc.h` 统一维护公共字段，在 `kern/process/proc.c` 的 `alloc_proc()` 中建立初始状态。进程分配成功时还没有获得运行资格，真正入队要等到进程准备完毕并被唤醒。

| 字段 | 初始化 | 对后续操作的意义 |
| --- | --- | --- |
| `rq` | `NULL` | 表示当前未挂入运行队列，可检查重复入队 |
| `run_link` | `list_init` | 使双向链表节点自环，能安全检查是否为空 |
| `time_slice` | 0 | 第一次入队时根据队列配置分配时间片 |
| `lab6_run_pool` | `skew_heap_init` | 初始化进程内嵌的斜堆节点 |
| `lab6_stride` | 0 | 设置初始累计调度值 |
| `lab6_priority` | 1 | 提供有效的默认权重，避免以零作除数 |
| `expected_runtime` | `(uint32_t)-1` | 未指定预计时间时，按无符号最大值参与升序比较 |

我最初考虑复用优先级表示预计用时。这样做会让同一字段同时表达任务的重要程度和预计长度，无法独立控制两个实验条件。因此增加了 `expected_runtime`。用户程序通过 `lab6_set_expt()` 进入系统调用分发路径，由内核的 `lab6_set_expected_runtime()` 写入当前进程。预测值只影响选择顺序，实际工作量由测试单独指定。

### 2.2 任务二：时钟中断与重新调度

在 `kern/trap/trap.c` 的 `interrupt_handler()` 中，`IRQ_S_TIMER` 分支调用 `clock_set_next_event()` 安排下一次时钟事件，更新 `ticks`，并在 `current` 有效时调用 `sched_class_proc_tick(current)`。框架负责统计运行时间，并将普通进程的节拍交给当前调度类。

以用户进程 A 为例，时钟中断使 CPU 进入内核，在 A 的内核栈上保存现场。RR 将时间片减至零时置位 `need_resched`。本实验在返回用户态前检查该标志，进入 `schedule()` 后才决定下一位。只有选中不同进程 B 时，才通过 `proc_run(B)` 切换地址空间和内核上下文，沿 B 自己的内核执行路径恢复运行。主动阻塞或退出也可以直接进入调度路径，无须等到时间片耗尽。

### 2.3 任务三：调度框架分析

#### 调度类与运行队列

`struct sched_class` 把每种策略实现的五个函数组织到同一张接口表中。框架持有当前表的指针，因此各调用点可以保持一致。

| 接口 | 调用时机 | 负责的操作 |
| --- | --- | --- |
| `init` | 调度器启动 | 建立空队列并初始化策略状态 |
| `enqueue` | 进程首次就绪、被唤醒或重新参与竞争 | 按策略加入候选集合 |
| `dequeue` | 候选进程被选中 | 从就绪集合中移除，更新归属和计数 |
| `pick_next` | 调度器需要决定下一位 | 返回候选进程，空队列返回 `NULL` |
| `proc_tick` | 当前进程收到时钟节拍 | 更新策略状态，必要时请求重新调度 |

Lab 5 的简单调度直接在全局进程链表中查找可运行进程，没有 Lab 6 这样独立的通用运行队列。Lab 6 的 `struct run_queue` 保存队列长度、最大时间片以及链表和斜堆入口。链表适合 RR 的队尾插入和队首选择，斜堆适合 Stride 反复取得累计值最小的进程。两种结构供不同策略选用，同一个进程不必同时加入两者。

#### 初始化、唤醒与调度

内核从 `kern_init()` 进入，完成物理内存、中断和虚拟内存等初始化后，依次调用 `sched_init()`、`proc_init()` 和 `clock_init()`，最后进入空闲循环。先建立调度器，才能让后续创建的进程安全入队。

- `sched_init()` 初始化定时器链表，按编译配置选择调度类，设置队列最大时间片并调用 `sched_class->init(&rq)`。默认配置把指针指向 `default_sched_class`，其中登记了五个 RR 函数。
- `wakeup_proc()` 在保护队列操作的临界区内，把进程改为 `PROC_RUNNABLE`，清除等待原因，并将需要入队的进程交给当前调度类。仅修改状态会导致进程虽然可运行，却无法被只查就绪队列的选择函数发现。
- `schedule()` 清除当前调度请求，将仍可运行且尚未入队的普通进程重新入队，选择并移除下一位。没有候选者时选择 `idleproc`。只有 `next != current` 才执行实际切换。

#### 调度流程

下图以普通用户进程为例。内核态发生时钟中断时，调度请求可保留到后续允许调度的位置。

```mermaid
flowchart TD
    A[时钟中断] --> B[设置下次时钟事件并更新 ticks]
    B --> C[sched_class_proc_tick]
    C --> D[调度类 proc_tick 更新状态]
    D --> E{返回用户态前需要重新调度吗}
    E -->|否| F[恢复当前进程]
    E -->|是| G[schedule 清除请求]
    H[阻塞或退出] --> G
    I[主动让出并请求调度] --> G
    G --> J{当前是可运行且未入队的普通进程吗}
    J -->|是| K[enqueue]
    J -->|否| L[pick_next]
    K --> L
    L --> M{找到候选进程吗}
    M -->|是| N[dequeue]
    M -->|否| O[选择 idleproc]
    N --> P{next 与 current 不同吗}
    O --> P
    P -->|是| Q[proc_run 切换上下文]
    P -->|否| F
```

#### 新增与切换调度算法

在 `kern/schedule/` 下实现五个接口并导出调度类对象，补齐必要的字段和初始化，在 Makefile 的 `SCHED` 配置与 `sched_init()` 中建立选择分支。若策略需要用户输入，再提供对应的系统调用。当前方案在编译时选择策略，切换后重新构建内核，无需在时钟中断、进程退出等位置逐一添加算法分支。

## 3. 功能模块二 · Round Robin

### 3.1 设计与核心函数

我最初认为 RR 需要给每个进程添加一个“本轮是否运行过”的标志。实际推演 A、B、C 的执行顺序后发现，只要将用完时间片的 A 放到 B、C 后面，队列顺序就已经记录了轮转历史。中途新来的进程也可以直接放到队尾。

`kern/schedule/default_sched.c` 中各接口的实现如下。

| 函数 | 实现与边界处理 |
| --- | --- |
| `RR_init` | 初始化链表头，将 `proc_num` 清零。若最大时间片无效，使用 `MAX_TIME_SLICE` |
| `RR_enqueue` | 断言进程不是 idle、未归属队列且节点为空。剩余时间片为零或超出上限时才重新分配。用 `list_add_before` 插到哨兵前，即队尾，随后更新归属和计数 |
| `RR_pick_next` | 空队列返回 `NULL`，否则从哨兵的后继节点用 `le2proc` 找回进程。选择本身不摘链 |
| `RR_dequeue` | 检查队列归属、节点状态和计数，用 `list_del_init` 摘链并恢复节点自环，清空 `rq`，计数减一 |
| `RR_proc_tick` | 只对正的剩余时间片减一，避免下溢。减至零时令 `need_resched = 1` |

如果进程提前阻塞，重新入队时保留合法的剩余时间片。如果只剩一个进程，它可以在时间片结束后重新选中自己。队列操作均可在常数时间内完成。

### 3.2 Lab 5 与 Lab 6 的 schedule() 对比

Lab 5 从全局进程表中寻找下一个可运行进程，遍历顺序直接决定选择顺序。Lab 6 将“谁有资格运行”和“候选者中选谁”拆开处理。前者取决于进程状态，后者由调度类决定。如果沿用 Lab 5 的遍历逻辑，即使 SJF 已正确维护预计时间，调度器仍可能按全局链表顺序选中长任务，导致新策略失效。

### 3.3 自动评测与 QEMU 观察

```text
make grade
lab6 injection complete
priority:                (3.3s)
  -check result:                               -RR Scheduler:                             OK
  -Stride Scheduler:                         OK
OK
  -check output:                             OK
Total Score: 60/60
```

QEMU 中，时间片为 5 ticks 时，五个同步就绪进程相对起点分别在第 0、5、10、15、20 tick 首次运行。最短的 P2 只需要 10 ticks，但它在第 40 tick 才完成，因为两次运行之间还要等待其他进程轮转。这个例子说明首次获得 CPU 和完成任务是两个不同的评价目标。

### 3.4 时间片与扩展设计

RR 能限制单个计算型进程连续占用 CPU 的时间。若五个任务同时就绪、都至少运行一个完整时间片且忽略切换开销，时间片为 q 时，首次响应依次为 0、q、2q、3q、4q，平均为 2q。代入 q = 5 得到 10 ticks，与本次结果一致。缩短时间片通常能改善首次响应，但会增加切换机会。时间片大到足以让每个任务一次完成时，轮转次序接近 FIFO。本次只测了 q = 5，其他时间片的效果属于理论预测。

**优先级 RR 的追加 Prompt**

> 维护按优先级划分的多个 FIFO 队列，选择最高非空优先级，同级按 RR 轮转。明确高优先级进程唤醒时何时触发抢占、被抢占者剩余时间片如何保存。加入同级轮转、高优先级到达和低优先级长期等待三个测试。

**多核支持的追加 Prompt**

> 将 current 和运行队列改为每 CPU 独立维护。规定队列锁与跨核迁移的加锁顺序，保证同一进程不会被两个核同时选中。实现空闲核负载均衡和跨核唤醒通知，测试并发唤醒、重复入队、迁移及死锁。

当前实现使用全局队列，关闭本地中断只能保护本核的临界区，无法阻止其他核同时修改队列，因此还不支持安全的多核调度。

## 4. 功能模块三 · Stride（成员 C）

### 4.1 Prompt

```text
当前仓库是一个简易的系统内核，现在需要为内核实现Stride进程调度算法，具体来说，你应该实现以下函数：
static int proc_stride_comp_f(void *a, void *b);
static void stride_init(struct run_queue *rq);
static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *stride_pick_next(struct run_queue *rq);
static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc);

Stride调度算法整体来说，每个进程会维护一个stride和priority，你阅读repo/OS/code/kern/process/proc.h即可看到，我们整体上希望每个进程所占用的时间大致上符合它们的priority，那我们在每一次调度时，从所有runnable的进程中选择最小stride的进程，并为其stride加上pass=BigStride/priority，其中BigStride是一个很大的数，然后在一段固定的时间后重新调度。显然，在足够长时间的调度后，每个进程获得的时间的比值应该和对应优先级的比值是近似的，这样就实现了我们希望的效果。

由于我们每一次调度都需要选择最小stride的进程，阅读repo/OS/code/kern/schedule/sched.h可以发现，run_queue维护了一个skew_heap_entry_t，阅读repo/OS/code/libs/skew_heap.h，你可以发现这里实现了一个优先队列，skew_heap_entry_t即表示当前优先队列的首元素。你应该考虑用优先队列来优化选取最小stride的复杂度。

你还需要考虑到stride的溢出问题，由于在每一次调度中，我们可以证明最大的stride和最小的stride之差一定不超过最大的pass，我们约定priority>1，因此选择适当的的BigStride可以约束最大的stride和最小的stride之差在整数的范围内，这样我们在比较时可以转化为有符号整数进行比较，可以在可能溢出的情况下保证可以正确地进行比较。

proc_stride_comp_f函数应该比较a、b两个进程的stride，你当然需要注意处理以上的溢出问题，但除此之外，这个函数应该是作为skew_heap的一系列接口的参数，用于为接口提供相应的比较函数，因此你应该注意到a、b应该是skew_heap_entry_t，并且函数应该返回-1、0、1。

stride_init顾名思义应该初始化调度器类的信息，并将当前的运行队列初始化为为一个空的容器结构。

stride_enqueue和stride_dequeue是用于维护当前的可运行进程的，具体来说，enqueue应该将proc加入运行队列，如果其是第一次入列还需初始化其stride；dequeue则需要将其删除。你应该使用优先队列提供的相应接口，并正确维护rq的相应属性。

stride_pick_next应该返回运行队列中stride值最小的对应进程，并按照规则更新相应的stride。

stride_proc_tick应该检测当前进程是否已用完分配的时间片。如果时间片用完，应该设置need_resched以引起进程切换。注意到你在stride_init应该维护了rq的max_time_slice，你需要考虑时间片的最大约束。

如果你没有问题，请开始完成任务。
```

### 4.2 证明

考虑当前调度有 $n$ 个进程，并不失一般性地令 $\text{priority}_{1}\le\text{priority}_{2}\le\cdots\le\text{priority}_{n}$。

首先证明 $\max\limits_{k}\text{stride}_{k}-\min\limits_{k}\text{stride}_{k}\le\max\limits_{k}\text{pass}_{k}$，假设存在特定的 stride 使得 $\max\limits_{k}\text{stride}_{k}-\min\limits_{k}\text{stride}_{k}>\max\limits_{k}\text{pass}_{k}$，我们假设最大 stride 对应的进程为第 $i$ 个进程，最小 stride 对应的进程为第 $j$ 个进程，即 $\text{stride}_{i}-\text{stride}_{j}>\max\limits_{k}\text{pass}_{k}$。初始情况下 $\text{stride}_{i}=\text{stride}_{j}$，因此若 $\text{stride}_{i}-\text{stride}_{j}>\max\limits_{k}\text{pass}_{k}$，一定已经经过算法的若干轮迭代。由于 $\text{stride}_{j}\ge 0$，有 $\text{stride}_{i}>\max\limits_{k}\text{pass}_{k}>0$，即现在的 $\text{stride}_{i}$ 一定经过了至少一次的增加。我们考虑 $\text{stride}_{i}$ 的最后一次增加，记那一轮迭代进程 $i$、$j$ 的 stride 分别为 $\text{old\_stride}_{i}$、$\text{old\_stride}_{j}$。由于那一轮迭代选择了进程 $i$，因此一定有 $\text{old\_stride}_{i}\le\text{old\_stride}_{j}$，又因为 $\text{old\_stride}_{j}\le\text{stride}_{j}$，有 $\text{old\_stride}_{i}\le\text{stride}_{j}$。又有 $\text{pass}_{i}\le\max\limits_{k}\text{pass}_{k}$，因此 $\text{old\_stride}_{i}+\text{pass}_{i}\le\text{stride}_{j}+\max\limits_{k}\text{pass}_{k}$。因为这是 $\text{stride}_{i}$ 的最后一次增加，有 $\text{old\_stride}_{i}+\text{pass}_{i}=\text{stride}_{i}$，整理即可得 $\text{stride}_{i}-\text{stride}_{j}\le\max\limits_{k}\text{pass}_{k}$，即 $\max\limits_{k}\text{stride}_{k}-\min\limits_{k}\text{stride}_{k}\le\max\limits_{k}\text{pass}_{k}$。这与我们的假设不符合，因此假设是不成立的，不存在特定的 stride 使得 $\max\limits_{k}\text{stride}_{k}-\min\limits_{k}\text{stride}_{k}>\max\limits_{k}\text{pass}_{k}$。因此我们证得 $\max\limits_{k}\text{stride}_{k}-\min\limits_{k}\text{stride}_{k}\le\max\limits_{k}\text{pass}_{k}$。

接下来说明 BigStride 取值的约束。记 stride 的真实值为 $a$、$b$，用 `uint32_t` 保存的 stride 分别为 $a_{\text{uint}}=a\bmod 2^{32}$、$b_{\text{uint}}=b\bmod 2^{32}$。两者作差并转换为 `int32_t` 后得到 $\text{diff}=(a\bmod 2^{32}-b\bmod 2^{32}+2^{31})\bmod 2^{32}-2^{31}$。由数论知识可知，要让 $\text{diff}=a-b$，需要满足 $-2^{31}\le a-b\le 2^{31}-1$。由于比较函数可能按相反顺序调用，为避免边界方向产生歧义，还需要更严格的条件 $|a-b|\le 2^{31}-1$。由第一部分的证明，$\max\limits_{k}\text{stride}_{k}-\min\limits_{k}\text{stride}_{k}\le\max\limits_{k}\text{pass}_{k}$。因此，只要保证 $\max\limits_{k}\text{pass}_{k}\le 2^{31}-1$，就能保证任意两个进程的 stride 差值满足上述条件。又因为 $\text{pass}=\frac{\text{BigStride}}{\text{priority}}$，且当前实现允许 $\text{priority}=1$，此时 $\text{pass}=\text{BigStride}$，所以必须取 $\text{BigStride}\le 2^{31}-1$。本实现取 $\text{BigStride}=2^{31}-1$，即 `0x7fffffff`。

接下来证明经过足够多的时间片后，每个进程分配到的时间片数目和其优先级大致成正比。我们记总的调度次数为 $\text{num}$，第 $i$ 个进程的调度次数为 $\text{num}_{i}$。显然地，我们有 $\sum\limits_{i}\text{num}_{i}\cdot\text{pass}_{i}\le n\cdot\max\limits_{k}\text{stride}_{k}$，因为 $\text{stride}_{i}=\text{num}_{i}\cdot\text{pass}_{i}$，且 $\text{stride}_{i}\le\max\limits_{k}\text{stride}_{k}$。但我们也有 $\sum\limits_{i}\text{num}_{i}\cdot\text{pass}_{i}\ge\sum\limits_{i}\text{num}_{i}\cdot\min\limits_{k}\text{pass}_{k}=\left(\sum\limits_{i}\text{num}_{i}\right)\cdot\min\limits_{k}\text{pass}_{k}=\text{num}\cdot\min\limits_{k}\text{pass}_{k}$，因此我们有 $\max\limits_{k}\text{stride}_{k}\ge\text{num}\cdot\frac{\min\limits_{k}\text{pass}_{k}}{n}$。因此，$\text{num}\to\infty$ 时，$\max\limits_{k}\text{stride}_{k}\to\infty$，由第一部分的证明，我们有 $\max\limits_{k}\text{stride}_{k}-\max\limits_{k}\text{pass}_{k}\le\min\limits_{k}\text{stride}_{k}\le\max\limits_{k}\text{stride}_{k}$，即 $1-\frac{\max\limits_{k}\text{pass}_{k}}{\max\limits_{k}\text{stride}_{k}}\le\frac{\min\limits_{k}\text{stride}_{k}}{\max\limits_{k}\text{stride}_{k}}\le 1$，由夹逼准则，我们有 $\text{num}\to\infty$ 时 $\frac{\min\limits_{k}\text{stride}_{k}}{\max\limits_{k}\text{stride}_{k}}\to 1$，进而有 $\text{num}\to\infty$ 时 $\frac{\max\limits_{k}\text{stride}_{k}}{\min\limits_{k}\text{stride}_{k}}\to 1$。又因为对于任意的两个进程 $i$、$j$，有 $\frac{\min\limits_{k}\text{stride}_{k}}{\max\limits_{k}\text{stride}_{k}}\le\frac{\text{stride}_{i}}{\text{stride}_{j}}\le\frac{\max\limits_{k}\text{stride}_{k}}{\min\limits_{k}\text{stride}_{k}}$，由夹逼准则，我们有 $\text{num}\to\infty$ 时 $\frac{\text{stride}_{i}}{\text{stride}_{j}}\to 1$，即 $\text{num}\to\infty$ 时 $\frac{\frac{\text{num}_{i}\cdot\text{BigStride}}{\text{priority}_{i}}}{\frac{\text{num}_{j}\cdot\text{BigStride}}{\text{priority}_{j}}}\to 1$，整理得 $\text{num}\to\infty$ 时 $\frac{\text{num}_{i}}{\text{num}_{j}}\to\frac{\text{priority}_{i}}{\text{priority}_{j}}$。我们记总的时间片为 $t$，第 $i$ 个进程分配到的时间片数为 $t_{i}$，本实现中有 $t=5\cdot\text{num}$，$t_{i}=5\cdot\text{num}_{i}$。因此我们有 $t\to\infty$ 时，对于任意的两个进程 $i$、$j$，有 $\frac{t_{i}}{t_{j}}\to\frac{\text{priority}_{i}}{\text{priority}_{j}}$，即经过足够多的时间片后，每个进程分配到的时间片数目和其优先级大致成正比。

### 4.3 实现

```c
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
```

## 5. Challenge 1 · 其他调度算法实现

### 5.1 FIFO（成员 B）

### 5.2 SJF（成员 B）

### 5.3 Priority（成员 C）

#### 5.3.1 Prompt

```text
现在需要为内核实现静态优先级进程调度算法，具体来说，你应该实现以下函数：
static void priority_init(struct run_queue *rq);
static void priority_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void priority_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *priority_pick_next(struct run_queue *rq);
static void priority_proc_tick(struct run_queue *rq, struct proc_struct *proc);

静态优先级调度算法整体来说，在每一次调度时，从所有runnable的进程中选择最大priority的进程，然后在消耗完进程对应的时间片后重新调度。注意，如果存在其他同优先级的进程，则采用RR进行轮转，即时间片耗尽后，由于进程仍然是runnable，repo/OS/code/kern/schedule/sched.c的schdule()会重新将其入队，由于在这个算法中，我们不考虑使用优先队列，而是使用提供的链表结构，因此该进程将会加入链表的尾部，并重新填满时间片，schdule()此时将调用pick_next()寻找下一个最高优先级的进程，以此类推，实现同级别进程之间的轮转。

你需要注意，由于以上理由，为了实现RR轮转，我们使用链表作为运行队列，而不是优先队列。但是你可以复用为stride算法准备的priority属性。

priority_init顾名思义应该初始化调度器类的信息，并将当前的运行队列初始化为为一个空的容器结构。

priority_enqueue和priority_dequeue是用于维护当前的可运行进程的，具体来说，enqueue应该将proc加入运行队列，并根据时间片情况判断是否需要填满；dequeue则需要将其删除。

priority_pick_next应该返回运行队列中priority最大的的对应进程。

priority_proc_tick应该检测当前进程是否已用完分配的时间片。如果时间片用完，应该设置need_resched以引起进程切换。

如果你没有问题，请开始完成任务。
```

#### 5.3.2 实现

```c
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
```

## 6. Challenge 1 · 测试设计与定量评价（成员 A）

### 6.1 为什么只需要两组负载

我希望判断每个调度规则是否实现了最初的设计目标。比较时，先确定需要解释的现象，再决定哪些条件保持一致。

第一组让所有进程都完成相同的一批任务，比较谁先响应、谁先完成以及期间发生多少次切换。第二组让所有任务在观察期内都无法完成，比较谁获得了多少 CPU 时间。如果等待所有任务完成后再比较累计运行时间，每个进程最终都会拿到完成自身工作所需的时间，调度顺序造成的分配差异就会被掩盖。

### 6.2 测试程序与统计口径

1. 在 `user/sched_test.c` 中由父进程创建五个子进程 P0 至 P4。各子进程先设置优先级和预计用时，再调用 `sched_barrier(id, workload)`。父进程负责等待和回收。
2. 先到达屏障的进程睡眠。最后一个到达后，内核统一清空测试统计，记录共同的就绪时刻，按编号将五个进程加入队列。这样可以消除顺序创建和设置参数造成的起跑差异。
3. 子进程持续执行计算循环，不主动让出 CPU。内核按当前运行进程累计 tick。第一组达到各自的工作量后退出，第二组在共同窗口结束时停止采样并让进程退出。
4. 在 `kern/schedule/sched.c` 中记录入队、首次调度、等待、运行和切换数据，在 `kern/process/proc.c` 的退出路径记录完成时刻。用 `[STATS]` 查看个体数据，用 `[SUMMARY]` 查看全局计数，用 `[SAMPLE]` 查看指定时刻的累计 CPU 分配。

| 指标 | 计算方式 | 回答的问题 |
| --- | --- | --- |
| 响应时间 | 首次运行时刻 − 共同就绪时刻 | 需要等多久才能首次执行？ |
| 等待时间 | 累加每次从就绪入队到被选中的时间 | 有多少时间耗在排队上？ |
| 周转时间 | 完成时刻 − 共同就绪时刻 | 从就绪到完成花了多久？ |
| 调度次数 | 进入 `schedule()` 的次数 | 内核做了多少次选择？ |
| 实际切换次数 | 选择结果满足 `next != current` 的次数 | 有多少次真的换了进程？ |
| CPU 份额 | 窗口内该进程累计运行 tick ÷ 窗口长度 | 持续竞争时资源如何分配？ |

时间单位均为 tick。平均值只统计五个子进程，排除父进程。全局调度和切换计数包含父进程唤醒、回收等收尾活动。切换次数可以反映切换频率，本次没有单独测量每次切换消耗的时间。

### 6.3 实验一至三：固定工作量

五个进程同时就绪，优先级相同，按 P0 至 P4 的顺序入队。各算法使用完全相同的负载，各进程的工作量有意设为不同长度。最长的任务排在最前面，便于观察后面的短任务是否受到影响。RR 时间片为 5 ticks，SJF 使用准确的预计时间。

| 进程 | P0 | P1 | P2 | P3 | P4 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 实际工作量 | 100 | 50 | 10 | 20 | 30 |
| 预计运行时间 | 100 | 50 | 10 | 20 | 30 |

| 评价指标 | RR | FIFO | SJF |
| --- | ---: | ---: | ---: |
| 平均响应时间 | **10** | 118 | 42 |
| 平均等待时间 | 81 | 118 | **42** |
| 平均周转时间 | 123 | 160 | **84** |
| 调度次数 | 48 | **7** | **7** |
| 实际切换次数 | 40 | **7** | **7** |
| 子进程累计运行时间 | 210 | 210 | 210 |

**实验一：FIFO 能否减少上下文切换？** 以 RR 为对照。FIFO 让每个计算任务一直运行到结束，实际切换从 40 次减至 7 次，减少 **82.5%**。代价可以从 P2 看出：它只需运行 10 ticks，却要先等待 P0 和 P1 共 150 ticks。FIFO 适合希望减少抢占、任务长度接近且对首次响应要求较低的批处理场景。

**实验二：RR 能否改善首次响应？** FIFO 的首次响应依次为 0、100、150、160、180，RR 为 0、5、10、15、20。平均响应从 118 降至 10，降低约 **91.5%**。RR 适合希望各个就绪进程尽快获得运行机会的分时场景。但响应快不保证完成早，P2 在 RR 下首次运行只等了 10 ticks，周转却用了 40 ticks，而 SJF 下它在 10 ticks 内就完成了。

**实验三：SJF 能否降低平均等待时间？** SJF 按 P2、P3、P4、P1、P0 执行，对应等待时间为 0、10、30、60、110。平均等待从 FIFO 的 118 降至 42，降低约 **64.4%**。原因是前面的任务每多运行一个 tick，后面所有等待者都会多等一个 tick。让短任务先完成可以更快减少等待者数量。SJF 适合能较准确估计任务长度的批处理场景。P0 的等待也从 0 增加到 110，说明平均值改善时，个体仍可能付出代价。

**数据核验。** 每个进程平均需要运行 210 ÷ 5 = 42 ticks。屏障释放后，子进程没有主动阻塞，因此平均周转时间应等于平均等待时间加 42。三列分别满足 81 + 42 = 123、118 + 42 = 160 和 42 + 42 = 84。累计运行时间相同来自预设工作量，不能据此断定三种策略的实际开销相等。

### 6.4 实验四至五：固定观察窗口

将每个进程的工作量设为 1000 ticks，观察前 500 ticks。即使某个进程独占整个窗口，也无法提前完成。将 P0 至 P4 的参数设为 1 至 5。Priority 将其解释为优先级，Stride 将其解释为权重，RR 作为平均分配的对照。只使用窗口内的采样值评价份额，避免退出和回收阶段影响结果。

| 调度算法 | P0 | P1 | P2 | P3 | P4 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 优先级或权重 | 1 | 2 | 3 | 4 | 5 |
| RR | 100 | 100 | 100 | 100 | 100 |
| Priority | 0 | 0 | 0 | 0 | 500 |
| Stride | 35 | 65 | 100 | 135 | 165 |
| Stride 理论值 | 33.33 | 66.67 | 100 | 133.33 | 166.67 |

**实验四：严格优先级如何影响其他进程的响应？** P4 首先获得 CPU，在窗口内持续可运行。每次时间片耗尽，调度器依然选择 P4。P0 至 P3 在 500 ticks 内都没有获得首次运行机会，因此只能报告“截至窗口结束仍未响应”，不能把它们的响应时间记作零。若最高优先级任务始终就绪且优先级不变，其他任务就可能无限期等待。这是产生饥饿的条件，有限窗口本身只能证明这段时间内发生了持续等待。

这一组中 RR 和 Priority 的全局调度次数均为 106 次，实际切换分别为 106 次和 6 次。结合采样结果可以看出，**触发调度与切换进程是两个不同的事件**。严格优先级适合有明确紧急程度、能够限制高优先级负载的场景。

**实验五：Stride 在多长的观察窗口内接近目标比例？** 总权重为 15。对长度为 T 的窗口，进程 i 的理论运行时间为 T × wᵢ / 15。为了比较不同长度的窗口，我用各进程实际份额与目标份额之差的绝对值之和的一半衡量偏差。

```text
E(T) = 0.5 × Σ |实际运行时间ᵢ / T − 权重ᵢ / 15|
```

在总份额为 1 的条件下，超额和不足的部分相等，除以 2 可以避免重复计算。这个指标表示需要重新分配多少比例的 CPU 时间，才能达到目标份额。

| 窗口 T | P0 | P1 | P2 | P3 | P4 | 份额偏差 E(T) |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 10 | 0 | 0 | 0 | 5 | 5 | 40.00% |
| 25 | 5 | 5 | 5 | 5 | 5 | 20.00% |
| 50 | 5 | 5 | 10 | 15 | 15 | 6.67% |
| 100 | 10 | 15 | 20 | 25 | 30 | 5.00% |
| 200 | 15 | 25 | 40 | 55 | 65 | 1.67% |
| 300 | 20 | 40 | 60 | 80 | 100 | 0.00% |
| 500 | 35 | 65 | 100 | 135 | 165 | 0.67% |

在第 25 tick，Stride 与 RR 一样给每个进程分配了 5 ticks。仅凭这一个时刻无法分辨两种策略。到第 300 tick，Stride 恰好实现 1∶2∶3∶4∶5 的比例。到第 500 tick，误差又略有上升。每次分配以时间片为单位，理论份额未必能用整数个时间片表示。因此观察到的偏差总体缩小，但并不单调下降。Stride 适合多个任务长期竞争、希望按权重分享 CPU 的场景。

### 6.5 实验结论与适用边界

两组实验回答了五个问题。第一组中，FIFO 和 SJF 的切换次数相同，平均等待时间却相差 76 ticks，说明仅改变执行顺序就能显著影响等待。RR 以更多切换换取更早的首次响应。第二组中，同样的参数 1 至 5，在 Priority 中决定谁优先，在 Stride 中决定长期应当分到多少。选择策略前，需要先说明系统希望保障的是首次运行机会、整体完成效率、重要任务优先权，还是长期资源份额。

本次比较使用固定的到达顺序、准确的执行时间估计和单一 RR 时间片。实验验证了这些条件下的行为，未直接测量时间片变化、预测错误、动态到达和 I/O 阻塞的影响。

### 6.6 从实践结果发展新的理论假设

从实验中最值得继续追问的现象是，P4 每次都被正确选中，为什么系统仍可能出现问题？原有规则只考虑“当前谁最重要”，因此 P0 等待 1 tick 和等待 500 ticks 对选择结果没有任何影响。若系统还要求每个进程最终都能运行，决策就需要利用等待历史。

**方向一：从静态优先级到优先级老化。** 设 Wᵢ 为进程本次连续就绪等待时间，获得 CPU 后清零。可以尝试使用以下规则：

```text
有效优先级ᵢ = 基础优先级ᵢ + α × Wᵢ
```

在仅有 P0 和 P4 竞争的简化情形下，两者基础优先级相差 4。若 P4 连续运行、其等待时间保持为零，P0 等待超过 4/α ticks 后，有效优先级就会超过 P4。实际切换还要等到调度点。这个推导给出了可以检验的预测：增大 α 应当缩短低优先级进程的首次等待，同时可能减少高优先级进程的 CPU 份额。下一轮可以固定负载，只改变 α，同时记录最长等待和 P4 份额，再判断怎样的参数能兼顾两个目标。

**方向二：从长期比例到短期误差。** 第 300 tick 完全符合比例，第 500 tick 却出现偏差。这使我把问题从“窗口越长是否越准”改为“偏差的上界与时间片有何关系”。设每个进程的累计运行时间与理论值之差始终不超过 C 个时间片，则对于五个进程，份额偏差满足 E(T) ≤ 5Cq / (2T)。这个结论依赖前提，现有数据没有证明常数 C 存在。后续可以改变时间片和权重，记录各时刻最大的绝对偏差，寻找反例，再结合 Stride 的选择规则分析能否给出上界。

两条方向对应两种不同的理论发展方式。第一条从实践暴露的需求中发现遗漏的状态，进而修改决策规则。第二条保留原有规则，把模糊的长期趋势改写为可验证的定量命题。

## 7. 成员 A 的 Spec、Prompt 与调试记录

以下按实际任务和对话整理可复现的完整提示词，合并了多轮补充要求，未逐字转录聊天记录。各项 Spec 先规定输入状态、允许的修改和验收条件，再将这些条件写入 Prompt。

### 7.1 前序迁移与模块一

**Spec。** 保留 Lab 5 已有的进程与内存管理逻辑。新进程的调度字段初值确定，尚未入队。每次时钟中断只更新一次计数，当前进程有效时向调度框架传递节拍。时间片耗尽后能够请求调度。

**Prompt。**

> 请基于我迁移好的 uCore Lab 6 代码，在 kern/process/proc.c 的 alloc_proc() 中找到 lab6 function1-1 标记，按 proc.h 的实际字段初始化 rq、run_link、time_slice、lab6_run_pool、lab6_stride 和 lab6_priority，保留之前实验的初始化，不要提前入队。为 SJF 单独新增 expected_runtime，默认使用无符号最大值。再在 kern/trap/trap.c 的 interrupt_handler() 中找到 lab6 function1-2 标记，保留其他中断处理，在 IRQ_S_TIMER 中安排下一次时钟、递增 ticks，并在 current 有效时调用 sched_class_proc_tick(current)。检查返回用户态前的 need_resched 路径，不要在中断分支中写死 RR。保留原变量名和注释，按文件列出插入位置和最小改动，说明如何验收。

### 7.2 模块二：RR

**Spec。** 用双向循环链表维护 FIFO 顺序。每个就绪进程最多入队一次，队列计数与实际节点数一致。耗尽时间片后请求调度，允许重新选中当前进程。通过自动评测并用多个计算进程验证轮转顺序。

**Prompt。**

> 请阅读 kern/schedule/sched.h、sched.c、default_sched.c 以及 kern/process/proc.h，按已有函数签名完成 Round Robin。只修改 RR 需要的代码，保留实验标记、原变量名和已有注释。RR_init 初始化队列及计数，尊重已配置的最大时间片。RR_enqueue 排除 idle 和重复入队，时间片无效时补满，保留合法剩余值，使用 list_add_before 从队尾插入，同步更新 rq 和 proc_num。RR_pick_next 在空队列返回 NULL，否则用 le2proc 取队首，不在选择时删除。RR_dequeue 校验归属和计数，用 list_del_init 摘链，清空归属并减少计数。RR_proc_tick 每个 tick 最多扣一次，防止无符号下溢，耗尽时设置 need_resched。用 default_sched_class 登记五个函数，沿用框架的 schedule 和 proc_run。说明空队列、单进程、提前阻塞、时间片耗尽时的行为，并给出 make grade 和 QEMU 多进程测试方法。只列出需要改动的位置、代码与理由。

### 7.3 Challenge 1：公共接口与评价实验

**Spec。** 将预计时间与实际工作量分离。五个子进程统一就绪，固定工作量模式记录个体时间与全局切换次数，固定窗口模式记录截止各采样点的 CPU 分配。所有策略共用同一套统计口径。

**Prompt。**

> 在现有五种调度类的基础上，保留原变量名和各算法的选择逻辑。补充 lab6_set_expt 的用户封装、系统调用分发及内核设置函数。新增 user/sched_test.c，创建五个计算型子进程，设置参数后通过 sched_barrier 同步启动，按测试编号入队，避免当前进程重复入队。内核统一记录 arrival、first、finish、run、wait、dispatch，并区分 schedule 次数与实际 switch 次数。第一组工作量依次设为 100、50、10、20、30 ticks，预计时间与实际值一致。第二组工作量均为 1000 ticks，权重为 1 至 5，在 10、25、50、100、200、300、500 ticks 保存累计运行时间。先保存快照再统一输出，结束后让父进程回收所有子进程。给出最小修改位置、测试命令和预期现象，说明父进程与收尾阶段如何影响统计。

### 7.4 调试记录

**实际故障：自动评测只得到 30/60。** 第一次运行时，RR 和 Stride 检查均显示 OK，输出检查也通过，但结果检查缺少以下两行：

```text
all user-mode processes have quit.
init check memory pass.
```

两条信息都来自进程回收后的检查阶段，因此我沿着内核是否正常执行到收尾阶段排查。迁移代码中保留了 Lab 3 在 `DEBUG_GRADE` 下达到 100 ticks 就提前终止的逻辑。该逻辑适合早期时钟测试，会截断运行时间更长的 Lab 6 测试。去掉提前终止条件，保留持续定时和节拍处理，重新运行后得到 60/60。这是前序代码与当前验收条件的冲突，不能仅凭失败输出归因于 AI 生成的 RR 函数。

**联调时预防的两个问题。** 屏障释放时最后到达的进程也已被统一入队，因此 `schedule()` 重新入队前要检查 `current->rq == NULL`，否则存在重复挂链风险。窗口结束后还要调度其他进程完成退出，因此先冻结采样，再用 `[SAMPLE]` 分析窗口内的份额。两者是实现时处理的边界条件，未作为独立的已复现故障统计。

## 8. 实验知识点与 OS 原理的对应关系

| OS 原理 | 本实验中的体现 | 联系与差异 |
| --- | --- | --- |
| 进程状态与就绪队列 | `PROC_RUNNABLE`、`current`、`rq` | 教材通常区分就绪和运行。uCore 中两者可以共享状态值，需结合当前进程和队列归属判断 |
| 调度机制与策略分离 | `schedule()` 与 `sched_class` | 框架决定何时组织调度，策略决定候选顺序。这里通过编译配置选择具体策略 |
| 抢占与时钟中断 | `proc_tick`、`need_resched` | 时间片耗尽产生请求，实际调度还取决于执行路径是否到达调度点 |
| 上下文切换 | `proc_run()`、`switch_to()` | 调度给出选择，切换负责恢复执行现场。再次选中当前进程时无需切换 |
| 等待、响应与周转 | 屏障、时间戳和累计计数 | 实验将首次得到 CPU 作为首次响应，真实交互程序还需要执行到产生可见输出 |
| 公平性与饥饿 | RR、Priority、Stride 的窗口数据 | 等份、按权重分配和严格优先代表不同目标。一次有限采样无法证明长期性质 |

## 9. 本实验尚未覆盖的重要 OS 原理

- **多核调度与处理器亲和性。** 多核系统还要决定进程在哪个核运行，并权衡迁移、缓存局部性与负载均衡。本实验只观察单 CPU 上的选择顺序。
- **实时调度与可调度性分析。** 实时系统要结合周期、最坏执行时间和截止期判断能否按时完成。普通优先级本身不能提供截止期保证。
- **优先级反转与优先级继承。** 高优先级进程可能等待低优先级进程持有的锁。本次计算负载没有构造锁依赖，无法观察由资源依赖造成的反转。
- **动态负载与多级反馈队列。** 真实系统可根据历史 CPU 使用和阻塞行为推测任务特性。本实验使用预先指定的工作量、预计时间与权重，尚未验证在线学习和动态调整策略。
