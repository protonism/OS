# 操作系统实验报告

## 实验基本信息

| 项目 | 内容 |
|------|------|
| **实验名称** | Lab 5 用户程序 |
| **小组成员** | 2413073-唐涵城、2413576-林泽森、2413523-尤祺乐 |
| **完成日期** | |

### 小组分工

| 成员 | 负责的模块 |
|------|------------|
| 2413576-林泽森 | 模块一用户态系统调用，模块二的 `do_wait()`，模块四的 `do_exit()`、`do_yield()`、`do_kill()`，以及相关的异常处理、调度和用户态参数传递 |
| 2413073-唐涵城 | 模块二的创建与 ELF 装载链（`init_main`、`user_main`、`kernel_execve`、`do_execve`、`load_icode`）；Challenge 2；双 GDB 调试 `ecall`/`sret` 与 QEMU TCG/TLB |
| 2413523-尤祺乐 | 模块三：`copy_mm()`、`dup_mmap()`、`copy_range()`；Challenge 1 COW：`do_pgfault()`、`do_cowfault()`、`copy_to_user()` 与缺页接入；COW 测试和设计报告 |

---

## 一、实验目的

1. 理解第一个用户进程的创建过程，以及用户态和内核态之间的切换。
2. 掌握用户态通过 `ecall` 调用内核服务、内核通过 `sret` 恢复用户态执行的过程。
3. 理解 `fork`、`exec`、`exit` 和 `wait` 在用户进程生命周期中的作用。
4. 实现用户进程退出、等待回收、主动让出 CPU 和终止指定进程，理解系统调用与中断、调度及资源回收的关系。

---

## 二、实验环境

### 2.1 软件与代码环境

| 项目 | 内容 |
|------|------|
| 宿主机与构建方式 | macOS，在 Docker 容器中执行 `make` |
| 架构 | RISC-V 64，Sv39 分页 |
| 交叉工具链 | `riscv64-unknown-elf-`，由 Makefile 配置 |
| 主要编译选项 | `-mcmodel=medany -O2 -std=gnu99 -Wall -g -nostdinc` |
| 模拟器与固件配置 | Makefile 使用 `qemu-system-riscv64 -machine virt -nographic -bios default` |
| 容器内代码目录 | `/workspaces/jun/OS/exp/lab5/OS/code` |
| 开发分支 | `lab5` |
| 工程结构 | `code/` 保存实验代码，`report/` 保存实验报告 |

### 2.2 构建与启动配置

在容器内的 `code/` 目录执行 `make`。构建先生成 `bin/kernel`，再用 `riscv64-unknown-elf-objcopy` 生成 `bin/ucore.img`。Makefile 配置 QEMU 使用 `-kernel bin/ucore.img` 启动。

### 2.3 接口衔接

系统调用号沿用 `libs/unistd.h`，用户库、内核分发器和异常返回路径共用同一套寄存器约定。进程控制复用骨架的 `schedule()`、`wakeup_proc()`、PID 哈希表和父子链表。地址空间释放复用现有的虚拟内存与页表接口。

---

## 三、实验整体逻辑分析

### 3.1 从用户态系统调用到返回

```text
用户库 sys_*()
  -> 将调用号写入 a0、参数写入 a1～a5，执行 ecall
  -> __alltraps 保存寄存器，构造 trapframe
  -> trap() 将本次 trapframe 临时挂到 current->tf
  -> exception_handler() 识别用户态 ecall，epc 前移 4 字节
  -> syscall() 查表调用内核 sys_*()，将结果写回 trapframe 的 a0
  -> 返回路径处理需要调度或退出的进程
  -> __trapret 恢复寄存器，sret 返回
```

`ecall` 的 `epc` 指向触发异常的指令。提前推进 `epc` 既能让当前进程返回后继续执行，也使 `fork` 复制的现场已经指向 `ecall` 后的指令。

### 3.2 进程等待、退出与调度

父进程有子进程可等、但暂时找不到僵尸时，`do_wait()` 将父进程置为 `PROC_SLEEPING`，记录 `WT_CHILD` 并让出 CPU。子进程退出时先保存退出码并发布 `PROC_ZOMBIE`，再唤醒等待中的父进程。父进程恢复执行后重新查找，成功写回退出码后完成回收。

`do_yield()` 和打断用户态的定时器中断都会设置 `need_resched`。`do_kill()` 设置目标进程的 `PF_EXITING`。返回用户态前，`trap()` 据此决定是否调度或调用 `do_exit()`。被 `kill` 唤醒的等待进程也会在 `do_wait()` 中检查同一个退出标志。

### 3.3 工作迭代

| 迭代 | 主要工作 |
|------|----------|
| 1 | 接通用户态 `ecall`，先实现 `getpid` 以建立并检查分发框架 |
| 2 | 实现 `yield`、`kill`、`exit` 和 `wait`，接上等待唤醒、退出码回传和僵尸回收 |
| 3 | 接上 `fork` 和 `putc` 的入口，修正用户库的寄存器传参与返回值读取 |
| 4 | 补充时钟抢占、用户异常退出和 `pgdir` 页表输出 |

---

## 四、实验内容与实现

### 4.1 功能模块一　用户态系统调用

**负责人**

2413576-林泽森

**Spec**

- 用户态和内核态统一使用 `a0` 传系统调用号和返回值，使用 `a1` 至 `a5` 传参数。
- `CAUSE_USER_ECALL` 的处理顺序为推进 `epc`、分发调用、写回结果。越界号和分发表空项返回 `-E_INVAL`。
- 启用 `getpid`、`fork`、`exit`、`wait`、`yield`、`kill`、`putc` 和 `pgdir` 的内核处理函数。`sys_fork()` 将保存好的用户栈指针和陷入现场传给 `do_fork()`。
- 页表输出读取当前进程的有效用户映射，显示虚拟地址、物理地址以及读、写、执行权限。

**Prompt**

> 对照用户库和 trap 入口，先用 `getpid` 建立最小分发路径。说明 `epc` 为什么先加 4、分发表为什么同时检查越界和空项，再逐项接入其他处理函数。检查用户端参数和返回值的位宽，给出可手动应用的代码及注释。

#### 4.1.1 分发与异常入口

`trap()` 在调用分发前保存旧的 `current->tf` 并挂上本次现场，处理结束后恢复旧值。内核分发使用 `uintptr_t` 读取完整的调用号，利用短路求值确保访问表项前已经排除越界。核心判断与返回值写回如下。

```c
if (num >= NUM_SYSCALLS || syscalls[num] == NULL) {
    tf->gpr.a0 = (uintptr_t)-E_INVAL;
    return;
}

uint64_t args[] = {
    tf->gpr.a1, tf->gpr.a2, tf->gpr.a3, tf->gpr.a4, tf->gpr.a5,
};
tf->gpr.a0 = (uintptr_t)syscalls[num](args);
```

当前版本将除 `ecall` 之外的用户态异常转入 `do_exit(-E_KILLED)`。非法访存若直接回到原 `epc`，会重复触发同一异常。内核态保留已有的断点和非法指令处理，其他未处理的内核异常打印现场后调用 `panic()`。

源码位置见 [trap.c](../code/kern/trap/trap.c) 和 [内核 syscall.c](../code/kern/syscall/syscall.c)。

#### 4.1.2 用户态寄存器封装

`user/libs/syscall.c` 改用固定的五个机器字参数。各包装函数将未使用的位置填零，`sys_wait()` 则把 PID 和退出码指针依次放到 `a1` 和 `a2`。内联汇编用 `"+r"(a0)` 描述调用号的输入和结果的输出，用 `"memory"` 声明系统调用可能读写内存，最后将机器字宽度的返回值转换为 `int`。

源码位置见 [用户态 syscall.c](../code/user/libs/syscall.c)。

#### 4.1.3 页表输出

`sys_pgdir()` 调用 `print_pgdir()`。后者遍历当前进程的 VMA，在每个区间内调用 `get_pte(mm->pgdir, va, 0)` 查询页表项。`PTE_V` 和 `PTE_U` 同时置位的页会被打印，权限直接取自 `PTE_R/W/X`，物理页地址由 `PTE_ADDR()` 提取。第三个参数为 `0`，查询过程只读取已有页表。

源码位置见 [pmm.c](../code/kern/mm/pmm.c)。

#### 4.1.4 双向换栈源码核对

已有的 `SAVE_ALL` 用 `csrrw sp, sscratch, sp` 获取进入内核后应使用的栈。来自 U 态时，交换得到内核栈指针，并将原用户 `sp` 保存到陷入帧。来自 S 态时，`sscratch` 原值为 `0`，入口从 `sscratch` 取回原内核 `sp`。保存现场期间会清零 `sscratch`。

`RESTORE_ALL` 根据保存的 `sstatus.SPP` 判断返回目标。返回 U 态时，将陷入帧的末尾地址 `sp + 36 * REGBYTES` 写入 `sscratch`，作为下次陷入时的内核栈指针。恢复通用寄存器时最后恢复 `sp`，随后执行 `sret`。这一节记录的是已有汇编的静态核对。

源码位置见 [trapentry.S](../code/kern/trap/trapentry.S)。

#### 4.1.5 `SYS_exec` 接通

**负责人**

2413073-唐涵城

`sys_exec()` 是用户态 `exec` 请求进入内核后的薄分发层。它按当前 ABI 从 `a1` 到 `a4` 取出程序名、名字长度、ELF 二进制地址和二进制长度，再交给 `do_execve()`：

```c
static int
sys_exec(uint64_t arg[])
{
    return do_execve((const char *)(uintptr_t)arg[0], (size_t)arg[1],
                     (unsigned char *)(uintptr_t)arg[2], (size_t)arg[3]);
}
```

这里不在分发层直接访问用户指针，而是把范围校验留给 `do_execve()` 的 `exec_source_check()`。后者先检查旧 `mm` 的 VMA 范围和实际用户页，再读取程序名和 ELF；这样既避免内核在非法指针上取数，也保证 `do_execve` 可以安全地在 `load_icode()` 失败时保留旧地址空间。当前用户库没有提供单独的 `exec` 包装，`kernel_execve()` 走的是同一套 `do_execve()` 实现。

源码位置见 [syscall.c](../code/kern/syscall/syscall.c) 和 [proc.c](../code/kern/process/proc.c)。

### 4.2 功能模块二　创建加载第一个用户进程

#### 4.2.1 创建、ELF 装载与首次进入用户态

**负责人**

2413073-唐涵城

**Spec**

- `init_main()` 作为第一个内核线程，创建 `user_main`，等待并回收其子进程，最后检查进程表和内存基线。
- `user_main()` 选择本次构建要运行的用户程序，通过 `kernel_execve()` 进入用户态。
- `kernel_execve()` 在当前内核线程上下文中调用 `do_execve()`，成功后通过 `forkrets()` 和 `sret` 返回用户入口。
- `do_execve()` 先校验旧地址空间中的程序名和 ELF 二进制，再构造新 `mm`，切换页表并重置 `trapframe`。
- `load_icode()` 解析 ELF 的 `PT_LOAD` 段，建立 VMA 和用户页表，清零 BSS，复制文件内容，创建用户栈并返回入口地址。

**Prompt**

> 沿用现有 `kernel_thread`、`copy_thread`、`mm_create`、`setup_pgdir`、`mm_map`、`pgdir_alloc_page`、`exit_mmap` 等接口，实现 `init_main`、`user_main`、`kernel_execve`、`do_execve` 和 `load_icode`。重点说明 ELF 头校验、`p_filesz` 与 `p_memsz` 的区别、BSS 清零、用户栈和 `trapframe` 的设置，以及 `kernel_execve` 为什么不能只调用 `do_execve` 后直接返回。

**实现与说明**

1. **`init_main()`：启动路径的收尾点。**
   `init_main` 运行在 `initproc` 内核线程中。它调用：

   ```c
   if (kernel_thread(user_main, NULL, 0) <= 0) {
       panic("create user_main failed.\n");
   }
   ```

   创建 `user_main` 内核线程。之后循环调用 `do_wait(0, NULL)`，等待并回收所有直接子进程；当返回 `-E_BAD_PROC` 时，确认进程表只剩 `idle` 和 `init`，再检查 `nr_free_pages()` 与 `kmalloc_free_bytes()` 的总量回到启动前基线。这样可以覆盖用户进程退出、`mm` 释放、页表和内核对象回收的完整路径。`init_main` 最后进入永久睡眠循环，作为系统启动后的收尾控制点。

2. **`user_main()`：选择用户程序。**
   `user_main` 根据 Makefile 传入的宏选择二进制：

   ```c
   #if defined(TEST) && defined(TESTSTART) && defined(TESTSIZE)
       int ret = KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
   #else
       int ret = KERNEL_EXECVE(hello);
   #endif
       panic("user_main: kernel_execve failed: %d.\n", ret);
   ```

   `KERNEL_EXECVE` 通过 `_binary_obj___user_<name>_out_start` 和 `_size` 符号访问嵌入内核镜像的 ELF；`KERNEL_EXECVE2` 使用 Makefile 传入的 `TESTSTART`、`TESTSIZE`。`user_main` 本身只是临时内核线程，真正进入用户态发生在 `kernel_execve` 内部。

3. **`kernel_execve()`：从内核线程跨到用户入口。**
   `kernel_execve` 先关中断，调用 `do_execve`。成功后执行：

   ```c
   forkrets(current->tf);
   panic("kernel_execve: returned from user entry.\n");
   ```

   `do_execve` 只完成地址空间和 `trapframe` 的替换，并不会自己恢复用户现场。`forkrets` 把 `sp` 指向新 `trapframe`，跳到 `__trapret`，再由 `sret` 进入用户态。如果这里直接 `return`，`user_main` 仍会按内核线程继续执行，用户程序不会真正运行。

4. **`do_execve()`：先装载，后替换。**
   `do_execve` 先用 `exec_source_check()` 校验旧 `mm` 中的程序名和二进制范围，再把 ELF 装入新的 `mm`：

   ```c
   int ret = load_icode(binary, size, &mm, &entry);
   if (ret != 0) {
       return ret;
   }

   mm_count_inc(mm);
   current->mm = mm;
   current->pgdir = PADDR(mm->pgdir);
   lsatp(current->pgdir);
   flush_tlb();
   ```

   旧 `mm` 的引用计数减到 0 后，才执行 `exit_mmap()`、`put_pgdir()`、`mm_destroy()`。这样在新地址空间没有准备好时，不会提前破坏旧地址空间；`load_icode` 失败时旧进程仍保持原状。

   随后清空并重建当前 `trapframe`：

   ```c
   memset(tf, 0, sizeof(*tf));
   tf->gpr.sp = USTACKTOP;
   tf->epc = entry;
   tf->status = (read_csr(sstatus) | SSTATUS_SPIE | SSTATUS_SUM)
                & ~(SSTATUS_SPP | SSTATUS_SIE);
   ```

   `SPP=0` 决定 `sret` 返回 U 态，`SPIE=1` 让返回用户态后重新开中断，`epc` 指向 ELF 入口，`sp` 指向用户栈顶。最后写 `fence.i`，保证新装入的指令可见。

5. **`load_icode()`：ELF 校验与地址空间构造。**
   函数先校验 ELF 魔数、ELF64、小端、版本、可执行类型、RISC-V 机器号、程序头大小、数量和偏移范围；然后创建新 `mm` 和根页表。

   对每个 `PT_LOAD`：

   - 检查 `p_filesz <= p_memsz`，文件区间不越界；
   - 检查 `p_va` 位于 `USERBASE` 和用户栈底之间；
   - 检查新 VMA 与已有 VMA 不重叠；
   - 根据 `ELF_PF_R/W/X` 生成 `VM_READ/VM_WRITE/VM_EXEC` 和对应 PTE 权限；
   - 对 `[ROUNDDOWN(p_va), ROUNDUP(p_va+p_memsz))` 内每一页调用 `pgdir_alloc_page()`；
   - 先 `memset` 清零整页，再从文件复制 `p_filesz` 覆盖的部分。

   因此：

   ```text
   p_filesz 范围：ELF 中实际存在的初始化数据
   p_memsz 超出 p_filesz 的部分：BSS，保持清零
   ```

   最后一页的零填充也必须保留，否则 BSS 会带入无关数据。找到包含 `e_entry` 的可执行段后，再建立用户栈 VMA：

   ```c
   mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE,
          VM_READ | VM_WRITE | VM_STACK, NULL);
   ```

   栈区间保留一整页 guard，只映射 `stack_bottom + PGSIZE` 到 `USTACKTOP` 的可用页。任何一步失败都按 `exit_mmap`、`put_pgdir`、`mm_destroy` 的顺序回滚。

6. **首次进入 U 态的实际顺序。**

   ```text
   initproc
     -> kernel_thread(user_main)
     -> user_main
     -> kernel_execve
     -> do_execve
     -> load_icode
     -> current->mm/pgdir 切换
     -> trapframe.epc = ELF entry，sp = USTACKTOP
     -> forkrets -> __trapret -> sret
     -> U 态 _start -> main
   ```

7. **创建链中的 `thc` 既有实现。**
   模块二的启动链还复用了若干带有 `// ... thc` 标记的既有函数，它们不是本次重新改写的 ELF 装载函数，但决定了 `user_main` 能否被创建和调度：

   - `alloc_proc()`：清零 PCB，并初始化 `state/pid/kstack/parent/mm/tf/pgdir/flags/name`、进程链表和 PID 哈希节点；Lab5 新增的 `exit_code/wait_state/cptr/yptr/optr` 由 `memset` 一并清零。
   - `copy_thread()`：在子进程内核栈顶放置 `trapframe`，复制父进程现场，把子进程 `a0` 置 0，设置 `context.ra = forkret`、`context.sp = trapframe`，使第一次调度能通过 `forkret -> __trapret -> sret` 恢复。
   - `kernel_thread()`：构造 `tf.gpr.s0 = fn`、`tf.gpr.s1 = arg`，把入口设为 `kernel_thread_entry`，并以 `CLONE_VM` 调用 `do_fork()`；因此 `init_main` 创建的 `user_main` 起初仍是共享内核地址空间的内核线程。
   - `proc_init()`：把当前执行流包装成 `idleproc`，再由 `kernel_thread(init_main, NULL, 0)` 创建 `initproc`，但不在此时立即运行它。
   - `do_fork()`：按“PCB、内核栈、`copy_mm`、`copy_thread`、PID/进程树/哈希、唤醒”的顺序组织创建流程；其中 `copy_mm()` 属于模块三，`do_fork()` 的失败回滚和进程树登记由本部分沿用既有实现。
   - `kmalloc_free_bytes()`：`init_main()` 的内存基线同时统计物理页分配器和 SLOB 分配器，使用该接口避免把内核对象缓存误判为用户进程泄漏。

源码位置见 [proc.c](../code/kern/process/proc.c)、[user.ld](../code/tools/user.ld) 和 [Makefile](../code/Makefile)。

#### 4.2.2 `do_wait()` 与僵尸回收

**负责人**

2413576-林泽森

**Spec**

- `pid == 0` 等待任意直接子进程，正 PID 只等待指定的直接子进程。PID 无效或没有匹配的子进程时返回 `-E_BAD_PROC`。
- 有匹配子进程且暂未退出时，原子地完成“查找僵尸”和“将自己登记为等待子进程”，醒来后重新检查。
- `code_store == NULL` 时只回收。给出地址时，先写回有符号的 `int` 退出码，再回收子进程。地址有误时返回 `-E_INVAL`，父进程仍可用合法地址重新等待。

**Prompt**

> 沿用 `find_proc()`、`cptr/optr`、`WT_CHILD` 和现有回收辅助函数实现 `do_wait()`。解释为什么查找与登记睡眠要在同一关中断区内，为什么应在解除登记前写回退出码，并处理等待期间被 `kill` 唤醒的情况。

**实现与说明**

1. `sys_wait()` 在把机器字窄化为 `int` 前检查 PID 上界，避免越界调用被截断为合法 PID。`do_wait()` 再检查直接父子关系以及可选的写回地址。
2. `pid == 0` 时沿 `cptr → optr` 寻找僵尸。指定 PID 时查询哈希表并检查该子进程的状态。存在可等待的子进程但没有找到僵尸时，在关中断区内设置 `PROC_SLEEPING` 和 `WT_CHILD`，调用 `schedule()`，恢复后重新查找。
3. `copy_to_user()` 先通过 `user_mem_check()` 检查整个目标区间的 VMA 写权限，再逐页按需解除 COW，并确认覆盖的页均具有 `PTE_V | PTE_U | PTE_W` 后才复制数据。COW 写回路径见第 4.5.2 节。
4. 回写成功或无需回写时，依次调用 `unhash_proc()` 和 `remove_links()`，随后调用 `put_kstack()` 和 `kfree()` 释放内核栈和 PCB，返回 `0`。

源码位置见 [proc.c](../code/kern/process/proc.c) 和 [vmm.c](../code/kern/mm/vmm.c)。

### 4.3 功能模块三　复制用户进程

**负责人：** 2413523-尤祺乐

**Spec：** 需要实现或完善以下函数：

```c
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc) (kern/process/proc.c)
int dup_mmap(struct mm_struct *to, struct mm_struct *from) (kern/mm/vmm.c)
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share) (kern/mm/pmm.c)
```

其中，`copy_mm()` 函数需要决定子进程复制地址空间还是与父进程共享地址空间，在需要复制地址空间时调用 `dup_mmap()` 函数复制虚拟内存；`dup_mmap()` 函数需要以 vma 为粒度复制合法的虚拟内存区域，并调用 `copy_range()` 函数按页复制；`copy_range()` 函数则负责按页粒度复制页面内容并建立新的页表映射。本阶段暂未实现COW。

**Prompt：**

| 函数 | prompt |
| --- | --- |
| `copy_range()` | 请你实现函数int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share) (kern/mm/pmm.c)，该函数负责按页粒度复制页面内容并建立新的页表映射。由于暂不实现COW，暂时不用考虑share这一参数，其中from代表被复制的父进程的根页表，to代表子进程的根页表，start和end代表需要复制的虚拟地址区间。你需要注意以下事项：在复制页面时要确保源页内容完整、目标页映射有效、权限位与原页面语义一致，同时注意页表更新和引用计数的正确性，避免子进程和父进程在后续运行中互相破坏地址空间。 |
| `dup_mmap()` | 请你实现函数int dup_mmap(struct mm_struct *to, struct mm_struct *from) (kern/mm/vmm.c)，该函数负责按 vma 粒度复制父进程的合法虚拟内存区域。其中from代表被复制的父进程的地址空间，to代表子进程的地址空间。当前暂不实现COW，原则上，你应该遍历父进程的vma，将每个vma复制一份挂载到子进程，并调用copy_range复制对应的页表项。你需要注意以下事项：复制 vma 时要保持区间顺序和权限一致，避免新进程得到非法或重叠的地址空间 |
| `copy_mm()` | 请你更新函数static int copy_mm(uint32_t clone_flags, struct proc_struct *proc) (kern/process/proc.c)的实现，该函数决定新进程是与父进程共享地址空间还是复制地址空间。其中from代表被复制的父进程的地址空间，to代表子进程的地址空间，clone_flags包含是否需要共享地址空间的相应信息。当前暂不实现COW。你需要注意以下事项：处理 mm_struct 时要兼顾引用计数和复制路径，普通 fork 与共享地址空间的线程创建不能混为一谈。凡是涉及进程树、哈希表、状态位和内存映射的修改，都应该在合适的临界区内完成。我们约定所有的锁由调用者持有，由于在实现中，不同情况下对于是否需要复制地址空间有不同的要求，我希望你在这一级持有内存映射相应的锁，并针对需要调用dup_mmap()进行复制的情况加锁 |

**实现：**

**`copy_mm()`：**

```c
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
```

**`dup_mmap()`：**

```c
//lab5 function3 2413523
// 按 vma 粒度复制父进程的地址空间
// 遍历父进程按地址有序的 vma 链表，为每个 vma 复制一份挂到子进程的 mm，
// 再调用 copy_range 复制该区间内的页面映射。暂未实现 COW，share 传 0。
int dup_mmap(struct mm_struct *to, struct mm_struct *from)
{
    assert(to != NULL && from != NULL);

    list_entry_t *list = &(from->mmap_list);

    for (list_entry_t *le = list_next(list); le != list; le = list_next(le)) {
        struct vma_struct *vma = le2vma(le, list_link);

        // 区间与权限原样复制；insert_vma_struct 会按 vm_start 排序插入，
        // 并检查与相邻 vma 是否重叠，保证子进程的地址空间合法且有序
        struct vma_struct *new_vma =
            vma_create(vma->vm_start, vma->vm_end, vma->vm_flags);
        if (new_vma == NULL) {
            return -E_NO_MEM;
        }
        insert_vma_struct(to, new_vma);

        // 先挂 vma 再复制页面：copy_range 失败时，调用方对子进程执行
        // exit_mmap() 仍能通过 vma 找到并释放已复制的部分页面
        int ret = copy_range(to->pgdir, from->pgdir,
                             vma->vm_start, vma->vm_end, 0);
        if (ret != 0) {
            return ret;
        }
    }

    return 0;
}
```

**`copy_range()`：**

```c
//lab5 function3 2413523
// 按页复制父进程 [start, end) 的地址空间到子进程
// 暂未实现 COW，share 参数保留但忽略：无论 share 为何值都复制物理页。
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    // 区间必须按页对齐，且位于用户地址空间内
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    (void)share;  // COW 尚未实现，共享分支暂不使用

    do {
        // 只查找父进程已有的页表项，不为其分配页表
        pte_t *ptep = get_pte(from, start, 0);
        if (ptep != NULL && (*ptep & PTE_V)) {
            struct Page *page = pte2page(*ptep);
            // 只继承原页的权限位；PTE_V 由 page_insert 负责补上
            uint32_t perm = *ptep & (PTE_R | PTE_W | PTE_X | PTE_U |
                                     PTE_G | PTE_A | PTE_D);

            struct Page *newpage = alloc_page();
            if (newpage == NULL) {
                return -E_NO_MEM;
            }

            // 先完整复制整页内容，再在子进程页表中建立新映射
            memcpy(page2kva(newpage), page2kva(page), PGSIZE);
            if (page_insert(to, newpage, start, perm) != 0) {
                // 映射失败时新页引用计数仍为 0，可直接归还
                free_page(newpage);
                return -E_NO_MEM;
            }
        }
        start += PGSIZE;
    } while (start != 0 && start < end);

    return 0;
}
```

### 4.4 功能模块四　退出、让出与终止进程

**负责人**

2413576-林泽森

**Spec**

- `do_exit()` 先释放当前进程对用户地址空间的引用，再记录退出码、发布僵尸状态、通知父进程并让出 CPU。`idleproc` 和 `initproc` 受退出保护。
- `do_yield()` 申请一次重新调度。`do_kill()` 给目标进程设置 `PF_EXITING`，必要时唤醒可中断睡眠中的目标进程。
- 时钟打断用户态时申请重新调度。恢复用户执行前，检查进程是否在切走期间收到终止请求。

**Prompt**

> 把 `do_exit()`、`do_yield()` 和 `do_kill()` 放进同一套进程状态逻辑。逐步说明地址空间释放、退出码保存、父子唤醒和孤儿收养的顺序。结合忙循环的 `spin` 和父进程等待中的 `waitkill`，解释时钟抢占及被杀进程如何到达退出路径。

#### 4.4.1 `do_exit()` 的地址空间与进程树处理

存在用户地址空间时，先用 `lsatp()` 切回 `boot_pgdir_pa`，刷新 TLB 并清除 `current->mm`。将 `mm_count` 减一后，如果引用计数归零，依次调用 `exit_mmap()`、`put_pgdir()`、`mm_destroy()`，释放用户映射、根页表及虚拟内存描述结构。

随后在关中断区内保存退出码并设置 `PROC_ZOMBIE`。如果父进程正在 `WT_CHILD` 等待，就唤醒父进程。当前进程剩下的孩子逐个挂到 `initproc` 子链表头，并修正兄弟指针。若接管到已经退出的孩子，同时唤醒正在等待的 `initproc`。亲属链表更新时保留子进程的全局登记和 PID，直到它最终被回收。

调用 `schedule()` 后，僵尸进程应当离开 CPU。运行退出逻辑时仍要使用自己的内核栈，内核栈和 PCB 由父进程在 `do_wait()` 中释放。

#### 4.4.2 `do_yield()`、`do_kill()` 与时钟抢占

| 路径 | 主要状态变更 |
|------|--------------|
| `do_yield()` | 设置当前进程的 `need_resched`，返回 `0` |
| `do_kill()` | 关中断查找目标并设置 `PF_EXITING`。目标在可中断等待中时调用 `wakeup_proc()` |
| 定时器中断 | 更新定时器和时钟计数。打断 U 态时设置 `need_resched` |
| 用户态返回路径 | 有调度请求且进程尚未被标记退出时调用 `schedule()`。检查 `PF_EXITING` 时覆盖了调度期间收到的终止请求 |

`do_kill()` 遇到无效 PID、`initproc` 或已是僵尸的目标时返回 `-E_INVAL`，遇到已设置退出标志的目标返回 `-E_KILLED`。普通 `exit(code)` 保存调用者给出的退出码，被终止的进程则通过 `do_exit(-E_KILLED)` 进入相同的回收流程。

源码位置见 [proc.c](../code/kern/process/proc.c) 和 [trap.c](../code/kern/trap/trap.c)。

### 4.5 Challenge 1　写时复制（COW）

#### 4.5.1 fork 时建立共享映射

普通 `fork()` 为父子进程保留独立的地址空间，使子进程能读取 fork 时的内容，后续的写入只影响写入方。仍有多个映射的页在首次被写入时才分配副本。`do_fork()` 通过 `copy_mm()` 为子进程建立 `mm` 和根页表，在父 `mm` 锁内调用 `dup_mmap()`，逐个复制 VMA 的区间和权限。

对于带 `VM_WRITE` 的 VMA，`copy_range()` 逐页检查并只处理有效映射。它清除父 PTE 的 `PTE_W` 并刷新对应的 TLB 项，再通过 `page_insert()` 让子 PTE 以相同的只读权限指向原物理页，页引用计数加一。已经处于 COW 状态的页可以继续共享。VMA 保留 `VM_WRITE`，表示该范围具有逻辑写权限。PTE 暂时只读，使 CPU 在首次写入时触发异常。真正只读的 VMA（如程序代码段）采用独立物理页复制并继承原权限。用户栈底等未映射页保持空缺。

`CLONE_VM` 分支复用同一份 `mm` 和页表，只增加 `mm_count`。普通 fork 中的 `page_ref` 记录指向某个用户数据页的有效叶子映射数，两者分别控制地址空间和物理数据页的生命周期。源码见 [proc.c](../code/kern/process/proc.c)、[vmm.c](../code/kern/mm/vmm.c) 和 [pmm.c](../code/kern/mm/pmm.c)。

#### 4.5.2 写缺页与内核写回

用户态写共享页触发 `CAUSE_STORE_PAGE_FAULT`。`exception_handler()` 将异常类型和 `tf->tval` 中的故障地址交给 `do_pgfault()`。只有地址落在带 `VM_WRITE` 的 VMA 内，且已有的用户叶子页满足 `PTE_V | PTE_U | PTE_R` 并清除了 `PTE_W`，才进入 `do_cowfault()`。已可写页上的异常返回 `-E_INVAL`，避免在页表未修复时反复重试同一条指令。

- **仍有共享者（`page_ref > 1`）**。分配一页，复制原页的全部 `PGSIZE` 字节，再用 `page_insert()` 把写入方的映射替换为可写副本。新页引用计数为 1，原页引用计数减一，其他映射继续读取原页。
- **仅剩当前映射（`page_ref == 1`）**。在原物理页上恢复 `PTE_W`，无需分配或复制。两条成功路径都会在页表更新后刷新 TLB，`epc` 保持在故障指令处，返回用户态重试该次写入。

`waitpid()` 的退出码也可能落在 COW 页上。`copy_to_user()` 先验证整个目标区间允许写入，再逐页通过 `do_pgfault()` 解除 COW 并重新检查页表，所有页都可写后才执行 `memcpy()`。跨页处理在后续页失败时，目标数据尚未写入，前面的页可能已完成拆分。`do_wait()` 在写回成功后才撤销僵尸进程的登记，因此写回失败时，父进程可以换一个合法地址重试。源码见 [trap.c](../code/kern/trap/trap.c)、[vmm.c](../code/kern/mm/vmm.c) 和 [proc.c](../code/kern/process/proc.c)。

#### 4.5.3 物理页状态与转换

以一个用户物理数据页 `P` 为观察对象。`n = page_ref(P)`，表中的 `PTE_W` 描述仍指向该页的用户叶子映射。共享页发生写入时，状态图跟踪原页 `P`，写入方另外获得一页处于 `W` 状态的私有副本。

| 状态 | VMA 与页表权限 | 引用计数 |
|------|----------------|----------|
| `W` 私有可写 | `VM_WRITE` 有效，`PTE_W = 1` | `n = 1` |
| `S` 共享 COW | `VM_WRITE` 有效，所有映射的 `PTE_W = 0` | `n ≥ 2` |
| `L` 独占 COW | `VM_WRITE` 有效，最后一个映射的 `PTE_W = 0` | `n = 1` |
| `R` 真正只读 | `VM_WRITE` 未设置，`PTE_W = 0` | 本实现为 `n = 1` |
| `F` 已回收 | 该页的用户映射已撤销 | `n = 0` |

```mermaid
stateDiagram-v2
    direction LR
    state "W 私有可写" as W
    state "S 共享 COW" as S
    state "L 独占 COW" as L
    state "R 真正只读" as R
    state "F 已回收" as F
    W --> S: fork 后引用数为 2
    L --> S: fork 后引用数为 2
    S --> S: 再次 fork，或减少后仍有多个引用
    S --> L: 写入分离或撤销映射后只剩一个引用
    L --> W: 写缺页时原地恢复写权限
    W --> L: fork 降权后失败，子映射已回滚
    R --> R: fork 产生独立的只读页
    W --> F: 撤销最后一个映射
    L --> F: 撤销最后一个映射
    R --> F: 撤销最后一个映射
```

`S` 和 `L` 中的正常读取保持映射状态。共享页写缺页时若分配失败，处理函数返回 `-E_NO_MEM`，此时原 PTE 与引用计数保持原值。无法完成 COW、尝试写真正只读的页或访问未映射页等用户态异常进入 `do_exit(-E_KILLED)`，退出时统一撤销该进程的映射。

退出时，`exit_mmap()` 先解除用户映射，再回收空的下级页表。每次解除映射先清除 PTE 并刷新 TLB，再将数据页引用计数减一，减至零才释放物理页。fork 中途失败时，`copy_mm()` 采用相同的清理路径撤销子地址空间。已经降权的父页可能仍处于 `L`，下次写入走原地恢复路径。

#### 4.5.4 Dirty COW 对照与权限验证

Linux 的 Dirty COW（CVE-2016-5195）源于获取用户页的路径与私有只读映射的 COW 处理之间的竞态，导致本应受保护的映射可能被写入。上游修复将“已完成 COW”单独记录为内部状态，并在再次检查当前 PTE 时用其脏位验证该状态仍然有效。[Red Hat 安全公告](https://access.redhat.com/security/cve/cve-2016-5195) · [Linux 上游修复提交](https://github.com/torvalds/linux/commit/19be0eaffa3ac7d8eb6784ad9bdbc7d67ed8e619)

Lab5 的用户映射来自 ELF 装载和用户栈，文件后备的私有映射与 Linux 的跨地址空间取页路径超出当前实现范围。因此本实验验证对应的权限约束。合法写入必须同时满足 VMA 写权限与当前页表条件。用户写入真正只读的代码段会被终止，`waitpid()` 也会拒绝向同一只读地址写回，而另一个地址空间仍共享的可写数据页可以经由 COW 正常写回。验证基于单 hart 的 QEMU 配置，测试方法与结果见第 5.8 节。

#### 4.5.5 Prompt

使用的提示词如下：

```text
我们需要在当前的ucore基础上实现COW机制。大体上应该遵循linux内核的COW机制，但考虑到目前的ucore并不是一个足够完整的内核，我们作如下简化设计：在fork时只需要判定VMA的标记匹配VM_WRITE，且父进程PTE有效且可写，就认为可以使用COW机制，此时将父进程与子进程的PTE都设置为只读，并正确进行页表映射、页表更新与计数更新。当用户进程的内存空间被修改时，触发缺页异常，添加一个处理缺页异常的函数int do_pgfault(struct mm_struct *mm, uint32_t error_code, uintptr_t addr)，在kern/mm/vmm.h声明并在kern/mm/vmm.c实现，在exception_handler()中在异常为缺页异常时调用该函数。该函数暂且不实现其余类型的缺页异常处理，只判断当前异常是否符合COW的条件，如果是，则交由一个在kern/mm/vmm.c实现的辅助函数static int do_cowfault(struct mm_struct *mm, struct vma_struct *vma, uintptr_t addr, pte_t *ptep)，该函数应该根据引用计数判断是否需要分配新的页并正确更新映射和计数。需要注意，由于内核进程修改用户进程内存空间时不会自动触发异常，需要手动检查并调用相应的处理函数。

请你基于以上说明，修改dup_mmap()与copy_range()的实现，并按照说明完成相应函数的修改与实现。你应该自行探索说明中没有提及的边界条件并妥善处理
```

### 4.6 Challenge 2　用户程序的预加载与装载方式

**负责人**

2413073-唐涵城

**分析**

本实验的用户程序不是由文件系统在运行时打开的，而是在**构建阶段**编译、链接，并作为二进制数据嵌入内核镜像。`user/` 下的程序先与 `user/libs/` 链接：

```text
tools/user.ld
  . = 0x800020
  .text / .rodata / .data / .bss
```

链接结果是 RV64 ELF，通常位于 `obj/__user_<name>.out`。Makefile 在链接内核时使用：

```make
$(LD) ... -o $@ $(KOBJS) --format=binary $(USER_BINS) --format=default
```

把这些 ELF 作为二进制输入链接进 `bin/kernel`。链接器为每个文件生成：

```text
_binary_obj___user_<name>_out_start
_binary_obj___user_<name>_out_size
```

`KERNEL_EXECVE(name)` 宏正是通过这两个符号取得 ELF 的起始地址和长度。测试构建还会通过 `-DTEST=<name> -DTESTSTART=... -DTESTSIZE=...` 选择 `KERNEL_EXECVE2`，因此同一个内核可以按 `make build-<prog>` 运行不同测试。

#### 4.6.1 构建、启动和运行三个阶段

| 阶段 | 发生的事 |
|------|----------|
| 构建 | 用户 C 程序链接成固定地址的 ELF；ELF 整体作为二进制数据嵌入内核镜像；用户程序没有独立的磁盘文件路径 |
| 启动 | OpenSBI 加载内核；内核启动时，嵌入的 ELF 字节随内核镜像一起位于内核内存中；此时还没有为用户程序建立用户页表或用户物理页 |
| 运行 | `init_main` 创建 `user_main`；`user_main` 选择 ELF；`kernel_execve -> do_execve -> load_icode` 创建新 `mm`，分配用户页，复制 ELF 的 `PT_LOAD` 内容，清零 BSS，建立用户栈，最后通过 `sret` 进入 U 态 |

“用户程序预先加载到内存”需要区分两层：

1. **ELF 字节**在构建时嵌入内核镜像，随内核一起被加载到物理内存；
2. **用户地址空间和用户物理页**不是在构建或内核启动时建立的，而是在 `load_icode()` 执行时才分配和映射。

因此，更准确的说法是：

> 用户 ELF 的**镜像数据是预加载的**，但用户进程的页表和用户页是 **exec 时构造的**。

#### 4.6.2 与普通操作系统装载方式的区别

| 项目 | 当前 ucore Lab5 | 普通操作系统 |
|---|---|---|
| ELF 来源 | 嵌入内核镜像，通过符号访问 | 文件系统路径，`execve` 打开文件读取 |
| 选择程序 | 编译时选择 `hello` 或某个测试 | 运行时由用户指定路径 |
| 页表建立 | `load_icode()` 一次性建立 VMA、页表、用户栈 | `execve` 建立新 mm，通常按需分页 |
| ELF 读取 | 从内核镜像中的连续字节复制 | 从文件/page cache 读取，可能按页发生缺页 |
| BSS | 手动清零 `p_memsz - p_filesz` 部分 | 内核 ELF 装载器清零 BSS/匿名页 |
| 用户栈 | 显式映射 `USTACKTOP` 以下的可用页 | 通常按需扩展，带 guard page |
| 动态链接 | 没有动态链接器 | 通常由 `ld.so` 完成重定位 |
| 地址布局 | `user.ld` 固定 `0x800020` | 由 ELF、ASLR 和加载器决定 |

Lab5 的简化点在于：

- 没有文件系统和按需分页，`load_icode` 直接为 `p_memsz` 覆盖的所有页分配物理页；
- ELF 的 `PT_LOAD` 文件内容直接从内核镜像复制；
- 用户栈在 exec 时一次映射完成，不依赖后续缺页；
- 用户程序入口和栈顶由 `do_execve()` 写入 `trapframe`，随后 `sret` 进入 U 态。

#### 4.6.3 为什么 BSS 必须清零

ELF 的 `p_filesz` 只表示文件中实际保存的初始化数据，`p_memsz` 可能更大。二者的差值就是未初始化数据/BSS：

```text
p_filesz 覆盖：从 ELF 文件复制
p_memsz - p_filesz：必须为零
```

`load_icode()` 对每个页先 `memset(kva, 0, PGSIZE)`，再复制文件覆盖的部分。这样既处理了整页 BSS，也处理了最后一页中“文件数据 + 部分 BSS”的混合情况。`testbss` 会检查 `bigarray` 全为 0，正是验证这条路径。

#### 4.6.4 装载结果与用户态运行的对应关系

以 `hello` 为例，检查构建产物 `obj/user/hello.asm`，可确认其 ELF 入口 `_start` 位于用户虚拟地址 `0x800020`；用户库中用于输出字符的 `sys_putc` 则在 `0x8000a6` 执行 `ecall`。这两个地址来自实际构建产物，而不是内核镜像中 ELF 二进制数据的存放地址。

2026 年 12 月 3 日的双 GDB 调试中，QEMU 在处理该 `ecall` 前读取到 `env->priv = 0`、`env->pc = 0x8000a6`、`env->gpr[2] = 0x7ffffee0`。这说明 `hello` 的指令已经在 U 态的低地址空间内执行，且用户栈已被使用。结合 `do_execve()` 对入口、用户栈和页表的设置，以及 `hello` 的运行通过结果，可以验证“内核中嵌入 ELF 字节”和“exec 后在用户地址空间执行”是两个不同阶段。具体寄存器变化和对应的 QEMU 实现见第 4.7 节。


### 4.7 分支任务　双 GDB 调试 `ecall` 与 `sret`

**负责人**

2413073-唐涵城

本分支任务使用两个 GDB：一个 RISC-V GDB 调试 QEMU 中运行的 ucore 内核，一个 x86 GDB 附加到调试版 QEMU 进程，观察 QEMU 的地址翻译和 TCG/TLB 路径。

#### 4.7.1 调试环境

以下保留课程容器中 QEMU 4.1.1 的复现方式。本节 `ecall` 实测记录来自 WSL 中的 QEMU 7.0.0，相关源码位于 `/home/tanch/qemu-7.0.0/target/riscv/`，与本次检查的内核、用户 ELF 反汇编地址一致。复现时应使用实际编译出的调试版 QEMU，而非直接套用其他版本的源码行号。

普通 QEMU 4.1.1 不替换，另外编译一份带调试符号的 QEMU：

```bash
mkdir -p /work/qemu-debug-src
tar -xJf /work/docker/ctx/qemu-4.1.1.tar.xz -C /work/qemu-debug-src
cd /work/qemu-debug-src/qemu-4.1.1
make distclean
./configure --target-list=riscv32-softmmu,riscv64-softmmu --enable-debug
make -j"$(nproc)"
```

调试版 QEMU 留在源码树中，不执行 `make install`。容器内路径为：

```text
/work/qemu-debug-src/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64
```

#### 4.7.2 三个终端

#### 终端 1：调试版 QEMU

在 `code/` 目录编译内核，并用调试版 QEMU 启动：

```bash
make
make debug QEMU=/work/qemu-debug-src/qemu-4.1.1/riscv64-softmmu/qemu-system-riscv64
```

`make debug` 在正常 QEMU 参数后追加 `-s -S`，QEMU 在第一条指令前暂停，并开放 GDB stub。

若使用本次实测所在的 WSL 环境，可直接使用已经编译出的 QEMU 7.0.0：

```bash
cd /home/tanch/os/OS/code
make build-hello
make debug QEMU=/home/tanch/qemu-7.0.0/build/qemu-system-riscv64
```

#### 终端 2：附加到 QEMU 的 x86 GDB

```bash
pgrep -f qemu-system-riscv64
gdb
```

在 GDB 中附加到真正的 QEMU 进程：

```gdb
(gdb) attach <qemu-pid>
(gdb) handle SIGPIPE nostop noprint
(gdb) b get_physical_address
(gdb) c
```

如果只关心内核 S 态的地址翻译，可加条件断点：

```gdb
(gdb) b get_physical_address if mmu_idx == 1
```

`get_physical_address()` 是 QEMU 4.1.1 中 RISC-V 地址翻译的入口之一。命中后先看调用栈：

```gdb
(gdb) bt
(gdb) p/x addr
(gdb) p/x access_type
(gdb) p/x mmu_idx
(gdb) p/x env->satp
```

判读要点：

- `mmu_idx == 1` 通常表示 S 态地址翻译；
- `access_type == 2` 表示取指，`0/1` 分别对应数据读/写；
- 如果调用栈来自 `gdb_breakpoint_insert()`，这次命中可能只是 GDB 插入断点时查询物理地址，不是 guest 的真实 TLB 填充；
- 如果调用栈经过 `riscv_cpu_tlb_fill()`/`tlb_fill()`，才是 guest 执行过程中的真实地址翻译。

#### 终端 3：RISC-V GDB 调试内核

```bash
make gdb
```

进入 GDB 后：

```gdb
(gdb) set remotetimeout unlimited
(gdb) b kernel_execve
(gdb) b do_execve
(gdb) b exception_handler
(gdb) b __trapret
(gdb) c
```

`set remotetimeout unlimited` 用于避免双 GDB 同时停住时出现远程包超时。

对 `hello` 加载用户 ELF 的调试符号（`0x800020` 是当前用户 ELF 的 `.text` 起始地址）：

```gdb
(gdb) add-symbol-file obj/__user_hello.out 0x800020
(gdb) disassemble 0x80009a,0x8000ae
```

跟踪 `ecall` / `sret` 时，宿主侧应先禁用之前用于地址翻译分析的高频断点，避免每次 TLB 查询都使 guest GDB 停止响应。

#### 4.7.3 观察 `ecall`

**（1）定位本次系统调用**

选择 `hello` 的第一次字符输出作为单次跟踪对象。用户库 `user/libs/syscall.c` 约定将系统调用号放入 `a0`，参数放入 `a1` 至 `a5`。当前构建产物 `obj/user/hello.asm` 的对应反汇编如下：

```asm
80009a:  mv      a1,a0
80009e:  li      a0,30
8000a6:  ecall                    # 00000073
8000aa:  sext.w  a0,a0            # ecall 返回后的下一条指令
8000ac:  ret
```

用户程序进入 `main()` 后调用 `cprintf()` 输出 `Hello world!!.`。第一次 `sys_putc` 调用中，`a0 = 0x1e = SYS_putc`，`a1 = 0x48`，即字符 `H`。因此跟踪到的是一次真实的用户态输出服务，而不是 SBI 调用或定时器中断。

**（2）QEMU 侧实测结果**

在宿主 GDB 中附加 QEMU 后设置条件断点，过滤掉其他异常和定时器中断：

```gdb
(gdb) b riscv_cpu_do_interrupt if cs->exception_index == 8
(gdb) c
(gdb) display /x env->pc
(gdb) display /x env->sepc
(gdb) display /x env->scause
(gdb) display /x env->mstatus
(gdb) display env->priv
(gdb) p/x env->stvec
(gdb) p/x env->gpr[2]
(gdb) n
```

下面为 12 月 3 日实际 GDB 单步记录整理出的数值。表中“处理前”是进入 QEMU 的异常处理函数、尚未改写相关 CSR 的状态，“处理后”是 QEMU 完成 S 态陷入操作的状态。

| 观察项 | QEMU 处理前（实测） | QEMU 处理后（实测） | 分析 |
|---|---|---|---|
| `env->priv` | `0` | `1` | CPU 从 U 态进入 S 态 |
| `env->pc` | `0x8000a6` | `0xffffffffc0200e14` | 从用户 `ecall` 转到内核 `__alltraps` |
| `env->sepc` | `0x800020` | `0x8000a6` | 保存本次异常指令地址，而非其下一条指令 |
| `env->scause` | `0x8000000000000005` | `0x8` | 原值是先前 S 态时钟中断留下的值；本次异常是 U 态 `ecall` |
| `env->mstatus` | `0xa000460a2` | `0xa000460a0` | `SIE` 从 1 变为 0，`SPIE=1`、`SPP=0` |

其他实测值：`stvec = 0xffffffffc0200e14`，用户 `sp = 0x7ffffee0`，`a0 = 0x1e`，`a1 = 0x48`。`stvec` 低两位为 0，说明采用 Direct 模式。调用栈包含 `riscv_cpu_do_interrupt -> cpu_handle_exception -> cpu_exec -> tcg_cpus_exec`，表明这次断点处于 guest 实际执行产生的异常处理路径。

需要注意，`sepc`、`scause` 在异常处理前保存的是上一次陷入留下的状态；它们不会因为执行普通用户指令而自动清零。只有处理本次 `ecall` 后的 `scause=8` 才表示当前异常类型。

**（3）对照 QEMU 源码与特权级变化**

QEMU 7.0.0 的 `target/riscv/insn_trans/trans_privileged.c.inc` 中，`trans_ecall()` 调用 `generate_exception(ctx, RISCV_EXCP_U_ECALL)`。TCG 生成异常 helper 调用，而不是直接按照普通函数调用方式跳转到内核。随后 `target/riscv/cpu_helper.c` 的 `riscv_cpu_do_interrupt()` 根据当前特权级及异常委托关系选择 S 态处理分支。其核心逻辑为：

```c
s = set_field(s, MSTATUS_SPIE, get_field(s, MSTATUS_SIE));
s = set_field(s, MSTATUS_SPP, env->priv);
s = set_field(s, MSTATUS_SIE, 0);
env->mstatus = s;
env->scause = cause | ((target_ulong)async << (TARGET_LONG_BITS - 1));
env->sepc = env->pc;
```

其后将 `env->pc` 设置为由 `stvec` 决定的入口地址，并调用 `riscv_cpu_set_mode(env, PRV_S)`。这与上表中 `sepc`、`scause`、`pc` 和 `priv` 的变化逐项对应。`mstatus` 的相关位也与源码吻合：`SIE` 为 bit 1，`SPIE` 为 bit 5，`SPP` 为 bit 8；两次实测值相差 `0x2`，正是 SIE 位被清零。由于原特权级是 U，SPP 保持 0。

**（4）ucore 侧换栈与系统调用分发**

内核反汇编 `obj/kernel.asm` 证实，实际陷入 PC 对应：

```asm
ffffffffc0200e14 <__alltraps>:
ffffffffc0200e14: csrrw sp,sscratch,sp
ffffffffc0200e18: bnez  sp,ffffffffc0200e20
ffffffffc0200e1c: csrr  sp,sscratch
ffffffffc0200e20: addi  sp,sp,-288
```

RISC-V 的异常入口操作并不自动切换通用寄存器或栈。设本进程内核栈顶为 `K`，则此次陷入前的用户栈指针为实测的 `0x7ffffee0`；根据 `SAVE_ALL` 的实际指令可推导出下面的变化（`K` 的绝对值未在本次记录中保存）：

| 阶段 | `sp` | `sscratch` | 说明 |
|---|---|---|---|
| 进入 `__alltraps` 时 | `0x7ffffee0` | `K` | QEMU 已切换特权级和 PC，栈尚未软件切换 |
| 执行 `csrrw` 后 | `K` | `0x7ffffee0` | 交换用户栈指针与内核栈顶 |
| 执行 `addi sp,sp,-288` 后 | `K-288` | `0x7ffffee0` | RV64 的 36 个机器字组成 trapframe |
| 保存完现场 | `K-288` | `0` | 原用户 `sp` 存入 `tf->gpr.sp`，清零 sscratch 以区分内核态嵌套异常 |

在 guest GDB 中可以通过 `b exception_handler if tf->cause == 8 && tf->epc == 0x8000a6` 定位此现场，并检查 `tf->cause`、`tf->epc`、`tf->status` 和 `tf->gpr.a0/a1/sp`。源码 `trap.c` 对 `CAUSE_USER_ECALL` 先执行 `tf->epc += 4`，所以本次返回地址应成为 `0x8000aa`，而后 `syscall()` 将 `sys_putc()` 的返回值 0 写回 `tf->gpr.a0`。这一软件修正不可省略：如果 `sepc` 保持 `0x8000a6`，返回用户态时会重复执行同一条 `ecall`。

本节的 CSR 绝对数值来自已有实测记录，换栈及系统调用分发的后续值由当前源码和反汇编推导，未将推导值冒充为新的 GDB 实测输出。

#### 4.7.4 观察 `sret`

**（1）两种返回场景**

`sret` 既用于首个用户程序的首次启动，也用于处理完 `ecall` 后恢复用户执行。两种场景走同一条 `__trapret` 恢复路径，但 `trapframe.epc` 的来源不同：

| 场景 | `sepc` 的来源 | 返回目标 |
|---|---|---|
| 首次启动 `hello` | `do_execve()` 将 ELF 的 `e_entry` 写入 trapframe | `0x800020 <_start>` |
| 本次 `sys_putc` 返回 | `exception_handler()` 将原 `epc` 加 4 | `0x8000aa <sys_putc+16>` |

注意，`__trapret` 的入口还不是 `sret` 指令本身。实际构建产物中的关键地址如下：

```asm
ffffffffc0200e84 <__trapret>:
    ...
ffffffffc0200e94: addi t0,sp,288
ffffffffc0200e98: csrw sscratch,t0
ffffffffc0200e9c: csrw sstatus,s1
ffffffffc0200ea0: csrw sepc,s2
    ...                         # 恢复通用寄存器，最后恢复 sp
ffffffffc0200ee2: sret          # 10200073
```

**（2）返回状态的核对与结果分析**

本次已保留的真实运行证据是：在随后第一次用户 `ecall` 到达 QEMU 异常处理入口之前，`env->priv=0`、`env->pc=0x8000a6`、用户 `sp=0x7ffffee0`。这从运行结果上验证了首次进入 U 态成功；不能据此声称已经保存了 `sret` 单步前后所有寄存器的独立快照。

针对上节同一次 `sys_putc`，结合已实测的陷入前现场、`sys_putc` 的返回值和 `RESTORE_ALL` 的反汇编，得到下表作为返回阶段的核对结果。表中预期状态须现场复测确认，并非新的实测日志。

| 观察项 | `sret` 指令执行前（推导） | `sret` 执行后（推导） |
|---|---|---|
| CPU 特权级 | S（`priv=1`） | U（`priv=0`） |
| `pc` | `0xffffffffc0200ee2` | `0x8000aa` |
| `sepc` | `0x8000aa` | `0x8000aa`（不由 `sret` 递增） |
| `SPP` | `0` | `0` |
| `SPIE` | `1` | `1` |
| `SIE` | `0` | `1` |
| `sp` | `0x7ffffee0` | `0x7ffffee0` |
| `sscratch` | `K`（内核栈顶） | `K` |
| `a0` | `0`（`sys_putc` 返回值） | `0` |

上述 `sp` 已在 `sret` 前由最后一条恢复 `sp` 的加载指令恢复为用户栈指针。真正的 `sret` 只负责特权级、PC 与相关状态位的转换，不负责恢复所有通用寄存器；恢复完整现场是 `RESTORE_ALL` 软件的责任。`SIE=1` 表示恢复先前的 SIE 状态；U 态是否能响应委托给 S 态的中断还遵循 RISC-V 的特权级中断规则，不能简单地认为清零 SIE 就能让用户程序永久关闭时钟中断。

**（3）对照 QEMU 对 `sret` 的翻译与执行**

在 QEMU 7.0.0 的 `target/riscv/insn_trans/trans_privileged.c.inc` 中，`trans_sret()` 生成 `gen_helper_sret(cpu_pc, cpu_env)`，随后退出当前翻译块，不直接 chain 到下一块。运行时 `target/riscv/op_helper.c` 的 `helper_sret()` 读取 `env->sepc` 得到 `retpc`，根据 `mstatus.SPP` 得到 `prev_priv`，将 `SPIE` 恢复到 `SIE`，再置 `SPIE=1`、清 `SPP`，调用 `riscv_cpu_set_mode(env, prev_priv)` 并返回 `retpc`。TCG 将该返回值写入 guest PC，下一次执行按新的特权级和 PC 重新选择翻译块。这解释了为什么 `sret` 不只是普通的跳转指令。

**（4）现场复测命令**

在 guest GDB 确认已装载 `hello` 后，可以按以下命令记录完整快照；`0x8000aa` 条件用于避免命中 `init_main` 或其他系统调用的返回路径：

```gdb
(gdb) b *0xffffffffc0200ee2 if $sepc == 0x8000aa
(gdb) c
(gdb) x/i $pc
(gdb) info registers pc sp a0 sepc sstatus sscratch
(gdb) si
(gdb) x/i $pc
(gdb) info registers pc sp a0 sepc sstatus sscratch
```

宿主 GDB 可在同一返回场景中设置：

```gdb
(gdb) b helper_sret if env->sepc == 0x8000aa
(gdb) c
(gdb) p/x env->sepc
(gdb) p/x env->mstatus
(gdb) p env->priv
(gdb) finish
```

`finish` 可观察 helper 返回的目标地址；宿主 GDB 继续执行后，再回 guest GDB 确认实际 PC 是否到达 `0x8000aa`。两侧调试时，若 guest 单步等待而宿主正停在 QEMU 断点，需先在宿主侧继续执行。首次进入 U 态亦可用 `sepc == 0x800020` 筛选。本报告当前没有另一次独立的 `sret` 单步记录，故保留上述可复测步骤和明确标注的状态推导。

#### 4.7.5 QEMU TCG 与 TLB 判读

在 QEMU GDB 中，`get_physical_address()` 命中后可以读取：

```gdb
(gdb) p/x env->satp
(gdb) p/x base
(gdb) p/x idx
(gdb) p/x pte_addr
(gdb) x/gx pte_addr
```

`base` 是当前页表根物理页地址，`idx` 是页表索引，`pte_addr = base + idx * 8`。结合 `satp.PPN`、`PTE` 的 `R/W/X` 位，可以判断当前是 Sv39 的根级、中间级还是叶子项。

若要观察 TCG 翻译块，可以在调试版 QEMU 中增加：

```gdb
(gdb) b tcg_gen_code
(gdb) c
(gdb) p/x tb->pc
(gdb) p/x tb->size
```

`tcg_gen_code()` 是 QEMU 将 guest 指令翻译成 TCG 中间表示并生成宿主代码的路径之一。需要区分：

- `get_physical_address()`：地址翻译/页表查询；
- `tlb_fill()`：TLB 未命中后填充翻译缓存；
- `tcg_gen_code()`：生成/翻译执行块，不是页表查询本身。

本任务的实测与复测证据应分别保留：

- `ecall` 前后的 `sepc/scause/sstatus`；
- `sret` 前后的 `sepc/sstatus/sscratch`；
- QEMU 侧 `addr/access_type/mmu_idx/satp` 与调用栈；
- 对应的 `trapentry.S`、`trap.c`、`user/libs/syscall.c` 源码位置。

本次实测已经利用 QEMU 异常处理的调用栈和 `env->priv/pc/sepc/scause/mstatus` 对照验证 `ecall` 的特权级转换。TLB 和翻译块部分保留源码分析与定位方法；没有记录到的数值不作为实测结果。由于内核地址可能随构建变化，复测时应先核对 `obj/kernel.sym`、`obj/kernel.asm` 和 `obj/user/hello.asm` 中的符号与指令地址。



---

## 五、测试与验证

### 5.1 源码静态核对

| 检查项 | 当前核对结果 |
|--------|--------------|
| 系统调用分发 | 检查了调用号边界、稀疏表空项以及 `a0` 的返回值写回 |
| `epc` 前移 | `CAUSE_USER_ECALL` 分支先执行 `tf->epc += 4`，再调用 `syscall()` |
| 等待与回收顺序 | 查找和登记睡眠位于同一关中断区，写回退出码先于解绑和释放 |
| 写回权限 | `copy_to_user()` 同时检查 VMA 与目标页表项，覆盖跨页情形 |
| 时钟与终止路径 | 用户态时钟陷入申请调度，调度返回后仍检查 `PF_EXITING` |
| 差异格式 | 对当前代码运行 `git diff --check`，检查通过 |

### 5.2 最终版本编译

在容器的 `code/` 目录运行 `make`，构建通过。

### 5.3 构造 `trapframe` 的系统调用与进程控制测试

### 5.4 首个用户进程与双向换栈运行验证

**负责人**

2413073-唐涵城

在 `code/` 目录分别构建并运行 `hello` 与 `testbss`：

```bash
make build-hello
make qemu
make build-testbss
make qemu
```

`hello` 的预期输出：

```text
kernel_execve: pid = 2, name = "hello".
Hello world!!.
I am process 2.
hello pass.
all user-mode processes have quit.
init check memory pass.
```

它验证：

- `init_main` 能创建 `user_main`；
- `kernel_execve` 能把内核线程切换为用户进程；
- ELF 入口、用户栈和 `sret` 路径正常；
- 用户进程退出后能被 `init_main` 回收；
- 物理页和 SLOB 分配器的内存基线回到启动前。

`testbss` 的预期输出包含：

```text
Making sure bss works right...
Yes, good.  Now doing a wild write off the end...
testbss may pass.
```

`bigarray` 位于用户 BSS，初始值必须全部为 0；程序检查通过后故意越界写，触发用户异常并由异常退出路径结束。该测试同时验证 `load_icode()` 的整页清零、文件数据复制和 BSS 边界。

双向换栈由第 4.7 节的实际 `ecall` 记录、构建产物反汇编及返回路径状态分析补充：

- 实测 `ecall` 将 CPU 从 U 态切换到 S 态，`pc` 从 `0x8000a6` 变为 `__alltraps` 的 `0xffffffffc0200e14`，`sepc=0x8000a6`，`scause=8`；
- 对照 `SAVE_ALL` 和 `RESTORE_ALL`，`sscratch` 交换得到内核栈，`trapframe` 保存用户 `sp`，返回前将内核栈顶写回 `sscratch` 并恢复用户栈；
- 本次 `ecall` 的预期返回地址是 `0x8000aa`。首次进入 U 态的运行结果已由随后的用户 `ecall` 实测特权级验证；`sret` 前后的完整快照仍按第 4.7.4 节复测。

### 5.5 进程控制与页表输出运行验证

### 5.6 官方评分与完整回归

在课程容器中执行 `make grade GDB=gdb-multiarch`，得到 `Total Score: 130/130`。原分支的一次基线运行中，`forktest` 已输出功能和内存回收通过标志，但多个子进程的字符输出交错，导致评分脚本未匹配到一行预期输出。

### 5.7 日志

```text
badsegment:              (2.0s)
  -check result:                             OK
  -check output:                             OK
divzero:                 (2.0s)
  -check result:                             OK
  -check output:                             OK
softint:                 (2.0s)
  -check result:                             OK
  -check output:                             OK
faultread:               (2.1s)
  -check result:                             OK
  -check output:                             OK
faultreadkernel:         (2.1s)
  -check result:                             OK
  -check output:                             OK
hello:                   (2.1s)
  -check result:                             OK
  -check output:                             OK
testbss:                 (2.1s)
  -check result:                             OK
  -check output:                             OK
pgdir:                   (2.1s)
  -check result:                             OK
  -check output:                             OK
yield:                   (2.1s)
  -check result:                             OK
  -check output:                             OK
badarg:                  (2.0s)
  -check result:                             OK
  -check output:                             OK
exit:                    (2.1s)
  -check result:                             OK
  -check output:                             OK
spin:                    (2.0s)
  -check result:                             OK
  -check output:                             OK
forktest:                (2.1s)
  -check result:                             OK
  -check output:                             OK
Total Score: 130/130
```

### 5.8 COW 专项测试

在课程容器的 `code/` 目录运行下列命令。构建时的 `TEST_COW` 让 `init_main()` 先执行内核检查，再启动 `cowtest` 用户程序。[Makefile](../code/Makefile)

```sh
make run-nox-cowtest
```

| 层次 | 测试与断言 |
|------|------------|
| 内核，初始共享与首次写入 | 建立三份地址空间，断言两个可写 VMA 页在三者中分别指向同一原页、`PTE_W = 0` 且引用计数为 3。对其中一页触发写缺页，验证只分配一页、整页内容一致，并核对原页引用数下降。 |
| 内核，跨页写回 | 在启用测试页表时写入跨两页的 4 字节。检查两页均建立私有副本，原页和此次写入范围之外的数据完整。 |
| 内核，独占恢复与失败路径 | 验证剩余映射恢复写权限时复用原物理页且空闲页数保持原值。耗尽空闲页验证写缺页失败后 PTE 与引用计数保持原值，再仅留一页验证 `copy_range()` 中下级页表分配失败时归还临时分配。销毁地址空间后检查内存回到基线。 |
| 用户态，父子写隔离 | 子进程首次写入后检查同页的其余字节，父进程等待子进程退出后复核原页全量内容。另一个子进程仍存活时，父进程分别直接写入数据页，并用 `waitpid()` 写回独立页上的退出码。 |
| 用户态，真正只读保护 | 子进程向只读代码段发起写入，退出状态为 `-E_KILLED`。父进程尝试向只读代码段写回退出码时得到 `-E_INVAL`，随后使用合法地址回收同一个子进程。 |

专项测试在 QEMU 中连续三次输出 `[Test COW page state] PASS`、`cowtest pass.` 和 `init check memory pass.`。在独立临时副本中将 fork 改为立即复制时，内核页表权限断言按预期失败，说明测试能区分写时复制和立即复制。[内核测试](../code/tools/test_cow.c) · [用户态测试](../code/user/cowtest.c)

---

## 六、实验总结与收获

### 6.1 分工总结

**林泽森**

完成了用户态系统调用封装、内核分发和已列出的系统调用入口，并实现退出、等待、主动让出 CPU 和终止目标进程。把时钟抢占、异常退出、父子唤醒和僵尸回收接入同一条进程控制路径。

**唐涵城**

完成了模块二的创建与装载链：`alloc_proc()`、`copy_thread()`、`kernel_thread()`、`proc_init()`、`do_fork()` 的进程创建框架、`init_main()`、`user_main()`、`kernel_execve()`、`do_execve()` 和 `load_icode()`。重点处理了内核线程到用户进程的切换、ELF 头与 `PT_LOAD` 校验、`p_filesz`/`p_memsz` 与 BSS 清零、用户栈映射以及 `trapframe` 的 `sepc/sp/sstatus` 设置；同时完成 Challenge 2 的构建/启动/运行对比和双 GDB 分支任务，保留 `ecall`、`sret`、QEMU TCG/TLB 的寄存器与源码证据。内存基线检查使用 `nr_free_pages()` 与 `kmalloc_free_bytes()`，避免把 SLOB 缓存误判为泄漏。

**尤祺乐**

完成了模块三的普通 fork 地址空间复制和 Challenge 1 的 COW 实现。普通 fork 路径中，`copy_mm()` 区分 `CLONE_VM`、内核线程和普通用户进程，普通路径创建新 `mm`、根页表并在 `oldmm` 锁内调用 `dup_mmap()`；`dup_mmap()` 按 VMA 复制区间和权限；`copy_range()` 按页建立父子映射，并为后续 COW 保留 `share` 参数。

COW 采用 Linux 风格的 VMA/fault 判定，不新增 `PTE_COW`：`copy_range(share=true)` 把父子 PTE 都清为只读并共享物理页，`do_pgfault()` 只在 store 缺页、地址属于可写 VMA、PTE 有效且用户可读、`PTE_W=0` 时进入 COW；`do_cowfault()` 根据 `page_ref` 在“原地恢复写权限”和“分配新页复制”之间选择；`copy_to_user()` 在内核写用户栈前主动解除 COW。该路径通过 `cowtest`、`badarg`、`exit`、`forktest` 和 `faultread` 验证，并在报告中补充了 COW 状态转换、Dirty COW 对照和单核 QEMU 下的边界说明。

### 6.2 主要问题与解决

| 问题 | 现象或发现方式 | 处理 |
|------|----------------|------|
| 保留旧的 `do_exit()` 占位定义 | 新实现与占位同时存在，语法检查报 `redefinition of 'do_exit'` | 删除旧占位，保留模块四中的完整实现 |
| 页表检查插入了错误的复制函数 | 代码检查发现检查用户写权限的循环位于 `copy_from_user()`，其目标是内核缓冲区 | 将循环移至 `copy_to_user()` 的区间检查与 `memcpy()` 之间 |
| 用户态封装的参数数量与宽度不一致 | 源码核对发现无参调用也固定读取五个可变参数，原汇编还用 `sd` 向 `int` 大小的返回槽写入 8 字节 | 改用固定的机器字参数，将返回值直接绑定到 `a0` |
| 用户忙循环缺少让出 CPU 的机会 | 对照 `spin` 发现原时钟中断只计数，用户进程的死循环没有主动调度点 | 用户态时钟中断设置 `need_resched`，在 trap 返回前调用调度器 |
| `divzero` 被 GCC 15 优化 | `1 / zero` 在编译期被折叠为 0，评分要求 `-1` | 在 `user/divzero.c` 中使用显式 RISC-V `div` 指令 |

### 6.3 本部分知识点与 OS 原理的对应

| 实验知识点 | 对应的 OS 原理 | 本实验中的体现 |
|------------|----------------|----------------|
| 调用号、参数与返回值 | 系统调用 ABI 约定用户库和内核之间的机器级接口 | `a0` 在陷入前保存调用号，返回时保存结果，`a1` 至 `a5` 保存参数 |
| 陷入现场与栈切换 | 特权级切换需要保存可恢复的执行状态，并使用内核可控的栈 | `sscratch` 与 `sstatus.SPP` 配合管理 `sp`，`trapframe` 保存寄存器 |
| 可中断等待 | 睡眠与唤醒协调进程对资源状态的等待 | `WT_CHILD` 与 `PF_EXITING` 决定等待进程被唤醒后是重新查找还是退出 |
| 进程资源的分阶段回收 | 执行结束与进程表项回收发生在不同阶段 | `do_exit()` 释放当前进程的用户地址空间引用，`do_wait()` 最终释放栈和 PCB |
| 用户指针校验 | 内核访问用户地址时需要验证地址范围与页权限 | `copy_to_user()` 同时检查 VMA 和页表项，写回成功后才回收子进程 |
| 抢占调度 | 时钟让内核有机会从持续运行的用户进程收回 CPU | 设置 `need_resched` 后，在返回 U 态之前进入 `schedule()` |

### 6.4 尚未涉及的重要 OS 原理知识点

### 6.5 实验总结

本部分最需要核对的是跨函数的顺序约定。`sys_fork()` 依赖已经推进的 `epc`，父进程依赖子进程在发出唤醒之前发布退出码和僵尸状态，`waitpid()` 依赖写回成功后才移除僵尸。单个函数通过编译后，仍要结合调用链和进程状态检查这些约定。

---
