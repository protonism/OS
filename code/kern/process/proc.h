#ifndef __KERN_PROCESS_PROC_H__
#define __KERN_PROCESS_PROC_H__

#include <defs.h>
#include <list.h>
#include <trap.h>
#include <memlayout.h>
#include <skew_heap.h>

// 2413073 thc -- 性能统计
struct sched_stats {
    bool arrived;            // 是否已经首次就绪
    uint64_t arrival_time;   // 首次就绪时间
    uint64_t first_run_time; // 首次获得 CPU 的时间
    uint64_t finish_time;    // 完成时间

    uint64_t ready_time;     // 最近一次入队时间
    uint64_t wait_time;      // 累计等待时间
    uint64_t run_time;       // 累计运行时间

    uint32_t dispatch_count; // 被选中的次数
    bool started;            // 是否已经运行过
};

// process's state in his life cycle
enum proc_state
{
    PROC_UNINIT = 0, // uninitialized
    PROC_SLEEPING,   // sleeping
    PROC_RUNNABLE,   // runnable(maybe running)
    PROC_ZOMBIE,     // almost dead, and wait parent proc to reclaim his resource
};

struct context
{
    uintptr_t ra;
    uintptr_t sp;
    uintptr_t s0;
    uintptr_t s1;
    uintptr_t s2;
    uintptr_t s3;
    uintptr_t s4;
    uintptr_t s5;
    uintptr_t s6;
    uintptr_t s7;
    uintptr_t s8;
    uintptr_t s9;
    uintptr_t s10;
    uintptr_t s11;
};

#define PROC_NAME_LEN 15
#define MAX_PROCESS 4096
#define MAX_PID (MAX_PROCESS * 2)

extern list_entry_t proc_list;

struct run_queue;

struct proc_struct
{
    enum proc_state state;        // Process state
    int pid;                      // Process ID
    int runs;                     // the running times of Proces
    uintptr_t kstack;             // Process kernel stack
    volatile bool need_resched;   // bool value: need to be rescheduled to release CPU?
    struct proc_struct *parent;   // the parent process
    struct mm_struct *mm;         // Process's memory management field
    struct context context;       // Switch here to run process
    struct trapframe *tf;         // Trap frame for current interrupt
    uintptr_t pgdir;              // the base addr of Page Directroy Table(PDT)
    uint32_t flags;               // Process flag
    char name[PROC_NAME_LEN + 1]; // Process name
    list_entry_t list_link;       // Process link list
    list_entry_t hash_link;       // Process hash list
    int exit_code;                // exit code (be sent to parent proc)
    uint32_t wait_state;          // waiting state
    struct proc_struct *cptr, *yptr, *optr; // relations between processes
    struct run_queue *rq;
    list_entry_t run_link;
    int time_slice;
    skew_heap_entry_t lab6_run_pool;
    uint32_t lab6_stride;
    uint32_t lab6_priority;

    // 2413073 thc-- SJF 预计执行时间，单位为tick 
    uint32_t expected_runtime;

    struct sched_stats stats;

    // 2413073 thc Lab6 测试相关状态
    uint32_t test_id;       // 测试进程编号
    uint32_t workload;      // 实际需要获得的CPU时间
    bool test_active;       // 是否已经开始正式测试
};

#define PF_EXITING 0x00000001 // getting shutdown
#define WT_INTERRUPTED 0x80000000 // the wait state could be interrupted
#define WT_CHILD (0x00000001 | WT_INTERRUPTED)

#define WT_BARRIER (0x00000002 | WT_INTERRUPTED) // 新增阻塞

#define le2proc(le, member) \
    to_struct((le), struct proc_struct, member)

extern struct proc_struct *idleproc, *initproc, *current;

void proc_init(void);
void proc_run(struct proc_struct *proc);
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);

char *set_proc_name(struct proc_struct *proc, const char *name);
char *get_proc_name(struct proc_struct *proc);
void cpu_idle(void) __attribute__((noreturn));

void lab6_set_expected_runtime(uint32_t expected_runtime);
void lab6_set_priority(uint32_t priority);

struct proc_struct *find_proc(int pid);
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf);
int do_exit(int error_code);
int do_yield(void);
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
int do_wait(int pid, int *code_store);
int do_kill(int pid);

#endif /* !__KERN_PROCESS_PROC_H__ */
