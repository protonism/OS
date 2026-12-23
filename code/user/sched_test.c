#include <ulib.h>
#include <stdio.h>
#include <unistd.h>
#define N 5

int main(void)
{
    int pids[N];

    #if TEST_WINDOW_MODE
        uint32_t workload[N] = {
            1000, 1000, 1000, 1000, 1000
        };
    #else
        uint32_t workload[N] = {
            100, 50, 10, 20, 30
        };
    #endif

    for (int i = 0; i < N; i++) {

        pids[i] = fork();

        assert(pids[i] >= 0);

        if (pids[i] == 0) {

            #if TEST_WINDOW_MODE
                lab6_setpriority(i + 1);
            #else
                lab6_setpriority(1);
            #endif

            assert(lab6_set_expt(workload[i]) == 0);

            // 等待其他进程准备完成
            assert(sched_barrier(i, workload[i]) == 0);

            // 持续计算，由内核控制实际运行时间
            volatile unsigned int value = 0;

            while (1) {
                value++;
            }
        }
    }

    // 父进程等待所有子进程结束
    for (int i = 0; i < N; i++) {
        int status;

        assert(waitpid(pids[i], &status) == 0);
        assert(status == 0);
    }

    cprintf("sched_test pass!\n");

    return 0;
}