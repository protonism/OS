#include <defs.h>
#include <syscall.h>
#include <stdio.h>
#include <ulib.h>

void
exit(int error_code) {
    sys_exit(error_code);
    cprintf("BUG: exit failed.\n");
    while (1);
}

int
fork(void) {
    return sys_fork();
}

int
wait(void) {
    return sys_wait(0, NULL);
}

int
waitpid(int pid, int *store) {
    return sys_wait(pid, store);
}

void
yield(void) {
    sys_yield();
}

int
kill(int pid) {
    return sys_kill(pid);
}

int
getpid(void) {
    return sys_getpid();
}

//print_pgdir - print the PDT&PT
void
print_pgdir(void) {
    sys_pgdir();
}

unsigned int
gettime_msec(void) {
    return (unsigned int)sys_gettime();
}

void
lab6_setpriority(uint32_t priority) {
    sys_lab6_set_priority(priority);
}

// 2413073 thc
int
lab6_set_expt(uint32_t expected_runtime)
{
    return sys_lab6_set_expt(expected_runtime);
}

int sched_barrier(uint32_t id, uint32_t workload)
{
    return sys_sched_barrier(id, workload);
}