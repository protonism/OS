#include <assert.h>
#include <error.h>
#include <kmalloc.h>
#include <pmm.h>
#include <riscv.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>

static struct mm_struct *
create_test_mm(void)
{
    struct mm_struct *mm = mm_create();
    assert(mm != NULL);
    struct Page *root = alloc_page();
    assert(root != NULL);
    mm->pgdir = page2kva(root);
    memcpy(mm->pgdir, boot_pgdir_va, PGSIZE);
    return mm;
}

static void
destroy_test_mm(struct mm_struct *mm)
{
    exit_mmap(mm);
    free_page(kva2page(mm->pgdir));
    mm_destroy(mm);
}

static struct Page *
check_mapping(struct mm_struct *mm, uintptr_t addr, bool writable)
{
    pte_t *pte;
    struct Page *page = get_page(mm->pgdir, addr, &pte);
    assert(page != NULL);
    assert((*pte & (PTE_U | PTE_R)) == (PTE_U | PTE_R));
    assert(((*pte & PTE_W) != 0) == writable);
    return page;
}

static void
check_cow_oom(struct mm_struct *mm, uintptr_t addr, struct Page *original)
{
    list_entry_t held_pages;
    list_init(&held_pages);
    struct mm_struct *target = create_test_mm();
    size_t free_before = nr_free_pages();
    pte_t *pte = get_pte(mm->pgdir, addr, 0);
    pte_t before = *pte;
    int refs_before = page_ref(original);

    // Allocated frames are off the PMM free list, so their list links can track this reservation.
    struct Page *page;
    while ((page = alloc_page()) != NULL) {
        list_add(&held_pages, &page->page_link);
    }
    assert(nr_free_pages() == 0);
    assert(do_pgfault(mm, CAUSE_STORE_PAGE_FAULT, addr) == -E_NO_MEM);
    assert(*pte == before && page_ref(original) == refs_before);

    // One free page lets the first page-table allocation succeed and the second fail.
    assert(!list_empty(&held_pages));
    list_entry_t *entry = list_next(&held_pages);
    list_del(entry);
    free_page(le2page(entry, page_link));
    assert(copy_range(target->pgdir, mm->pgdir, addr, addr + PGSIZE, 1) == -E_NO_MEM);
    assert(nr_free_pages() == 1 && get_pte(target->pgdir, addr, 0) == NULL);
    assert(*pte == before && page_ref(original) == refs_before);

    while (!list_empty(&held_pages)) {
        entry = list_next(&held_pages);
        list_del(entry);
        free_page(le2page(entry, page_link));
    }
    assert(nr_free_pages() == free_before);
    destroy_test_mm(target);
}

static void
check_cross_page_copyout(struct mm_struct *mm, uintptr_t boundary,
                         struct Page *left, struct Page *right)
{
    const unsigned char bytes[] = {0x12, 0x34, 0x56, 0x78};
    const unsigned char *left_before = page2kva(left);
    const unsigned char *right_before = page2kva(right);
    size_t free_before = nr_free_pages();

    // copy_to_user writes through the currently active user mappings.
    bool intr_flag;
    local_intr_save(intr_flag);
    lsatp(PADDR(mm->pgdir));
    flush_tlb();
    bool copied = copy_to_user(mm, (void *)(boundary - 2), bytes, sizeof(bytes));
    lsatp(boot_pgdir_pa);
    flush_tlb();
    local_intr_restore(intr_flag);

    assert(copied && nr_free_pages() == free_before - 2);
    struct Page *left_copy = check_mapping(mm, boundary - 1, 1);
    struct Page *right_copy = check_mapping(mm, boundary, 1);
    assert(left_copy != left && right_copy != right && left_copy != right_copy);
    assert(page_ref(left_copy) == 1 && page_ref(right_copy) == 1);
    const unsigned char *left_after = page2kva(left_copy);
    const unsigned char *right_after = page2kva(right_copy);
    assert(memcmp(left_after, left_before, PGSIZE - 2) == 0);
    assert(memcmp(left_after + PGSIZE - 2, bytes, 2) == 0);
    assert(memcmp(right_after, bytes + 2, 2) == 0);
    assert(memcmp(right_after + 2, right_before + 2, PGSIZE - 2) == 0);
    assert(left_before[PGSIZE - 2] == 0x31 && left_before[PGSIZE - 1] == 0x31);
    assert(right_before[0] == 0x62 && right_before[1] == 0x62);
}

void
check_cow(void)
{
    const uintptr_t left = USERBASE;
    const uintptr_t right = left + PGSIZE;
    const uintptr_t hole = right + PGSIZE;
    const uintptr_t readonly = hole + PGSIZE;
    const uint32_t user_read = PTE_U | PTE_R;
    size_t free_before = nr_free_pages() * PGSIZE + kmalloc_free_bytes();
    struct mm_struct *parent = create_test_mm();
    struct mm_struct *child = create_test_mm();
    struct mm_struct *grandchild = create_test_mm();

    assert(mm_map(parent, left, 3 * PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    assert(mm_map(parent, readonly, PGSIZE, VM_READ, NULL) == 0);
    struct Page *left_original = pgdir_alloc_page(parent->pgdir, left, user_read | PTE_W);
    struct Page *right_original = pgdir_alloc_page(parent->pgdir, right, user_read | PTE_W);
    struct Page *readonly_original = pgdir_alloc_page(parent->pgdir, readonly, user_read);
    assert(left_original != NULL && right_original != NULL && readonly_original != NULL);
    memset(page2kva(left_original), 0x31, PGSIZE);
    memset(page2kva(right_original), 0x62, PGSIZE);
    memset(page2kva(readonly_original), 0x93, PGSIZE);
    assert(check_mapping(parent, left, 1) == left_original && page_ref(left_original) == 1);

    assert(dup_mmap(child, parent) == 0);
    assert(dup_mmap(grandchild, child) == 0);
    assert(check_mapping(parent, left, 0) == left_original);
    assert(check_mapping(child, left, 0) == left_original);
    assert(check_mapping(grandchild, left, 0) == left_original);
    assert(check_mapping(parent, right, 0) == right_original);
    assert(check_mapping(child, right, 0) == right_original);
    assert(check_mapping(grandchild, right, 0) == right_original);
    assert(page_ref(left_original) == 3 && page_ref(right_original) == 3);

    assert(do_pgfault(child, CAUSE_LOAD_PAGE_FAULT, left) == -E_INVAL);
    assert(do_pgfault(child, CAUSE_FETCH_PAGE_FAULT, left) == -E_INVAL);
    assert(do_pgfault(child, CAUSE_STORE_PAGE_FAULT, hole) == -E_INVAL);
    assert(do_pgfault(child, CAUSE_STORE_PAGE_FAULT, readonly) == -E_INVAL);
    assert(get_page(child->pgdir, hole, NULL) == NULL);
    check_mapping(child, readonly, 0);
    check_cow_oom(child, left, left_original);

    size_t free_pages_before = nr_free_pages();
    assert(do_pgfault(child, CAUSE_STORE_PAGE_FAULT, left + PGSIZE - 1) == 0);
    struct Page *private = check_mapping(child, left, 1);
    assert(private != left_original && page_ref(private) == 1);
    assert(page_ref(left_original) == 2 && nr_free_pages() == free_pages_before - 1);
    unsigned char *private_bytes = page2kva(private);
    const unsigned char *original_bytes = page2kva(left_original);
    assert(memcmp(private_bytes, original_bytes, PGSIZE) == 0);
    private_bytes[PGSIZE - 1] = 0xA5;
    assert(original_bytes[PGSIZE - 1] == 0x31);
    assert(do_pgfault(child, CAUSE_STORE_PAGE_FAULT, left) == -E_INVAL);

    check_cross_page_copyout(parent, right, left_original, right_original);
    assert(private_bytes[PGSIZE - 1] == 0xA5);
    assert(page_ref(left_original) == 1 && page_ref(right_original) == 2);
    destroy_test_mm(child);
    assert(page_ref(private) == 0 && page_ref(right_original) == 1);

    free_pages_before = nr_free_pages();
    assert(check_mapping(grandchild, right, 0) == right_original);
    assert(do_pgfault(grandchild, CAUSE_STORE_PAGE_FAULT, right) == 0);
    assert(check_mapping(grandchild, right, 1) == right_original);
    assert(nr_free_pages() == free_pages_before && page_ref(right_original) == 1);

    destroy_test_mm(grandchild);
    assert(page_ref(left_original) == 0 && page_ref(right_original) == 0);
    destroy_test_mm(parent);
    assert(nr_free_pages() * PGSIZE + kmalloc_free_bytes() == free_before);
    cprintf("[Test COW page state] PASS\n");
}
