#include <unistd.h>
#include <proc.h>
#include <syscall.h>
#include <trap.h>
#include <stdio.h>
#include <pmm.h>
#include <assert.h>
#include <clock.h>
// 添加头文件 -lzs
#include <error.h>
#include <sched.h>

/* Enable the dispatch table when the Lab5 syscall handlers are defined. */

/*
#if 0
static int (*syscalls[])(uint64_t arg[]) = {
    [SYS_exit]              sys_exit,
    [SYS_fork]              sys_fork,
    [SYS_wait]              sys_wait,
    [SYS_exec]              sys_exec,
    [SYS_yield]             sys_yield,
    [SYS_kill]              sys_kill,
    [SYS_getpid]            sys_getpid,
    [SYS_putc]              sys_putc,
    [SYS_pgdir]             sys_pgdir,
};

#define NUM_SYSCALLS        ((sizeof(syscalls)) / (sizeof(syscalls[0])))
#endif

*/

//lab5 function1 YOUR CODE -lzs
// 实现内核分发 -lzs
static int
sys_yield(uint64_t arg[])
{
    // yield 没有参数，直接转给进程控制层
    return do_yield();
}

static int
sys_kill(uint64_t arg[])
{
    // arg[0] 来自 a1。先检查 64 位原值，避免转成 int 时截断成另一个 PID
    if (arg[0] >= MAX_PID) {
        return -E_INVAL;
    }
    return do_kill((int)arg[0]);
}

static int
sys_getpid(uint64_t arg[]) {
    return current->pid;
}

static int
sys_exit(uint64_t arg[])
{
    // arg[0] 来自 a1，按接口传递有符号的 int 退出码
    return do_exit((int)arg[0]);
}

static int
sys_wait(uint64_t arg[])
{
    // a1 是 PID。先检查寄存器原值，避免截断后被误认成合法 PID 或 0
    if (arg[0] >= MAX_PID) {
        return -E_BAD_PROC;
    }

    // a2 是父进程接收退出码的地址，合法性由 do_wait 检查
    return do_wait((int)arg[0], (int *)(uintptr_t)arg[1]);
}

static int
sys_fork(uint64_t arg[])
{
    // 用本次 ecall 保存的用户现场创建子进程
    // epc 已经越过 ecall，子进程恢复后会从下一条指令继续
    struct trapframe *tf = current->tf;
    return do_fork(0, tf->gpr.sp, tf); // flags 为 0，走普通 fork
}

// -- thc
// SYS_exec: a1=name, a2=name length, a3=ELF bytes, a4=ELF size.
// do_execve validates the source ranges before accessing them.
static int
sys_exec(uint64_t arg[])
{
    return do_execve((const char *)(uintptr_t)arg[0], (size_t)arg[1],
                     (unsigned char *)(uintptr_t)arg[2], (size_t)arg[3]);
}

static int
sys_putc(uint64_t arg[])
{
    // 用户态 cprintf 逐字符传入 a1，内核负责输出到控制台
    cputchar((int)arg[0]);
    return 0;
}

static int
sys_pgdir(uint64_t arg[])
{
    // 无需用户参数，打印的是发起系统调用的当前进程的页表
    print_pgdir();
    return 0;
}

static int
sys_gettime(uint64_t arg[])
{
    // The clock ticks at 100 Hz.
    return (int)(ticks * 10);
}

static int
sys_lab6_set_priority(uint64_t arg[])
{
    lab6_set_priority((uint32_t)arg[0]);
    return 0;
}

// 2413073 thc
static int
sys_lab6_set_expt(uint64_t arg[])
{
    if (arg[0] == 0 || arg[0] >= 0xffffffffULL) {
        return -E_INVAL;
    }

    lab6_set_expected_runtime((uint32_t)arg[0]);
    return 0;
}

static int sys_sched_barrier(uint64_t arg[])
{
    if (arg[0] >= TEST_PROC_NUM || arg[1] == 0 || arg[1] > 0xffffffffULL) {
        return -E_INVAL;
    }

    return sched_barrier((uint32_t)arg[0], (uint32_t)arg[1]);
}

static int (*const syscalls[])(uint64_t arg[]) = {
    [SYS_getpid] = sys_getpid,
    [SYS_yield] = sys_yield,
    [SYS_kill] = sys_kill,
    [SYS_exit] = sys_exit,
    [SYS_wait] = sys_wait,
    [SYS_fork] = sys_fork,
    [SYS_exec] = sys_exec,
    [SYS_putc] = sys_putc,
    [SYS_pgdir] = sys_pgdir,
    [SYS_gettime] = sys_gettime,
    [SYS_lab6_set_priority] = sys_lab6_set_priority,
    [SYS_lab6_set_expt] = sys_lab6_set_expt, // lab6 新增
    [SYS_sched_barrier] = sys_sched_barrier,
};

#define NUM_SYSCALLS (sizeof(syscalls) / sizeof(syscalls[0]))

void
syscall(void) {
    struct trapframe *tf = current->tf;
    uintptr_t num = tf->gpr.a0;

    if (num >= NUM_SYSCALLS || syscalls[num] == NULL) {
        tf->gpr.a0 = (uintptr_t)-E_INVAL;
        return;
    }

    uint64_t args[] = {
        tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5,
    };
    tf->gpr.a0 = (uintptr_t)syscalls[num](args);
}
