#if SCHED_SELFTEST
#include <assert.h>
#include <default_sched.h>
#include <proc.h>
#include <stdio.h>
#include <string.h>

static struct proc_struct tasks[3];
static struct run_queue rq;

static void reset_tasks(struct sched_class *sc)
{
    memset(&rq, 0, sizeof(rq));
    sc->init(&rq);
    assert(sc->pick_next(&rq) == NULL && rq.proc_num == 0);
    memset(tasks, 0, sizeof(tasks));
    for (int i = 0; i < 3; i++) {
        tasks[i].pid = i + 1;
        tasks[i].lab6_priority = 1;
        list_init(&tasks[i].run_link);
        skew_heap_init(&tasks[i].lab6_run_pool);
    }
}

static struct proc_struct *take(struct sched_class *sc)
{
    struct proc_struct *p = sc->pick_next(&rq);
    assert(p != NULL && p->rq == &rq);
    sc->dequeue(&rq, p);
    assert(p->rq == NULL && list_empty(&p->run_link));
    assert(!p->lab6_run_pool.parent && !p->lab6_run_pool.left && !p->lab6_run_pool.right);
    return p;
}

static void check_nonpreemptive(struct sched_class *sc, const int *order)
{
    reset_tasks(sc);
    tasks[0].sched_expected_ticks = 9;
    tasks[1].sched_expected_ticks = tasks[2].sched_expected_ticks = 2;
    for (int i = 0; i < 3; i++)
        sc->enqueue(&rq, &tasks[i]);
    for (int i = 0; i < 3; i++) {
        struct proc_struct *p = take(sc);
        assert(p == &tasks[order[i]]);
        for (int t = 0; t < 2 * MAX_TIME_SLICE; t++)
            sc->proc_tick(&rq, p);
        assert(!p->need_resched);
    }
    assert(sc->pick_next(&rq) == NULL && rq.proc_num == 0);
}

static void check_priority_rr(void)
{
    struct sched_class *sc = &priority_sched_class;
    reset_tasks(sc);
    tasks[0].lab6_priority = 0;
    tasks[1].lab6_priority = tasks[2].lab6_priority = 0xffffffffU;
    for (int i = 0; i < 3; i++)
        sc->enqueue(&rq, &tasks[i]);
    for (int i = 0; i < 8; i++) {
        struct proc_struct *p = take(sc);
        assert(p == &tasks[1 + i % 2]);
        p->need_resched = 0;
        for (int t = 0; t < MAX_TIME_SLICE; t++) {
            assert(!p->need_resched);
            sc->proc_tick(&rq, p);
        }
        assert(p->need_resched);
        sc->enqueue(&rq, p);
    }
    sc->dequeue(&rq, &tasks[1]);
    sc->dequeue(&rq, &tasks[2]);
    assert(take(sc) == &tasks[0]);
    assert(sc->pick_next(&rq) == NULL && rq.proc_num == 0);
}

static void check_cfs_yield(void)
{
    struct sched_class *sc = &cfs_sched_class;
    reset_tasks(sc);
    for (int i = 0; i < 3; i++)
        sc->enqueue(&rq, &tasks[i]);
    // 两个时钟中断之间连续 yield；同一虚拟时间按排队先后轮流运行。
    for (int i = 0; i < 9; i++) {
        struct proc_struct *p = take(sc);
        assert(p == &tasks[i % 3]);
        assert(p->cfs_vruntime == 0 && rq.cfs_min_vruntime == 0);
        sc->enqueue(&rq, p);
    }
    for (int i = 0; i < 3; i++)
        assert(take(sc) == &tasks[i]);
}

static void check_cfs_shares(void)
{
    struct sched_class *sc = &cfs_sched_class;
    reset_tasks(sc);
    tasks[0].lab6_priority = 0;   // 权重下限为 1
    tasks[1].lab6_priority = 2;
    tasks[2].lab6_priority = 3;
    for (int i = 0; i < 3; i++)
        sc->enqueue(&rq, &tasks[i]);

    uint64_t floor = 0;
    int ticks = 0, counts[3] = {0};
    while (ticks < 6000) {
        assert(rq.cfs_total_weight == 6);
        struct proc_struct *p = take(sc);
        unsigned int w = p->pid;
        assert(rq.cfs_total_weight == 6 - w);
        assert(p->cfs_vruntime == rq.cfs_min_vruntime);
        assert(p->time_slice >= 1 && p->time_slice <= MAX_TIME_SLICE);
        uint64_t before = p->cfs_vruntime;
        int slice = p->time_slice;
        p->need_resched = 0;
        for (int t = 0; t < slice; t++) {
            assert(!p->need_resched);
            sc->proc_tick(&rq, p);
            counts[p->pid - 1]++;
            ticks++;
            assert(rq.cfs_min_vruntime >= floor && rq.cfs_min_vruntime <= p->cfs_vruntime);
            floor = rq.cfs_min_vruntime;
        }
        assert(p->need_resched && p->cfs_vruntime > before);
        sc->enqueue(&rq, p);
    }
    for (int i = 0; i < 3; i++) {
        int error = counts[i] - ticks * (i + 1) / 6;
        assert(error >= -MAX_TIME_SLICE && error <= MAX_TIME_SLICE);
        sc->dequeue(&rq, &tasks[i]);
    }
    assert(sc->pick_next(&rq) == NULL && rq.cfs_total_weight == 0 && rq.proc_num == 0);
}

static void check_cfs_placement(void)
{
    struct sched_class *sc = &cfs_sched_class;
    struct proc_struct *sleeper = &tasks[0], *runner = &tasks[1];
    reset_tasks(sc);
    sc->enqueue(&rq, sleeper);
    sc->enqueue(&rq, runner);
    assert(take(sc) == sleeper && sleeper->cfs_vruntime == 0);
    assert(take(sc) == runner);
    sc->proc_tick(&rq, runner);
    uint64_t baseline = runner->cfs_vruntime;
    assert(baseline > 0 && rq.cfs_min_vruntime == baseline);
    sc->enqueue(&rq, sleeper);
    assert(sleeper->cfs_vruntime == baseline);
    tasks[2].lab6_priority = 0xffffffffU;
    sc->enqueue(&rq, &tasks[2]);
    assert(tasks[2].cfs_vruntime == baseline && rq.cfs_total_weight == (1ULL << 32));
    sc->dequeue(&rq, sleeper);
    sc->enqueue(&rq, runner);
    assert(take(sc) == &tasks[2]);
    sc->proc_tick(&rq, &tasks[2]);
    assert(tasks[2].cfs_vruntime == baseline + 1);
    assert(rq.cfs_min_vruntime == baseline);
    sc->enqueue(&rq, &tasks[2]);
    assert(take(sc) == runner);
    assert(runner->time_slice == 1);
    sc->proc_tick(&rq, runner);
    assert(take(sc) == &tasks[2]);
    assert(rq.cfs_min_vruntime == baseline + 1 && rq.cfs_total_weight == 0);
}

void test_sched_challenge(void)
{
    const int fifo_order[] = {0, 1, 2}, sjf_order[] = {1, 2, 0};
    check_nonpreemptive(&fifo_sched_class, fifo_order);
    check_nonpreemptive(&sjf_sched_class, sjf_order);
    check_priority_rr();
    check_cfs_yield();
    check_cfs_shares();
    check_cfs_placement();
    cprintf("[Sched selftest] FIFO, SJF, priority and CFS: PASS\n");
}
#endif
