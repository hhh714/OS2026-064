#include <ulib.h>
#include <stdio.h>

#define JOBS 5
#define WINDOW 400

int main(void)
{
    int pids[JOBS];
    // 先以同一较高优先级创建；每个孩子降到自己的权重后让出，完成共同准备。
    lab6_setpriority(JOBS + 1);
    unsigned release = gettime_msec() / 10 + 30;
    for (int i = 0; i < JOBS; i++) {
        pids[i] = fork();
        assert(pids[i] >= 0);
        if (pids[i] == 0) {
            lab6_setpriority(i + 1);
            while (gettime_msec() / 10 < release) yield();
            struct sched_stat begin, now;
            assert(sched_getstat(&begin) == 0);
            now = begin;
            while (now.wall_ticks < release + WINDOW) {
                for (volatile int work = 0; work < 300; work++) { }
                assert(sched_getstat(&now) == 0);
            }
            exit((int)(now.cpu_ticks - begin.cpu_ticks));
        }
    }
    for (int i = 0; i < JOBS; i++) {
        int cpu = -1;
        assert(waitpid(pids[i], &cpu) == 0 && cpu >= 0);
        cprintf("SHARE weight=%d cpu_ticks=%d\n", i + 1, cpu);
    }
    cprintf("fairshare pass.\n");
    return 0;
}
