#ifndef __USER_LIBS_SYSCALL_H__
#define __USER_LIBS_SYSCALL_H__

int sys_exit(int64_t error_code);
int sys_fork(void);
int sys_wait(int64_t pid, int *store);
int sys_yield(void);
int sys_kill(int64_t pid);
int sys_getpid(void);
int sys_putc(int64_t c);
int sys_pgdir(void);
int sys_gettime(void);
void sys_lab6_set_priority(uint64_t priority);
int sys_lab6_set_expt(uint64_t expected_runtime); // lab6 新增
int sys_sched_barrier(uint32_t id, uint32_t workload);
#endif /* !__USER_LIBS_SYSCALL_H__ */
