#include <default_pmm.h>
#include <best_fit_pmm.h>
#include <defs.h>
#include <error.h>
#include <kmalloc.h>
#include <memlayout.h>
#include <mmu.h>
#include <pmm.h>
// lab5 添加头文件 -lzs
#include <proc.h>
#include <sbi.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>
#include <riscv.h>
#include <dtb.h>

// virtual address of physical page array
struct Page *pages;
// amount of physical memory (in pages)
size_t npage = 0;
// The kernel image is mapped at VA=KERNBASE and PA=info.base
uint_t va_pa_offset;
// memory starts at 0x80000000 in RISC-V
// DRAM_BASE defined in riscv.h as 0x80000000
const size_t nbase = DRAM_BASE / PGSIZE;

// virtual address of boot-time page directory
pde_t *boot_pgdir_va = NULL;
// physical address of boot-time page directory
uintptr_t boot_pgdir_pa;

// physical memory management
const struct pmm_manager *pmm_manager;


static void check_alloc_page(void);
static void check_pgdir(void);
static void check_boot_pgdir(void);

// init_pmm_manager - initialize a pmm_manager instance
static void init_pmm_manager(void) {
    pmm_manager = &best_fit_pmm_manager;
    cprintf("memory management: %s\n", pmm_manager->name);
    pmm_manager->init();
}

// init_memmap - call pmm->init_memmap to build Page struct for free memory
static void init_memmap(struct Page *base, size_t n) {
    pmm_manager->init_memmap(base, n);
}

// alloc_pages - call pmm->alloc_pages to allocate a continuous n*PAGESIZE
// memory
struct Page *alloc_pages(size_t n) {
    struct Page *page = NULL;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        page = pmm_manager->alloc_pages(n);
    }
    local_intr_restore(intr_flag);
    return page;
}

// free_pages - call pmm->free_pages to free a continuous n*PAGESIZE memory
void free_pages(struct Page *base, size_t n) {
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        pmm_manager->free_pages(base, n);
    }
    local_intr_restore(intr_flag);
}

// nr_free_pages - call pmm->nr_free_pages to get the size (nr*PAGESIZE)
// of current free memory
size_t nr_free_pages(void) {
    size_t ret;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        ret = pmm_manager->nr_free_pages();
    }
    local_intr_restore(intr_flag);
    return ret;
}

//lab2 请补充你在lab2中的代码 - thc
//lab2 function1: 从 lab2 迁移的物理内存初始化
static void page_init(void) {
    extern char end[];  // tools/kernel.ld 在 .bss 末尾提供

    // 虚实映射偏移必须先设置，后面的 PADDR 依赖它
    va_pa_offset = PHYSICAL_MEMORY_OFFSET;

    // 从设备树取得物理内存范围
    uint64_t mem_base = get_memory_base();
    uint64_t mem_size = get_memory_size();

    if (mem_base == 0 || mem_size == 0) {
        panic("page_init: invalid DTB memory info");
    }
    if (mem_base < DRAM_BASE) {
        panic("page_init: memory base below DRAM_BASE");
    }
    if (mem_size > (uint64_t)-1 - mem_base) {  // 防止 base + size 溢出
        panic("page_init: physical memory range overflows");
    }
    uint64_t mem_end = mem_base + mem_size;

    // npage 是内存末尾的绝对页号（不是页数）
    npage = PPN(mem_end);
    if (npage <= nbase) {
        panic("page_init: npage <= nbase");
    }

    // 描述符数组紧接内核 end 之后，按页对齐
    pages = (struct Page *)ROUNDUP((uintptr_t)end, PGSIZE);

    // 注意：这里必须用 PADDR(pages) 定位数组物理地址；
    // page2pa(pages) 返回的是 DRAM_BASE，它是 pages[0] 所描述的物理页。
    uintptr_t page_array_pa = PADDR((uintptr_t)pages);
    uintptr_t page_array_end =
        page_array_pa + sizeof(struct Page) * (npage - nbase);
    if (page_array_end > mem_end) {
        panic("page_init: Page array exceeds physical memory");
    }

    // 先把全部描述符标记为 reserved。数组位于 .bss 之外，
    // kern_init() 的 memset(edata, end - edata) 不会清零它，必须显式初始化。
    for (size_t i = 0; i < npage - nbase; i++) {
        pages[i].flags = 0;
        pages[i].property = 0;
        set_page_ref(&pages[i], 0);
        SetPageReserved(&pages[i]);
    }

    // 首个完整空闲页：跳过描述符数组，按页向上取整
    uintptr_t freemem = ROUNDUP(page_array_end, PGSIZE);

    // 与 DTB 给出的内存起始地址求交（QEMU 下 mem_base == DRAM_BASE）
    if (freemem < mem_base) {
        freemem = ROUNDUP(mem_base, PGSIZE);
    }

    cprintf("page_init: memory [0x%016lx, 0x%016lx), free start 0x%016lx, "
            "npage=%lu\n",
            (unsigned long)mem_base, (unsigned long)mem_end,
            (unsigned long)freemem, (unsigned long)npage);

    // 只有存在完整空闲页时才注册；否则终止初始化
    if (PPN(freemem) >= npage) {
        panic("page_init: no complete free page left");
    }
    init_memmap(pa2page(freemem), npage - PPN(freemem));
}

static void enable_paging(void)
{
    write_csr(satp, 0x8000000000000000 | (boot_pgdir_pa >> RISCV_PGSHIFT));
}

// boot_map_segment - setup&enable the paging mechanism
// parameters
//  la:   linear address of this memory need to map (after x86 segment map)
//  size: memory size
//  pa:   physical address of this memory
//  perm: permission of this memory
static void boot_map_segment(pde_t *pgdir, uintptr_t la, size_t size,
                             uintptr_t pa, uint32_t perm)
{
    assert(PGOFF(la) == PGOFF(pa));
    size_t n = ROUNDUP(size + PGOFF(la), PGSIZE) / PGSIZE;
    la = ROUNDDOWN(la, PGSIZE);
    pa = ROUNDDOWN(pa, PGSIZE);
    for (; n > 0; n--, la += PGSIZE, pa += PGSIZE)
    {
        pte_t *ptep = get_pte(pgdir, la, 1);
        assert(ptep != NULL);
        *ptep = pte_create(pa >> PGSHIFT, PTE_V | perm);
    }
}

// boot_alloc_page - allocate one page using pmm->alloc_pages(1)
// return value: the kernel virtual address of this allocated page
// note: this function is used to get the memory for PDT(Page Directory
// Table)&PT(Page Table)
static void *boot_alloc_page(void)
{
    struct Page *p = alloc_page();
    if (p == NULL)
    {
        panic("boot_alloc_page failed.\n");
    }
    return page2kva(p);
}

// pmm_init - setup a pmm to manage physical memory, build PDT&PT to setup
// paging mechanism
//         - check the correctness of pmm & paging mechanism, print PDT&PT
void pmm_init(void) {
    // We need to alloc/free the physical memory (granularity is 4KB or other
    // size).
    // So a framework of physical memory manager (struct pmm_manager)is defined
    // in pmm.h
    // First we should init a physical memory manager(pmm) based on the
    // framework.
    // Then pmm can alloc/free the physical memory.
    // Now the first_fit/best_fit/worst_fit/buddy_system pmm are available.
    init_pmm_manager();

    // detect physical memory space, reserve already used memory,
    // then use pmm->init_memmap to create free page list
    page_init();

    // use pmm->check to verify the correctness of the alloc/free function in a
    // pmm
    check_alloc_page();

    // create boot_pgdir, an initial page directory(Page Directory Table, PDT)
    extern char boot_page_table_sv39[];
    boot_pgdir_va = (pde_t *)boot_page_table_sv39;
    boot_pgdir_pa = PADDR(boot_pgdir_va);
    cprintf("satp virtual address: 0x%016lx\nsatp physical address: 0x%016lx\n",
            boot_pgdir_va, boot_pgdir_pa);

    check_pgdir();
    static_assert(KERNBASE % PTSIZE == 0 && KERNTOP % PTSIZE == 0);
    // now the basic virtual memory map(see memalyout.h) is established.
    // check the correctness of the basic virtual memory map.
    check_boot_pgdir();
    kmalloc_init();
}

// get_pte - get pte and return the kernel virtual address of this pte for la
//        - if the PT contians this pte didn't exist, alloc a page for PT
// parameter:
//  pgdir:  the kernel virtual base address of PDT
//  la:     the linear address need to map
//  create: a logical value to decide if alloc a page for PT
// return vaule: the kernel virtual address of this pte
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)
{
    pde_t *pdep1 = &pgdir[PDX1(la)];
    // 补上 get_pte() 的分配失败回滚 -lzs
    pde_t saved_pdep1 = *pdep1;
    struct Page *new_middle = NULL;
    if (!(*pdep1 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        // 补上 get_pte() 的分配失败回滚 -lzs
        new_middle = page;
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        // 指向下级页表属于非叶项，U位为0 -lzs
        *pdep1 = ptd_create(page2ppn(page));
        // 全量刷新 -lzs
        flush_tlb();
    }
    pde_t *pdep0 = &((pte_t *)KADDR(PDE_ADDR(*pdep1)))[PDX0(la)];
    if (!(*pdep0 & PTE_V))
    {
        struct Page *page;
        // 修改第二个分配分支中的失败处理 -lzs
        if (!create || (page = alloc_page()) == NULL) {
            if (new_middle != NULL) {
                *pdep1 = saved_pdep1;
                flush_tlb();

                set_page_ref(new_middle, 0);
                free_page(new_middle);
            }
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        // 指向下级页表属于非叶项，U位为0 -lzs
        *pdep0 = ptd_create(page2ppn(page));
        // 全量刷新 -lzs
        flush_tlb();
    }
    return &((pte_t *)KADDR(PDE_ADDR(*pdep0)))[PTX(la)];
}

// get_page - get related Page struct for linear address la using PDT pgdir
struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep_store != NULL)
    {
        *ptep_store = ptep;
    }
    if (ptep != NULL && *ptep & PTE_V)
    {
        return pte2page(*ptep);
    }
    return NULL;
}

//lab5 function3 2413523
// 按页复制父进程 [start, end) 的地址空间到子进程
// share=true：可写页采用 COW，父子共享同一物理页并都置为只读；
// share=false：为子进程复制独立的物理页。
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    // 区间必须按页对齐，且位于用户地址空间内
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do {
        // 只查找父进程已有的页表项，不为其分配页表
        pte_t *ptep = get_pte(from, start, 0);
        if (ptep != NULL && (*ptep & PTE_V)) {
            struct Page *page = pte2page(*ptep);
            // 只继承原页的权限位；PTE_V 由 page_insert 负责补上
            uint32_t perm = *ptep & (PTE_R | PTE_W | PTE_X | PTE_U |
                                     PTE_G | PTE_A | PTE_D);

            if (share) {
                // COW：父子共享同一个物理页。父页若当前可写，先把父 PTE
                // 改成只读并刷新父进程 TLB；子进程同样以只读权限映射。
                // 已只读的页（例如上一次 fork 留下的 COW 页）直接共享。
                uint32_t shared_perm = perm;
                if (perm & PTE_W) {
                    shared_perm = perm & ~PTE_W;
                    *ptep = pte_create(page2ppn(page), shared_perm);
                    tlb_invalidate(from, start);
                }
                // page_insert 会为共享页增加一次引用计数
                if (page_insert(to, page, start, shared_perm) != 0) {
                    return -E_NO_MEM;
                }
            } else {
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
        }
        start += PGSIZE;
    } while (start != 0 && start < end);

    return 0;
}


//lab4 请补充你在lab4中的代码
//LAB4 function1 YOUR CODE
// 删除映射的3个辅助函数 -lzs
// page_remove_pte - free an Page sturct which is related linear address la
//                - and clean(invalidate) pte which is related linear address la
// note: PT is changed, so the TLB need to be invalidate
static void
page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    /* 无有效映射时，不修改引用计数。 */
    if (!(*ptep & PTE_V)) {
        return;
    }

    struct Page *page = pte2page(*ptep);

    /* 先撤销映射、刷新 TLB，再允许物理页被重新使用。 */
    *ptep = 0;
    tlb_invalidate(pgdir, la);

    if (page_ref_dec(page) == 0) {
        free_page(page);
    }
}

// get_pte第三个参数为0表示只查找 -lzs
void
page_remove(pde_t *pgdir, uintptr_t la)
{
    pte_t *ptep = get_pte(pgdir, la, 0);

    if (ptep != NULL) {
        page_remove_pte(pgdir, la, ptep);
    }
}

// 实现page_insert -lzs
int
page_insert(pde_t *pgdir, struct Page *page,
            uintptr_t la, uint32_t perm)
{
    pte_t *ptep = get_pte(pgdir, la, 1);
    if (ptep == NULL) {
        return -E_NO_MEM;
    }

    page_ref_inc(page);

    if (*ptep & PTE_V) {
        struct Page *old_page = pte2page(*ptep);

        if (old_page == page) {
            /* 同页同地址重复映射，抵消刚才增加的引用。 */
            page_ref_dec(page);
        } else {
            page_remove_pte(pgdir, la, ptep);
        }
    }

    *ptep = pte_create(page2ppn(page), perm | PTE_V);
    tlb_invalidate(pgdir, la);

    return 0;
}

void unmap_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        pte_t *ptep = get_pte(pgdir, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep != 0)
        {
            page_remove_pte(pgdir, start, ptep);
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
}

void exit_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    uintptr_t d1start, d0start;
    int free_pt, free_pd0;
    pde_t *pd0, *pt, pde1, pde0;
    d1start = ROUNDDOWN(start, PDSIZE);
    d0start = ROUNDDOWN(start, PTSIZE);
    do
    {
        // level 1 page directory entry
        pde1 = pgdir[PDX1(d1start)];
        // if there is a valid entry, get into level 0
        // and try to free all page tables pointed to by
        // all valid entries in level 0 page directory,
        // then try to free this level 0 page directory
        // and update level 1 entry
        if (pde1 & PTE_V)
        {
            pd0 = page2kva(pde2page(pde1));
            // try to free all page tables
            do
            {
                pde0 = pd0[PDX0(d0start)];
                if (pde0 & PTE_V)
                {
                    pt = page2kva(pde2page(pde0));
                    // try to free page table
                    free_pt = 1;
                    for (int i = 0; i < NPTEENTRY; i++)
                        if (pt[i] & PTE_V)
                        {
                            free_pt = 0;
                            break;
                        }
                    // free it only when all entry are already invalid
                    if (free_pt)
                    {
                        struct Page *page = pde2page(pde0);
                        pd0[PDX0(d0start)] = 0;
                        flush_tlb();
                        set_page_ref(page, 0);
                        free_page(page);
                    }
                }
                d0start += PTSIZE;
            } while (d0start != 0 && d0start < d1start + PDSIZE && d0start < end);
            // free level 0 page directory only when all pde0s in it are already invalid
            free_pd0 = 1;
            for (int i = 0; i < NPDEENTRY; i++)
            {
                if (pd0[i] & PTE_V)
                {
                    free_pd0 = 0;
                    break;
                }
            }
            if (free_pd0)
            {
                struct Page *page = pde2page(pde1);
                pgdir[PDX1(d1start)] = 0;
                flush_tlb();
                set_page_ref(page, 0);
                free_page(page);
            }
        }
        d1start += PDSIZE;
        d0start = d1start;
    } while (d1start != 0 && d1start < end);
}

// invalidate a TLB entry, but only if the page tables being
// edited are the ones currently in use by the processor.
void tlb_invalidate(pde_t *pgdir, uintptr_t la)
{
    // flush_tlb();
    // The flush_tlb flush the entire TLB, is there any better way?
    // 完善 TLB 刷新的编译器约束 -lzs
    asm volatile("sfence.vma %0, zero"
             :
             : "r"(la)
             : "memory");
}

// pgdir_alloc_page - call alloc_page & page_insert functions to
//                  - allocate a page size memory & setup an addr map
//                  - pa<->la with linear address la and the PDT pgdir
struct Page *pgdir_alloc_page(pde_t *pgdir, uintptr_t la, uint32_t perm)
{
    struct Page *page = alloc_page();
    if (page != NULL)
    {
        if (page_insert(pgdir, page, la, perm) != 0)
        {
            free_page(page);
            return NULL;
        }
        // swap_map_swappable(check_mm_struct, la, page, 0);
        page->pra_vaddr = la;
        assert(page_ref(page) == 1);
        // cprintf("get No. %d  page: pra_vaddr %x, pra_link.prev %x,
        // pra_link_next %x in pgdir_alloc_page\n", (page-pages),
        // page->pra_vaddr,page->pra_page_link.prev,
        // page->pra_page_link.next);
    }

    return page;
}

static void check_alloc_page(void) {
    pmm_manager->check();
    cprintf("check_alloc_page() succeeded!\n");
}

static void check_pgdir(void)
{
    // assert(npage <= KMEMSIZE / PGSIZE);
    // The memory starts at 2GB in RISC-V
    // so npage is always larger than KMEMSIZE / PGSIZE
    size_t nr_free_store;

    nr_free_store = nr_free_pages();

    assert(npage <= KERNTOP / PGSIZE);
    assert(boot_pgdir_va != NULL && (uint32_t)PGOFF(boot_pgdir_va) == 0);
    assert(get_page(boot_pgdir_va, 0x0, NULL) == NULL);

    struct Page *p1, *p2;
    p1 = alloc_page();
    assert(page_insert(boot_pgdir_va, p1, 0x0, 0) == 0);

    pte_t *ptep;
    assert((ptep = get_pte(boot_pgdir_va, 0x0, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert(page_ref(p1) == 1);

    ptep = (pte_t *)KADDR(PDE_ADDR(boot_pgdir_va[0]));
    ptep = (pte_t *)KADDR(PDE_ADDR(ptep[0])) + 1;
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == ptep);

    p2 = alloc_page();
    assert(page_insert(boot_pgdir_va, p2, PGSIZE, PTE_U | PTE_W) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    // 修改断言 -lzs
    assert(*ptep & PTE_U);
    assert(*ptep & PTE_W);
    assert(boot_pgdir_va[0] & PTE_V);
    assert((boot_pgdir_va[0] &
        (PTE_R | PTE_W | PTE_X | PTE_U | PTE_A | PTE_D)) == 0);
    assert(page_ref(p2) == 1);

    assert(page_insert(boot_pgdir_va, p1, PGSIZE, 0) == 0);
    assert(page_ref(p1) == 2);
    assert(page_ref(p2) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert((*ptep & PTE_U) == 0);

    page_remove(boot_pgdir_va, 0x0);
    assert(page_ref(p1) == 1);
    assert(page_ref(p2) == 0);

    page_remove(boot_pgdir_va, PGSIZE);
    assert(page_ref(p1) == 0);
    assert(page_ref(p2) == 0);

    assert(page_ref(pde2page(boot_pgdir_va[0])) == 1);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_pgdir() succeeded!\n");
}

static void check_boot_pgdir(void)
{
    size_t nr_free_store;
    pte_t *ptep;
    int i;

    nr_free_store = nr_free_pages();

    for (i = ROUNDDOWN(KERNBASE, PGSIZE); i < npage * PGSIZE; i += PGSIZE)
    {
        assert((ptep = get_pte(boot_pgdir_va, (uintptr_t)KADDR(i), 0)) != NULL);
        assert(PTE_ADDR(*ptep) == i);
    }

    assert(boot_pgdir_va[0] == 0);

    struct Page *p;
    p = alloc_page();
    assert(page_insert(boot_pgdir_va, p, 0x100, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 1);
    assert(page_insert(boot_pgdir_va, p, 0x100 + PGSIZE, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 2);

    const char *str = "ucore: Hello world!!";
    strcpy((void *)0x100, str);
    assert(strcmp((void *)0x100, (void *)(0x100 + PGSIZE)) == 0);

    *(char *)(page2kva(p) + 0x100) = '\0';
    assert(strlen((const char *)0x100) == 0);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(p);
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_boot_pgdir() succeeded!\n");
}

// perm2str - use string 'u,r,w,-' to present the permission
static const char *perm2str(int perm)
{
    static char str[4];
    str[0] = (perm & PTE_U) ? 'u' : '-';
    str[1] = 'r';
    str[2] = (perm & PTE_W) ? 'w' : '-';
    str[3] = '\0';
    return str;
}

// get_pgtable_items - In [left, right] range of PDT or PT, find a continuous
// linear addr space
//                  - (left_store*X_SIZE~right_store*X_SIZE) for PDT or PT
//                  - X_SIZE=PTSIZE=4M, if PDT; X_SIZE=PGSIZE=4K, if PT
// paramemters:
//  left:        no use ???
//  right:       the high side of table's range
//  start:       the low side of table's range
//  table:       the beginning addr of table
//  left_store:  the pointer of the high side of table's next range
//  right_store: the pointer of the low side of table's next range
//  return value: 0 - not a invalid item range, perm - a valid item range with
//  perm permission
static int get_pgtable_items(size_t left, size_t right, size_t start,
                             uintptr_t *table, size_t *left_store,
                             size_t *right_store)
{
    if (start >= right)
    {
        return 0;
    }
    while (start < right && !(table[start] & PTE_V))
    {
        start++;
    }
    if (start < right)
    {
        if (left_store != NULL)
        {
            *left_store = start;
        }
        int perm = (table[start++] & PTE_USER);
        while (start < right && (table[start] & PTE_USER) == perm)
        {
            start++;
        }
        if (right_store != NULL)
        {
            *right_store = start;
        }
        return perm;
    }
    return 0;
}

// lab5 function1: 打印当前进程已映射的用户页 -lzs
void
print_pgdir(void)
{
    if (current == NULL || current->mm == NULL) {
        return;
    }

    struct mm_struct *mm = current->mm;
    list_entry_t *head = &mm->mmap_list;
    const pte_t user_mapping = PTE_V | PTE_U;

    cprintf("User page mappings for pid %d (VA -> PA):\n", current->pid);

    // VMA 告诉我们用户地址区间，实际是否映射要查页表
    for (list_entry_t *le = list_next(head); le != head; le = list_next(le)) {
        struct vma_struct *vma = le2vma(le, list_link);

        for (uintptr_t va = vma->vm_start; va < vma->vm_end; va += PGSIZE) {
            // create 为 0，只查现有页表。跳过无效页和用户态不可访问的页
            const pte_t *pte = get_pte(mm->pgdir, va, 0);
            if (pte == NULL || (*pte & user_mapping) != user_mapping) {
                continue;
            }

            // 权限从实际页表项读取。PTE_ADDR 提取物理页的起始地址
            cprintf("  0x%lx -> 0x%lx  %c%c%c\n",
                    (unsigned long)va, (unsigned long)PTE_ADDR(*pte),
                    (*pte & PTE_R) ? 'r' : '-',
                    (*pte & PTE_W) ? 'w' : '-',
                    (*pte & PTE_X) ? 'x' : '-');
        }
    }
}
