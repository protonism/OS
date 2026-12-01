#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}


// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);  // 分配一页给进程栈
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);   // 栈的虚拟地址
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}


// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function4 YOUR CODE
// do_exit - called by sys_exit
//   1. call exit_mmap & put_pgdir & mm_destroy to free the almost all memory space of process
//   2. set process' state as PROC_ZOMBIE, then call wakeup_proc(parent) to ask parent reclaim itself.
//   3. call scheduler to switch to other process
int do_exit(int error_code)
{
    panic("process exit!!.\n");
}

//lab5 function3 YOUR CODE

#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)

//lab5 function2 YOUR CODE
// init_main - the second kernel thread used to create user_main kernel threads
static int
init_main(void *arg)
{
    cprintf("this initproc, pid = %d, name = \"%s\"\n", current->pid, get_proc_name(current));
    cprintf("To U: \"%s\".\n", (const char *)arg);
    cprintf("To U: \"en.., Bye, Bye. :)\"\n");
    return 0;
}

//LAB4 YOUR CODE PART 2
// 2413073 thc

//lab4 请补充你在lab4中的代码
//lab5 function2 YOUR CODE update alloc_proc
// 分配并初始化PCB - thc
static struct proc_struct *alloc_proc(void){
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct)); // 为
    
    if (proc == NULL) return NULL;

    memset(proc, 0, sizeof(struct proc_struct));

    proc->state = PROC_UNINIT; // 标记未初始化
    proc->pid = -1;
    proc->runs = 0;
    proc->kstack = 0;
    proc->need_resched = 0;
    proc->parent = NULL;
    proc->mm = NULL;    // 没有独立的用户虚拟地址空间
    proc->tf = NULL;
    proc->pgdir = boot_pgdir_pa;    // 使用已有的内核页表
    proc->flags = 0;
    proc->name[0] = '\0';

    list_init(&proc->list_link);
    list_init(&proc->hash_link);

    return proc;
}

//lab5 function2 YOUR CODE
// 真正在内核内存中分配一块空间给线程执行，并且设置好上下文以及中断帧 -- thc
static void copy_thread(struct proc_struct *proc, uintptr_t esp, struct trapframe *tf){
    // 在新线程内核栈顶部预留 trapframe 空间
    proc->tf = (struct trapframe *)
        (proc->kstack + KSTACKSIZE - sizeof(struct trapframe));

    // 复制 kernel_thread 准备的初始执行现场
    *(proc->tf) = *tf;

    // 子进程的 fork 返回值为 0
    proc->tf->gpr.a0 = 0;

    // 设置恢复后的栈指针
    proc->tf->gpr.sp =
        (esp == 0) ? (uintptr_t)proc->tf : esp;

    // 第一次上下文切换后的入口
    proc->context.ra = (uintptr_t)forkret;

    // switch_to 恢复时使用的栈指针
    proc->context.sp = (uintptr_t)proc->tf;
}

//lab5 function3 YOUR CODE update copy_mm
// thc
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc) {
    assert(current->mm == NULL);
    return 0;
}

// do_fork核心就是要创建线程自己的栈、寄存器状态 -- thc
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf) {
    int ret = -E_NO_FREE_PROC;
    struct proc_struct *proc = NULL;

    // 超过最大进程数量
    if (nr_process >= MAX_PROCESS) {
        goto fork_out;
    }

    ret = -E_NO_MEM;

    // 1. 分配 PCB
    if ((proc = alloc_proc()) == NULL) {
        goto fork_out;
    }

    proc->parent = current;

    // 2. 分配内核栈
    if (setup_kstack(proc) != 0) {
        goto bad_fork_cleanup_proc;
    }

    // 3. 处理地址空间
    if (copy_mm(clone_flags, proc) != 0) {
        goto bad_fork_cleanup_kstack;
    }

    // 4. 构造新线程初始执行现场
    copy_thread(proc, stack, tf);

    // 5. 分配 PID，登记进程，屏蔽中断
    bool intr_flag;
    local_intr_save(intr_flag);

    proc->pid = get_pid();

    set_links(proc);
    hash_proc(proc);

    local_intr_restore(intr_flag);

    // 6. 将线程设为就绪态
    wakeup_proc(proc);

    ret = proc->pid;

fork_out:
    return ret;

bad_fork_cleanup_kstack:
    put_kstack(proc);

bad_fork_cleanup_proc:
    kfree(proc);
    goto fork_out;
}

//lab5 function2 YOUR CODE update kernel_thread
// 创建内核线程，共享内核代码，堆内存，但是有自己的栈和寄存器执行状态 -- thc
// int (*fn)(void *) - 函数指针
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags){
    // 创建中断描述符，后续进程调度进程会使用sret方式来进入下面创建的进程
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));

    // 记录线程入口函数与参数
    tf.gpr.s0 = (uintptr_t)fn;  // s0 记录跳转的函数地址
    tf.gpr.s1 = (uintptr_t)arg; // s1 记录传入的值

    // 设置内核态以及中断状态
    tf.status =
        (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE)
        & ~SSTATUS_SIE;

    // 首次恢复时进入的汇编入口
    tf.epc = (uintptr_t)kernel_thread_entry;

    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

// 初始化进程管理系统 -- thc
void proc_init(void){
    // 初始化进程链表
    list_init(&proc_list); 
    for (int i = 0;i < HASH_LIST_SIZE;i++){
        list_init(&hash_list[i]);
    }

    // 把当前执行流(kern_init)包装成 idleproc
    // 创建idle的PCB
    if ((idleproc = alloc_proc()) == NULL){
        panic("cannot alloc idleproc.\n");
    }

    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack; 
    idleproc->need_resched = 1;

    set_proc_name(idleproc, "idle");
    nr_process++;

    current = idleproc;

    // 创建 initproc，但不立即执行它
    int pid = kernel_thread(init_main, "Hello world!!", 0);

    if (pid <= 0) panic("create init_main failed.\n");

    initproc = find_proc(pid);
    assert(initproc != NULL);

    set_proc_name(initproc, "init");
    assert(idleproc->pid == 0);
    assert(initproc->pid == 1);
}

//LAB4 2413523 PART 3

// proc_run - 把 CPU 从当前进程切换到 proc 进程上运行
//   1. 更新 current 指针
//   2. 切换页表（写 satp）
//   3. 调用 switch_to 保存旧上下文、恢复新上下文
// 整个过程在关中断的状态下完成
void proc_run(struct proc_struct *proc){
    if (proc == current) return;

    bool intr_flag;
    struct proc_struct *prev = current, *next = proc;

    local_intr_save(intr_flag);
    {
        current = proc;

        // next->pgdir 保存页目录的物理地址。
        lsatp(next->pgdir);
        flush_tlb(); // 写 satp 不会自动刷新 TLB，需显式 sfence.vma

        switch_to(&(prev->context), &(next->context));
    }
    local_intr_restore(intr_flag);
}

// cpu_idle - idle 线程的执行主体
// 循环检查当前进程是否被要求重新调度，若有则调用 schedule() 切换出去；
// 没有可运行进程时 schedule() 会选回 idleproc，从而回到这里继续等待。
void cpu_idle(void){
    while (1) {
        if (current->need_resched) {
            schedule();
        }
    }
}
