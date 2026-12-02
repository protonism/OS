# ucore lab5 当前状态与 COW 说明

- 当前分支：`lab5-yukio`
- 最新提交：`64611f6 尝试实现COW`
- 基线：`04052f6 完成普通fork`
- 当前 COW 采用 **Linux 风格的 VMA/fault 判定**，不新增 `PTE_COW` 软件位。

---

## 一、目前内核运行/验收存在的 3 个问题

这三个问题不是模块三 `copy_mm`/`dup_mmap`/`copy_range` 的实现错误，但会共同阻塞完整的 `make grade`。

### 1. `init_main()` 的空闲页严格断言

`kern/process/proc.c` 中：

```c
assert(nr_free_pages() == free_before);
```

在 32 个孩子的 `forktest` 中会出现：

```text
free_before - nr_free_pages() = 2
```

`forktest` 本身已经输出：

```text
forktest pass.
all user-mode processes have quit.
```

但随后触发：

```text
kernel panic at kern/process/proc.c:...
    assertion failed: nr_free_pages() == free_before
```

因此 `init check memory pass.` 不会输出，评分用例失败。

当前判断：

- 1、2、4、8、16 个孩子时差值通常为 0；
- 32 个孩子时为 2；
- `kallocated()` 没有随孩子数量线性增长；
- 更像 SLOB 页缓存/arena 保留，而不是每个子进程泄漏。

处理建议：

- 与模块二负责人确认该断言是否必须严格相等；
- 若确认是 SLOB 缓存，可放宽为允许固定小差值，或只打印警告；
- 不建议模块三单方面删除这段检查。

### 2. `grade.sh` 的 `brkfun=readline` 构建顺序问题

`tools/grade.sh` 使用：

```sh
brkfun=readline
```

它依赖 QEMU 在测试结束后退出或命中 `readline`。

但当前构建顺序是：

```text
grade.sh 开头先做一次不带 -DDEBUG_GRADE 的普通 make
    -> trap.o 没有 DEBUG_GRADE
build-<prog> 只 touch kern/process/proc.c
    -> trap.c 不重新编译
    -> print_ticks() 不触发 EOT panic
    -> init_main 永久循环
    -> QEMU 不退出
    -> GDB 等到 ulimit/timeout
```

表现为每项测试可能等待约 120–128 秒。

处理建议：

- 把 `kern/trap/trap.c` 加入 `TOUCH_FILES`，让 `trap.c` 带 `DEBUG_GRADE` 重编译；
- 或每个测试前 `make clean` 后带 `-DDEBUG_GRADE` 构建；
- 或本地临时使用 `brkfun=` + 等待后结束 QEMU；
- **不要修改 `check_regexps`、测试用例或评分分值。**

### 3. `divzero` 被编译器优化

`user/divzero.c` 当前是：

```c
cprintf("value is %d.\n", 1 / zero);
```

当前 GCC 15.1 会把 `1 / zero` 优化成 `0`，但评分要求：

```text
value is -1.
```

处理建议：使用显式 RISC-V `div` 指令，例如：

```c
int one = 1;
int quotient;
asm volatile("div %0, %1, %2"
             : "=r"(quotient)
             : "r"(one), "r"(zero));
cprintf("value is %d.\n", quotient);
```

这是用户测试程序适配，不是内核模块三/COW 逻辑。

---

## 二、当前 COW 机制

### 2.1 设计概要

当前 COW 不使用 `PTE_COW`，判定依据是：

```text
VMA 可写
+ PTE present
+ PTE_W=0
+ store page fault
+ page_ref
```

fork 时：

```text
父 PTE -> 物理页 P，W=1
子 PTE -> 物理页 P，W=0（父 PTE 也改成 W=0）
page_ref(P) += 1
```

写缺页时：

```text
page_ref == 1 -> 直接恢复 PTE_W，不复制
page_ref > 1  -> 分配新页、复制、替换 PTE
```

### 2.2 在 Lab5 中正确的部分

以下逻辑对 Lab5 的匿名用户页 COW 是正确的：

1. **`dup_mmap()`**
   - 只对 `VM_WRITE` 的 VMA 使用 `share=true`；
   - 只读 VMA（如代码段）仍复制物理页；
   - 子进程 VMA 的 `start/end/flags` 被复制。

2. **`copy_range()`**
   - `share=true` 时，父 PTE 和子 PTE 都清 `PTE_W`；
   - 父子 PTE 指向同一个物理页；
   - `page_insert()` 增加共享页的 `page_ref`；
   - 父 PTE 修改后调用 `tlb_invalidate(from, start)`；
   - `share=false` 时执行独立物理页复制；
   - 不设置任何 COW 软件位。

3. **`do_pgfault()`**
   - 只处理 `CAUSE_STORE_PAGE_FAULT`；
   - 检查 VMA 存在、地址在范围内；
   - 检查 VMA 有 `VM_WRITE`；
   - 检查 PTE `PTE_V=1` 且 `PTE_U=1`；
   - 检查 `PTE_W=0`；
   - 其他缺页返回错误，不误走 COW。

4. **`do_cowfault()`**
   - `page_ref == 1`：直接恢复 `PTE_W`，不分配新页；
   - `page_ref > 1`：分配新页、复制整页；
   - 用 `page_insert()` 替换旧映射，旧页引用计数减一，新页引用计数加一；
   - 修改 PTE 后刷新 TLB。

5. **`copy_to_user()`**
   - 内核写用户内存不会自动触发用户态缺页；
   - 发现目标 PTE `PTE_W=0` 时，主动调用
     `do_pgfault(mm, CAUSE_STORE_PAGE_FAULT, page)`；
   - 重新 `get_pte()` 并确认可写后再 `memcpy`；
   - 这是 `waitpid` 写退出码、`badarg` 通过的关键。

6. **`exception_handler()`**
   - 用户 page fault 接入 `do_pgfault()`；
   - 失败时仍走原有用户异常退出路径；
   - 内核态访问用户页的 COW 缺页也可由同一路径处理。

7. **无 `PTE_COW`**
   - 当前 Lab5 不依赖 PTE 软件位；
   - 用 VMA、PTE 权限和 `page_ref` 表达 COW 状态；
   - 更接近 Linux 的做法。

### 2.3 在 Lab6–Lab9 中可能不正确的部分

当前实现是 **Lab5 单核、匿名页、简化版 COW**，后续实验会出现以下扩展问题。

#### Lab6：调度

- 不直接破坏 COW；
- 但调度点变多，`do_pgfault()`/`do_cowfault()` 没有 `mm` 锁；
- 当前单 hart、trap 关中断掩盖竞态，不能视为 SMP 安全。

#### Lab7：同步互斥

- 如果 `mm_lock` 改为 `semaphore_t mm_sem`，当前 `lock_mm()`/`unlock_mm()` 需要适配；
- 否则 COW 路径可能锁错字段或编译失败。

#### Lab8：文件系统

- `do_fork()` 要接入 `copy_files()`/`put_files()`；
- 当前 COW 核心仍在 `copy_mm()`/`dup_mmap()`，但 `do_fork()` 错误路径要同时释放文件表、内核栈和 PCB；
- Lab8 的 ELF 仍加载到匿名页，COW 本身不受影响。

#### Lab9：页面置换和 mmap

这是主要风险区。

1. **`do_pgfault()` 会被重写**
   - Lab9 的 `do_pgfault()` 要处理 swap、文件映射、匿名缺页；
   - 当前实现只处理“PTE 已存在”的 COW；
   - 如果直接替换，Lab9 会把 `PTE_W=0` 的 COW 页当成普通 present 页返回，导致写缺页死循环；
   - COW 分支必须放在 swap/file 分支之前，并保留 `page_ref` 快速路径。

2. **VMA 增加文件字段**
   - Lab9 的 `vma_struct` 增加 `vm_file`、`vm_pgoff`；
   - 当前 `dup_mmap()` 只复制 `start/end/flags`，fork 后会丢失文件映射信息；
   - 需要复制文件字段并维护文件引用计数。

3. **`MAP_SHARED` / `MAP_PRIVATE`**
   - 当前 `dup_mmap()` 只根据 `VM_WRITE` 判断是否 COW；
   - `MAP_SHARED` 的写必须共享可见，不能 COW；
   - 需要增加 `VM_SHARED`/`VM_MAYWRITE` 等标志，并让 `copy_range()` 区分共享映射和私有 COW。

4. **swap**
   - 当前 `copy_range()` 只处理 `PTE_V=1`；
   - 如果父进程页是 swap entry，子进程会丢失该页映射；
   - 需要选择“fork 前 swap-in 再共享”或实现 swap entry 的共享引用计数；
   - `swap_out()` 不能换出/释放 `page_ref > 1` 的 COW 共享页。

5. **页面置换**
   - COW 页可能被多个进程共享；
   - `swap_out()` 直接换出并 `free_page()` 会破坏其他进程的映射；
   - 需要识别共享页、检查引用计数，并保证换入后的 COW 状态。

6. **锁和 SMP**
   - 当前 `do_pgfault()`/`do_cowfault()` 没有 `mm` 锁；
   - 两个不同 mm 共享同一物理页时，`mm_lock` 也不能互相排斥；
   - SMP 需要页锁、原子 `page_ref`、PTE 重新验证，甚至 `anon_vma`/rmap。

7. **`PTE_W=1` 的异常缺页**
   - 当前 `do_pgfault()` 在 `PTE_W=1` 时直接返回 0；
   - 如果缺页实际由 `PTE_U=0`、权限或 A/D 状态引起，可能返回成功但指令重试后再次缺页；
   - 当前已检查 `PTE_U`，但未来仍应保证“只有真正可恢复的 COW 缺页才返回 0”。

8. **`copy_to_user()` 的边界**
   - 当前只处理“PTE 已存在”的页；
   - 如果 Lab9 引入按需分页/文件映射，目标页可能尚未建立；
   - 需要按 Lab9 的缺页框架先建立映射，再处理 COW。

---

## 三、当前建议

1. 先处理三项运行/验收问题：
   - 与模块二负责人确认 `nr_free_pages()` 断言；
   - 让 `trap.c` 带 `DEBUG_GRADE` 重编译，或本地使用 `brkfun=` 的测试 workaround；
   - 修复 `divzero` 的显式除法。
2. 保留当前 Linux 风格 COW 作为 Lab5 基线，不新增 `PTE_COW`。
3. 进入 Lab9 前，把以下扩展点单独设计：
   - VMA 的 `vm_file`/`vm_pgoff` 复制；
   - `VM_SHARED`/`VM_MAYWRITE` 判定；
   - `do_pgfault()` 中 COW 分支位于 swap/file 分支之前；
   - 共享 COW 页不参与 swap-out；
   - COW 路径的 `mm` 锁/页锁协议。
4. 任何阶段都不要修改评分检查逻辑、测试用例或分值来“绕过”问题；应修复内核实现或测试基础设施。
