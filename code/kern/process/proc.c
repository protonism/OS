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

#include <clock.h>
#include <sbi.h>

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

// 2413073 thc
void lab6_set_expected_runtime(uint32_t expected_runtime){
    cprintf("set expected runtime to %u\n", expected_runtime);
    current->expected_runtime = expected_runtime;
}

void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %u\n", priority);
    current->lab6_priority = priority == 0 ? 1 : priority;
}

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


// lab5 添加进程控制逻辑 -lzs
int
do_yield(void)
{
    // 申请重新调度。trap() 在准备返回用户态时会检查这个标志
    current->need_resched = 1;
    return 0;
}

int
do_kill(int pid)
{
    bool intr_flag;
    int ret = -E_INVAL;

    // 在同一个关中断区内完成查找、设置退出标志和必要的唤醒
    local_intr_save(intr_flag);
    struct proc_struct *proc = find_proc(pid);

    // find_proc 已经拒绝了 PID 0（idle）和其他越界 PID
    // init 负责回收孤儿进程，僵尸进程则已经退出
    if (proc == NULL || proc == initproc || proc->state == PROC_ZOMBIE) {
        goto out;
    }
    if (proc->flags & PF_EXITING) {
        ret = -E_KILLED;
        goto out;
    }

    // 记录退出请求，由目标进程在自己的执行上下文里调用 do_exit
    proc->flags |= PF_EXITING;

    // 可中断的等待可以提前结束，例如正在 wait 的进程需要醒来检查退出标志
    if (proc->state == PROC_SLEEPING && (proc->wait_state & WT_INTERRUPTED)) {
        wakeup_proc(proc);
    }
    ret = 0;

out:
    // 成功和失败共用出口，恢复进入临界区前的中断状态
    local_intr_restore(intr_flag);
    return ret;
}

int
do_exit(int error_code)
{
    // idle 是调度器的兜底进程，init 负责接管孤儿进程
    if (current == idleproc || current == initproc) {
        panic("idleproc or initproc cannot exit.\n");
    }

    struct mm_struct *mm = current->mm;
    if (mm != NULL) {
        // CPU 还在使用当前页表，先切回内核页表，再释放旧页表
        assert(mm_count(mm) > 0);
        current->pgdir = boot_pgdir_pa;
        lsatp(current->pgdir);
        flush_tlb();
        current->mm = NULL;

        // 共享同一个 mm 的进程可能还在运行，最后一个引用负责释放
        if (mm_count_dec(mm) == 0) {
            exit_mmap(mm);  // 撤销用户映射，释放下级页表
            put_pgdir(mm);  // 释放根页表
            mm_destroy(mm); // 释放 VMA 和 mm 本身
        }
    }

    // 保存退出码、更新进程树和唤醒父进程在同一个关中断区完成
    bool intr_flag;
    local_intr_save(intr_flag);

    // Lab6 记录进程完成时间
    current->stats.finish_time = ticks;
    // Lab6 输出进程统计信息
    print_sched_stats(current);

    current->exit_code = error_code;
    current->state = PROC_ZOMBIE;

    struct proc_struct *parent = current->parent;
    if (parent != NULL && parent->state == PROC_SLEEPING &&
        parent->wait_state == WT_CHILD) {
        wakeup_proc(parent);
    }

    while (current->cptr != NULL) {
        // 摘下当前进程的第一个孩子。optr 指向下一个更年长的兄弟
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        if (current->cptr != NULL) {
            current->cptr->yptr = NULL;
        }

        // 把这个孩子插到 init 的子链表头，修好两个方向的兄弟指针
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL) {
            child->optr->yptr = child;
        }
        initproc->cptr = child;

        // 如果接管的孩子已经是僵尸，唤醒正在等待的 init 来回收
        if (child->state == PROC_ZOMBIE && initproc->state == PROC_SLEEPING &&
            initproc->wait_state == WT_CHILD) {
            wakeup_proc(initproc);
        }
    }
    local_intr_restore(intr_flag);

    // 调度器只选可运行进程。僵尸执行到 schedule 后应当永远离开 CPU
    schedule();
    panic("do_exit: zombie process resumed.\n");
}


// lab5 function2: 等待子进程退出，并回收它留下的内核资源 -lzs
int
do_wait(int pid, int *code_store)
{
    if (pid < 0 || pid >= MAX_PID) {
        return -E_BAD_PROC;
    }

    // NULL 表示只回收子进程。给了地址时，先检查它是否属于可写区间
    if (code_store != NULL &&
        !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(*code_store), 1)) {
        return -E_INVAL;
    }

    for (;;) {
        bool intr_flag;
        local_intr_save(intr_flag);

        // do_kill 可能把我们从 WT_CHILD 唤醒，醒来后先处理退出请求
        if (current->flags & PF_EXITING) {
            local_intr_restore(intr_flag);
            return do_exit(-E_KILLED);
        }

        // pid 为 0 等任意子进程，否则只等指定的直接子进程
        struct proc_struct *child = (pid == 0) ? current->cptr : find_proc(pid);
        if (child == NULL || child->parent != current) {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }

        if (pid == 0) {
            while (child != NULL && child->state != PROC_ZOMBIE) {
                child = child->optr;
            }
        } else if (child->state != PROC_ZOMBIE) {
            child = NULL;
        }

        if (child == NULL) {
            // 确认没有僵尸和登记睡眠都在关中断区，避免错过子进程的唤醒
            current->state = PROC_SLEEPING;
            current->wait_state = WT_CHILD;
            schedule();
            local_intr_restore(intr_flag);
            continue; // 唤醒只表示需要重新检查，可能是子进程退出，也可能是 kill
        }

        // 先写回退出码。写回失败时保留僵尸，允许父进程换个地址再等
        if (code_store != NULL &&
            !copy_to_user(current->mm, code_store, &child->exit_code, sizeof(*code_store))) {
            local_intr_restore(intr_flag);
            return -E_INVAL;
        }

        // 先解除 PID、全局链表和亲属关系的登记，再释放内核栈与 PCB
        unhash_proc(child);
        remove_links(child);
        local_intr_restore(intr_flag);

        put_kstack(child);
        kfree(child);
        return 0;
    }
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

// Lab5 function2: construct a new user address space, independently of current->mm. -- 2413073 thc 
static int load_icode(const unsigned char *binary, size_t size, 
    struct mm_struct **mm_store, uintptr_t *entry_store) 
{
    struct elfhdr elf;
    if (size < sizeof(elf)) {
        return -E_INVAL_ELF;
    }
    memcpy(&elf, binary, sizeof(elf));

    // The Lab5 user programs are little-endian RV64 executable ELF files.
    if (elf.e_magic != ELF_MAGIC || elf.e_elf[0] != 2 ||
        elf.e_elf[1] != 1 || elf.e_elf[2] != 1 ||
        elf.e_type != 2 || elf.e_machine != 243 ||
        elf.e_phentsize != sizeof(struct proghdr) || elf.e_phnum == 0 ||
        elf.e_phoff > size || elf.e_phnum > (size - elf.e_phoff) / sizeof(struct proghdr)) {
        return -E_INVAL_ELF;
    }

    int ret = -E_NO_MEM;
    struct mm_struct *mm = mm_create();
    if (mm == NULL) {
        return ret;
    }
    if (setup_pgdir(mm) != 0) {
        goto bad_mm;
    }

    bool entry_valid = 0;
    const uintptr_t stack_bottom = USTACKTOP - USTACKSIZE;
    for (size_t i = 0; i < elf.e_phnum; i++) {
        struct proghdr ph;
        memcpy(&ph, binary + elf.e_phoff + i * sizeof(ph), sizeof(ph));
        if (ph.p_type != ELF_PT_LOAD) {
            continue;
        }
        ret = -E_INVAL_ELF;
        if (ph.p_filesz > ph.p_memsz || ph.p_offset > size ||
            ph.p_filesz > size - ph.p_offset) {
            goto bad_pgdir;
        }
        if (ph.p_memsz == 0) {
            continue;
        }
        if (ph.p_va < USERBASE || ph.p_va >= stack_bottom ||
            ph.p_memsz > stack_bottom - ph.p_va) {
            goto bad_pgdir;
        }

        uintptr_t start = ROUNDDOWN(ph.p_va, PGSIZE);
        uintptr_t end = ROUNDUP(ph.p_va + ph.p_memsz, PGSIZE);
        uintptr_t file_end = ph.p_va + ph.p_filesz;

        // mm_map expects non-overlapping, page-aligned VMAs. Check the whole
        // range first (find_vma alone only detects a VMA containing start).
        list_entry_t *list = &mm->mmap_list, *le = list;
        while ((le = list_next(le)) != list) {
            struct vma_struct *vma = le2vma(le, list_link);
            if (start < vma->vm_end && end > vma->vm_start) {
                goto bad_pgdir;
            }
        }

        uint32_t vm_flags = 0, perm = PTE_U;
        if (ph.p_flags & ELF_PF_R) {
            vm_flags |= VM_READ;
            perm |= PTE_R;
        }
        if (ph.p_flags & ELF_PF_W) {
            // Sv39 does not allow a writable leaf without read permission.
            vm_flags |= VM_READ | VM_WRITE;
            perm |= PTE_R | PTE_W;
        }
        if (ph.p_flags & ELF_PF_X) {
            vm_flags |= VM_EXEC;
            perm |= PTE_X;
        }
        if (vm_flags == 0) {
            goto bad_pgdir;
        }
        if ((ret = mm_map(mm, start, end - start, vm_flags, NULL)) != 0) {
            goto bad_pgdir;
        }

        // Allocate every page touched by p_memsz, clear it, then copy only
        // the file-backed intersection. This also handles partial-page BSS.
        for (uintptr_t va = start; va < end; va += PGSIZE) {
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            if (page == NULL) {
                ret = -E_NO_MEM;
                goto bad_pgdir;
            }
            unsigned char *kva = page2kva(page);
            memset(kva, 0, PGSIZE);
            uintptr_t lo = va > ph.p_va ? va : ph.p_va;
            uintptr_t hi = va + PGSIZE < file_end ? va + PGSIZE : file_end;
            if (lo < hi) {
                memcpy(kva + (lo - va), binary + ph.p_offset + (lo - ph.p_va), hi - lo);
            }
        }
        if ((vm_flags & VM_EXEC) && elf.e_entry >= ph.p_va &&
            elf.e_entry < ph.p_va + ph.p_memsz) {
            entry_valid = 1;
        }
    }

    if (!entry_valid) {
        ret = -E_INVAL_ELF;
        goto bad_pgdir;
    }

    // Lab5 has no demand-paged user stack yet. Reserve the full stack and
    // eagerly map its usable pages, leaving the lowest page as a guard.
    if ((ret = mm_map(mm, stack_bottom, USTACKSIZE,
                      VM_READ | VM_WRITE | VM_STACK, NULL)) != 0) {
        goto bad_pgdir;
    }
    for (uintptr_t va = stack_bottom + PGSIZE; va < USTACKTOP; va += PGSIZE) {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, PTE_U | PTE_R | PTE_W);
        if (page == NULL) {
            ret = -E_NO_MEM;
            goto bad_pgdir;
        }
        memset(page2kva(page), 0, PGSIZE);
    }

    *mm_store = mm;
    *entry_store = elf.e_entry;
    return 0;

bad_pgdir:
    exit_mmap(mm);
    put_pgdir(mm);
bad_mm:
    mm_destroy(mm);
    return ret;
}

// Validate both the declared memory range and actual readable user pages.
static bool exec_source_check(struct mm_struct *mm, const void *src, size_t len)
{
    uintptr_t start = (uintptr_t)src;
    if (len == 0 || start + len < start || !user_mem_check(mm, start, len, 0)) {
        return 0;
    }
    if (mm != NULL) {
        for (uintptr_t va = ROUNDDOWN(start, PGSIZE); va < start + len; va += PGSIZE) {
            pte_t *pte = get_pte(mm->pgdir, va, 0);
            if (pte == NULL || (*pte & (PTE_V | PTE_U | PTE_R)) != (PTE_V | PTE_U | PTE_R)) {
                return 0;
            }
        }
    }
    return 1;
}

// Replace the current image only after its new address space is complete.
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *old_mm = current->mm, *mm;
    uintptr_t entry;
    char local_name[PROC_NAME_LEN + 1] = {0};
    if (len > PROC_NAME_LEN) {
        len = PROC_NAME_LEN;
    }
    if (!exec_source_check(old_mm, name, len) ||
        !exec_source_check(old_mm, binary, size)) {
        return -E_INVAL;
    }
    memcpy(local_name, name, len);

    int ret = load_icode(binary, size, &mm, &entry);
    if (ret != 0) {
        return ret;
    }

    // The syscall runs with interrupts disabled. kernel_execve uses the
    // same convention before calling here from a kernel thread.
    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);
    flush_tlb();
    if (old_mm != NULL && mm_count_dec(old_mm) == 0) {
        exit_mmap(old_mm);
        put_pgdir(old_mm);
        mm_destroy(old_mm);
    }

    struct trapframe *tf = current->tf;
    assert(tf != NULL);
    memset(tf, 0, sizeof(*tf));
    tf->gpr.sp = USTACKTOP;
    tf->epc = entry;
    // sret selects U mode (SPP=0) and enables interrupts from SPIE.
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE | SSTATUS_SUM)
                 & ~(SSTATUS_SPP | SSTATUS_SIE);
    set_proc_name(current, local_name);
    asm volatile("fence.i" ::: "memory");
    return 0;
}

// S-mode ecall is reserved for the SBI. Enter the same exec implementation
// directly, then use the existing trap return path to enter U mode.
static int kernel_execve(const char *name, unsigned char *binary, size_t size){
    bool intr_flag;
    local_intr_save(intr_flag);
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret == 0) {
        forkrets(current->tf);
        panic("kernel_execve: returned from user entry.\n");
    }
    local_intr_restore(intr_flag);
    return ret;
}

static int user_main(void *arg){
#if defined(TEST) && defined(TESTSTART) && defined(TESTSIZE)
    int ret = KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    int ret = KERNEL_EXECVE(hello);
#endif
    panic("user_main: kernel_execve failed: %d.\n", ret);
}

#ifdef TEST_COW
void check_cow(void);
#endif

// init_main creates the first user process and reaps all its descendants.
static int init_main(void *arg){
#ifdef TEST_COW
    check_cow();
#endif
    // Count free space in both allocators before starting the user process.
    size_t free_before = nr_free_pages() * PGSIZE + kmalloc_free_bytes();

    if (kernel_thread(user_main, NULL, 0) <= 0) {
        panic("create user_main failed.\n");
    }
    int ret;
    while ((ret = do_wait(0, NULL)) == 0) {
        // Reap children until none remain; do_wait blocks when necessary.
    }
    assert(ret == -E_BAD_PROC);
    cprintf("all user-mode processes have quit.\n");
    print_sched_summary();
    
    assert(current == initproc && initproc->cptr == NULL);
    assert(nr_process == 2);
    assert(list_next(&proc_list) == &initproc->list_link);
    assert(list_prev(&proc_list) == &initproc->list_link);

    assert(nr_free_pages() * PGSIZE + kmalloc_free_bytes() == free_before);

    cprintf("init check memory pass.\n");

    #ifdef DEBUG_GRADE // 避免测试长时间等待
        sbi_shutdown();
    #endif

    // init is permanent; after reaping its last child, let idle run.
    while (1) {
        bool intr_flag;
        local_intr_save(intr_flag);
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
        local_intr_restore(intr_flag);
    }
}

//LAB4 YOUR CODE PART 2
// 2413073 thc

//lab4 请补充你在lab4中的代码
//lab5 function2 YOUR CODE update alloc_proc
// 分配并初始化PCB - thc
static struct proc_struct *alloc_proc(void){
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct)); // 为
    
    if (proc == NULL) return NULL;

    // Also zeroes the run queue pointer, time slice, and stride.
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
    list_init(&proc->run_link);
    skew_heap_init(&proc->lab6_run_pool);
    proc->rq = NULL;
    proc->time_slice = 0;
    proc->lab6_stride = 0;
    proc->lab6_priority = 1;
    proc->expected_runtime = (uint32_t) - 1; // 未指定预计时间默认排最后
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

//lab5 function3 2413523 update copy_mm
// 为新进程建立地址空间
// CLONE_VM 表示线程共享父进程的 mm；否则普通 fork 需要复制一份独立的 mm。
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc) {
    struct mm_struct *mm, *oldmm = current->mm;

    // 1. 共享地址空间（线程）：直接复用父进程的 mm，只增加引用计数。
    //    kernel_thread 从内核线程发起时 oldmm 为 NULL，继续使用内核页表。
    if (clone_flags & CLONE_VM) {
        mm = oldmm;
        if (mm != NULL) {
            mm_count_inc(mm);
        }
        proc->mm = mm;
        proc->pgdir = (mm == NULL) ? boot_pgdir_pa : PADDR(mm->pgdir);
        return 0;
    }

    // 2. 内核线程没有用户地址空间需要复制
    if (oldmm == NULL) {
        proc->mm = NULL;
        proc->pgdir = boot_pgdir_pa;
        return 0;
    }

    // 3. 普通 fork：新建 mm 和独立的根页表，再复制 vma 与页面
    if ((mm = mm_create()) == NULL) {
        return -E_NO_MEM;
    }
    if (setup_pgdir(mm) != 0) {
        mm_destroy(mm);
        return -E_NO_MEM;
    }

    // 复制期间持有父进程的 mm 锁，避免父进程同时修改 vma 或页表；
    // 共享分支不复制映射，无需加锁。
    lock_mm(oldmm);
    int ret = dup_mmap(mm, oldmm);
    unlock_mm(oldmm);

    if (ret != 0) {
        // dup_mmap 可能已复制了部分映射，按 exec 失败路径完整撤销
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return ret;
    }

    // 新 mm 的引用计数由 0 变为 1，归子进程所有
    mm_count_inc(mm);
    proc->mm = mm;
    // satp 需要根页表的物理地址
    proc->pgdir = PADDR(mm->pgdir);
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
    int pid = kernel_thread(init_main, NULL, 0);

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
