#include <defs.h>
#include <unistd.h>
// #include <stdarg.h> lab5 注释掉 -lzs
#include <syscall.h>

// #define MAX_ARGS lab5注释掉 -lzs           5


//lab5 修改 static inline syscall() -lzs
static inline int
syscall(uintptr_t num, uintptr_t arg0, uintptr_t arg1, uintptr_t arg2,
        uintptr_t arg3, uintptr_t arg4)
{
    // Lab 5 的约定是 a0 放调用号，a1 到 a5 放参数
    register uintptr_t a0 asm("a0") = num;
    register uintptr_t a1 asm("a1") = arg0;
    register uintptr_t a2 asm("a2") = arg1;
    register uintptr_t a3 asm("a3") = arg2;
    register uintptr_t a4 asm("a4") = arg3;
    register uintptr_t a5 asm("a5") = arg4;

    // +r 表示 a0 既是输入也是输出。memory 告诉编译器内核可能读写内存
    asm volatile("ecall"
                 : "+r"(a0)
                 : "r"(a1), "r"(a2), "r"(a3), "r"(a4), "r"(a5)
                 : "memory");

    return (int)a0;
}

// lab5 中syscall 接收一个调用号和五个参数。没有用到的参数位置填 0 -lzs
int
sys_exit(int64_t error_code)
{
    return syscall(SYS_exit, (uintptr_t)error_code, 0, 0, 0, 0);
}

int
sys_fork(void)
{
    return syscall(SYS_fork, 0, 0, 0, 0, 0);
}

int
sys_wait(int64_t pid, int *store)
{
    // 第一个参数是要等的 PID，第二个参数是接收退出码的地址
    return syscall(SYS_wait, (uintptr_t)pid, (uintptr_t)store, 0, 0, 0);
}

int
sys_yield(void)
{
    return syscall(SYS_yield, 0, 0, 0, 0, 0);
}

int
sys_kill(int64_t pid)
{
    return syscall(SYS_kill, (uintptr_t)pid, 0, 0, 0, 0);
}

int
sys_getpid(void)
{
    return syscall(SYS_getpid, 0, 0, 0, 0, 0);
}

int
sys_putc(int64_t c)
{
    return syscall(SYS_putc, (uintptr_t)c, 0, 0, 0, 0);
}

int
sys_pgdir(void)
{
    return syscall(SYS_pgdir, 0, 0, 0, 0, 0);
}

int
sys_gettime(void)
{
    return syscall(SYS_gettime, 0, 0, 0, 0, 0);
}

void
sys_lab6_set_priority(uint64_t priority)
{
    syscall(SYS_lab6_set_priority, (uintptr_t)priority, 0, 0, 0, 0);
}

// 2413073 thc
int
sys_lab6_set_expt(uint64_t expected_runtime)
{
    return syscall(SYS_lab6_set_expt, (uintptr_t)expected_runtime, 0, 0, 0, 0);
}

int sys_sched_barrier(uint32_t id, uint32_t workload)
{
    return syscall(SYS_sched_barrier, (uintptr_t)id, (uintptr_t)workload, 0, 0, 0);
}