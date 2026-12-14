#include <ulib.h>
#include <stdio.h>

#define JOBS 5
#define MASK 1023U

static void snapshot(struct sched_stat *s)
{
    assert(sched_getstat(s) == 0);
}

static void batch(const char *name, const unsigned int burst[JOBS], int cooperative)
{
    int pids[JOBS];
    unsigned int release = gettime_msec() / 10 + 20;
    for (int i = 0; i < JOBS; i++) {
        pids[i] = fork();
        assert(pids[i] >= 0);
        if (pids[i] == 0) {
            // SJF 必须有任务长度的估计；测试使用已知长度，不假装能预知任意程序。
            assert(sched_hint(burst[i]) == 0);
            while (gettime_msec() / 10 < release) yield();
            struct sched_stat start, now;
            snapshot(&start);
            now = start;
            uint64_t last_tick = start.cpu_ticks;
            while (now.cpu_ticks - start.cpu_ticks < burst[i]) {
                for (volatile int work = 0; work < 200; work++) { }
                if (cooperative && now.cpu_ticks != last_tick) {
                    last_tick = now.cpu_ticks;
                    yield();
                }
                snapshot(&now);
            }
            unsigned response = start.wall_ticks - release;
            unsigned turnaround = now.wall_ticks - release;
            unsigned dispatches = now.dispatches - start.dispatches + 1;
            assert(now.cpu_ticks - start.cpu_ticks == burst[i]);
            assert(response <= MASK && turnaround <= MASK && dispatches <= MASK);
            // 用退出码带回结果，统一由父进程打印，避免多个子进程的字符交错。
            exit(response | (turnaround << 10) | (dispatches << 20));
        }
    }
    for (int i = 0; i < JOBS; i++) {
        int result = 0;
        assert(waitpid(pids[i], &result) == 0 && result >= 0);
        unsigned response = (unsigned)result & MASK;
        unsigned turnaround = ((unsigned)result >> 10) & MASK;
        unsigned dispatches = ((unsigned)result >> 20) & MASK;
        assert(turnaround >= burst[i] + response);
        cprintf("BENCH %s job=%d response=%u wait=%u turnaround=%u cpu=%u dispatch=%u\n",
                name, i, response * 10, (turnaround - burst[i]) * 10,
                turnaround * 10, burst[i] * 10, dispatches);
    }
}

int main(void)
{
    const unsigned int mixed[JOBS] = {24, 4, 12, 2, 8};
    const unsigned int equal[JOBS] = {10, 10, 10, 10, 10};
    assert(sched_hint(0) < 0);
    assert(sched_getstat(NULL) < 0);
    batch("mixed", mixed, 0);
    batch("equal", equal, 0);
    batch("yielding", mixed, 1);
    cprintf("schedbench pass.\n");
    return 0;
}
