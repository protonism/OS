#include <assert.h>
#include <clock.h>
#include <console.h>
#include <defs.h>
#include <error.h>
#include <kdebug.h>
#include <memlayout.h>
#include <mmu.h>
#include <proc.h>
#include <riscv.h>
#include <sched.h>
#include <stdio.h>
#include <trap.h>
#include <sbi.h>
#include <syscall.h>
#include <unistd.h>
#include <vmm.h>

#define TICK_NUM 100

static void print_ticks() {
    cprintf("%d ticks\n", TICK_NUM);
}

/* idt_init - initialize IDT to each of the entry points in kern/trap/vectors.S
 */
void idt_init(void) {
    extern void __alltraps(void);
    /* Set sscratch register to 0, indicating to exception vector that we are
     * presently executing in the kernel */
    write_csr(sscratch, 0);
    /* Set the exception vector address */
    write_csr(stvec, &__alltraps);
    /* Allow kernel to access user memory */
    set_csr(sstatus, SSTATUS_SUM);
}

/* trap_in_kernel - test if trap happened in kernel */
bool trap_in_kernel(struct trapframe *tf) {
    return (tf->status & SSTATUS_SPP) != 0;
}

void print_trapframe(struct trapframe *tf) {
    cprintf("trapframe at %p\n", tf);
    print_regs(&tf->gpr);
    cprintf("  status   0x%08x\n", tf->status);
    cprintf("  epc      0x%08x\n", tf->epc);
    // cprintf("  badvaddr 0x%08x\n", tf->badvaddr);
    cprintf("  tval     0x%08x\n", tf->tval);
    cprintf("  cause    0x%08x\n", tf->cause);
}

void print_regs(struct pushregs *gpr) {
    cprintf("  zero     0x%08x\n", gpr->zero);
    cprintf("  ra       0x%08x\n", gpr->ra);
    cprintf("  sp       0x%08x\n", gpr->sp);
    cprintf("  gp       0x%08x\n", gpr->gp);
    cprintf("  tp       0x%08x\n", gpr->tp);
    cprintf("  t0       0x%08x\n", gpr->t0);
    cprintf("  t1       0x%08x\n", gpr->t1);
    cprintf("  t2       0x%08x\n", gpr->t2);
    cprintf("  s0       0x%08x\n", gpr->s0);
    cprintf("  s1       0x%08x\n", gpr->s1);
    cprintf("  a0       0x%08x\n", gpr->a0);
    cprintf("  a1       0x%08x\n", gpr->a1);
    cprintf("  a2       0x%08x\n", gpr->a2);
    cprintf("  a3       0x%08x\n", gpr->a3);
    cprintf("  a4       0x%08x\n", gpr->a4);
    cprintf("  a5       0x%08x\n", gpr->a5);
    cprintf("  a6       0x%08x\n", gpr->a6);
    cprintf("  a7       0x%08x\n", gpr->a7);
    cprintf("  s2       0x%08x\n", gpr->s2);
    cprintf("  s3       0x%08x\n", gpr->s3);
    cprintf("  s4       0x%08x\n", gpr->s4);
    cprintf("  s5       0x%08x\n", gpr->s5);
    cprintf("  s6       0x%08x\n", gpr->s6);
    cprintf("  s7       0x%08x\n", gpr->s7);
    cprintf("  s8       0x%08x\n", gpr->s8);
    cprintf("  s9       0x%08x\n", gpr->s9);
    cprintf("  s10      0x%08x\n", gpr->s10);
    cprintf("  s11      0x%08x\n", gpr->s11);
    cprintf("  t3       0x%08x\n", gpr->t3);
    cprintf("  t4       0x%08x\n", gpr->t4);
    cprintf("  t5       0x%08x\n", gpr->t5);
    cprintf("  t6       0x%08x\n", gpr->t6);
}

//lab3 请补充你在lab3中的代码
//lab3 function2 YOUR CODE
//-2413073 thc 负责 interrupt_handler
void interrupt_handler(struct trapframe *tf){
    // 将最高位清零，只保留低位的 Cause Code
    uintptr_t code = tf->cause & ~(1UL << (sizeof(uintptr_t) * 8 - 1));

    switch(code){
        // IRQ_S_TIMER等在riscv.h里面宏定义
        case IRQ_S_TIMER: // 5, S 定时器中断
            clock_set_next_event();

            ticks++;
            if (ticks % TICK_NUM == 0) print_ticks();
            /* Optional Lab3 demo shutdown; disabled for normal Lab5 runs. */
#ifdef LAB3_SHUTDOWN_AFTER
            if (ticks >= LAB3_SHUTDOWN_AFTER) sbi_shutdown();
#endif
            if (current != NULL) {
                sched_class_proc_tick(current);
            }
            break;
            // lab3实验只完成时钟相关中断，其它中断后续实验完成
        case IRQ_S_EXT: // 9, S 外部中断
            break;
        case IRQ_S_SOFT: // 1, S 软件中断
            cprintf("Supervisor software interrupt\n");
            break;
        default:
            cprintf("Unknown interrupt: cause %d\n", (int)code);
            break;
    }
}

//lab5 function1 YOUR CODE update exception_handler
// 2413523 尤祺乐 负责exception_handler()实现
void exception_handler(struct trapframe *tf) {
    // COW：写只读共享页触发缺页，交由 do_pgfault 判断并解除 COW。
    // 用户态缺页以及内核态访问用户页（SSTATUS_SUM）时的缺页都从这里走；
    // do_pgfault 只处理 COW，其他缺页仍按原有路径退出或 panic。
    if (tf->cause == CAUSE_STORE_PAGE_FAULT ||
        tf->cause == CAUSE_LOAD_PAGE_FAULT ||
        tf->cause == CAUSE_FETCH_PAGE_FAULT) {
        if (current != NULL && current->mm != NULL &&
            do_pgfault(current->mm, tf->cause, tf->tval) == 0) {
            // 页表已修复，返回后重新执行触发缺页的指令
            return;
        }
    }

    // lab5 ：当前已支持用户态 ecall。其余用户异常先走统一退出路径 -lzs
    if (!trap_in_kernel(tf) && tf->cause != CAUSE_USER_ECALL) {
        print_trapframe(tf);
        assert(current != NULL);
        do_exit(-E_KILLED);
        return;
    }

    switch (tf->cause) {
        case CAUSE_ILLEGAL_INSTRUCTION:
            cprintf("Illegal instruction at %p\n", (void *)tf->epc);
            // 低两位为 0b11 表示 32 位指令，否则为 16 位压缩指令
            if ((*(uint16_t *)tf->epc & 0x3) != 0x3) {
                tf->epc += 2;
            } else {
                tf->epc += 4;
            }
            break;

        case CAUSE_BREAKPOINT:
            cprintf("Breakpoint at %p\n", (void *)tf->epc);
            if ((*(uint16_t *)tf->epc & 0x3) != 0x3) {
                tf->epc += 2;
            } else {
                tf->epc += 4;
            }
            break;

        // lab5 接上ecall入口 -lzs
        case CAUSE_USER_ECALL:
            tf->epc += 4;
            syscall();
            break;

        default:
            // lab5 ：未处理的内核异常在这里停下，保留现场供排查 -lzs
            print_trapframe(tf);
            panic("unhandled kernel exception.\n");
    }
}

static inline void trap_dispatch(struct trapframe *tf) {
    if ((intptr_t)tf->cause < 0) { // 这里使用有符号数比较判断scause的最高位，1就是中断，0就是异常
        // interrupts
        interrupt_handler(tf);
    } else {
        // exceptions
        exception_handler(tf);
    }
}

/* *
 * trap - handles or dispatches an exception/interrupt. if and when trap()
 * returns,
 * the code in kern/trap/trapentry.S restores the old CPU state saved in the
 * trapframe and then uses the sret instruction to return from the exception.
 * */
void trap(struct trapframe *tf) {
    if (current == NULL) {
        trap_dispatch(tf);
        return;
    }

    struct trapframe *otf = current->tf;
    current->tf = tf;
    bool in_kernel = trap_in_kernel(tf);

    trap_dispatch(tf);

    current->tf = otf;
    // lab5 ：在 trap() 返回用户态前处理调度和退出 -lzs
    if (!in_kernel) {
        // 2413073 thc Lab6 测试进程完成指定工作量
        // Lab6 测试进程退出条件
        if (current->test_active && !(current->flags & PF_EXITING) &&
            (current->stats.run_time >= current->workload || sched_test_finished())) {
            do_exit(0);
        }
        
        // 进程已有退出请求时，直接进入下面的退出分支
        if (current->need_resched && !(current->flags & PF_EXITING)) {
            schedule();
        }

        // schedule 可能切走当前进程。恢复后检查它有没有在此期间被 kill
        if (current->flags & PF_EXITING) {
            do_exit(-E_KILLED);
        }
    }
}
