#include <error.h>
#include <riscv.h>
#include <stdio.h>
#include <ulib.h>

extern const uint8_t _start[];

static volatile uint8_t data_page[RISCV_PGSIZE]
    __attribute__((aligned(RISCV_PGSIZE)));
static volatile int wait_status __attribute__((aligned(RISCV_PGSIZE)));

static uint8_t
pattern(size_t offset) {
    return (uint8_t)(offset * 17 + 3);
}

static void
check_child_store(void) {
    const int child_status = 0x1234;
    for (size_t i = 0; i < sizeof(data_page); i++) {
        data_page[i] = pattern(i);
    }

    int pid = fork();
    if (pid == 0) {
        assert(data_page[0] == pattern(0));
        data_page[0] = 0xA5;
        for (size_t i = 1; i < sizeof(data_page); i++) {
            assert(data_page[i] == pattern(i));
        }
        data_page[sizeof(data_page) - 1] = 0x5A;
        assert(data_page[0] == 0xA5 && data_page[sizeof(data_page) - 1] == 0x5A);
        exit(child_status);
    }
    assert(pid > 0);

    int status;
    assert(waitpid(pid, &status) == 0 && status == child_status);
    for (size_t i = 0; i < sizeof(data_page); i++) {
        assert(data_page[i] == pattern(i));
    }

    // The parent can write its original page after the child has exited.
    data_page[0] = 0x3C;
    assert(data_page[0] == 0x3C);
}

static void
check_parent_store_and_wait(void) {
    const uint8_t original_byte = 0x69;
    const int original_status = 0x5678;
    data_page[0] = original_byte;
    wait_status = original_status;

    // Keep another address space sharing both pages through the parent's writes.
    int keeper = fork();
    if (keeper == 0) {
        for (;;) {
            assert(data_page[0] == original_byte);
            assert(wait_status == original_status);
            yield();
        }
    }
    assert(keeper > 0);

    data_page[0] = 0x96;
    assert(data_page[0] == 0x96);

    // _start is in the read-only ELF text segment. Force an actual user store.
    const volatile uint8_t *text = _start;
    uintptr_t text_addr = (uintptr_t)text;
    int pid = fork();
    if (pid == 0) {
        asm volatile("sb zero, 0(%0)" :: "r"(text_addr) : "memory");
        panic("write to read-only text succeeded");
    }
    assert(pid > 0);

    uint8_t original_text = *text;
    assert(waitpid(pid, (int *)text_addr) == -E_INVAL);
    assert(*text == original_text);
    assert(wait_status == original_status);

    // The same child is reapable, and the kernel must resolve COW to write the status.
    assert(waitpid(pid, (int *)&wait_status) == 0 && wait_status == -E_KILLED);

    assert(kill(keeper) == 0);
    int status;
    assert(waitpid(keeper, &status) == 0 && status == -E_KILLED);
    assert(wait() == -E_BAD_PROC);
}

int
main(void) {
    check_child_store();
    check_parent_store_and_wait();
    cprintf("cowtest pass.\n");
    return 0;
}
