#if SCHED_SELFTEST
#include <default_sched.h>
#include <proc.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>

// 不修改评分器：额外验证边界和长期份额，直接调用真正的调度类。
static struct proc_struct tasks[5];
static struct run_queue test_rq;

static void prepare(struct sched_class *sc)
{
    memset(&test_rq, 0, sizeof(test_rq));
    sc->init(&test_rq);
    assert(sc->pick_next(&test_rq) == NULL);
    memset(tasks, 0, sizeof(tasks));
    for (int i = 0; i < 5; i++) {
        tasks[i].pid = i + 1;
        tasks[i].lab6_priority = i + 1;
        list_init(&tasks[i].run_link);
        skew_heap_init(&tasks[i].lab6_run_pool);
    }
}

static void check_rr(void)
{
    struct sched_class *sc = &default_sched_class;
    prepare(sc);
    tasks[0].time_slice = -1;
    tasks[1].time_slice = MAX_TIME_SLICE + 1;
    tasks[2].time_slice = 2;
    for (int i = 0; i < 3; i++) sc->enqueue(&test_rq, &tasks[i]);
    assert(tasks[0].time_slice == MAX_TIME_SLICE);
    assert(tasks[1].time_slice == MAX_TIME_SLICE);
    assert(tasks[2].time_slice == 2);
    for (int i = 0; i < 30; i++) {
        struct proc_struct *p = sc->pick_next(&test_rq);
        assert(p == &tasks[i % 3]);
        sc->dequeue(&test_rq, p);
        assert(p->rq == NULL && list_empty(&p->run_link));
        p->need_resched = 0;
        p->time_slice = 2;
        sc->proc_tick(&test_rq, p);
        assert(p->time_slice == 1 && !p->need_resched);
        sc->proc_tick(&test_rq, p);
        assert(p->time_slice == 0 && p->need_resched);
        sc->proc_tick(&test_rq, p);
        assert(p->time_slice == 0);
        sc->enqueue(&test_rq, p);
    }
    for (int i = 0; i < 3; i++) sc->dequeue(&test_rq, &tasks[i]);
    assert(test_rq.proc_num == 0 && sc->pick_next(&test_rq) == NULL);
    cprintf("[Sched selftest] RR order, slice and queue: PASS\n");
}

static void check_stride(void)
{
    struct sched_class *sc = &stride_sched_class;
    prepare(sc);
    unsigned counts[5] = {0};
    for (int i = 0; i < 5; i++) sc->enqueue(&test_rq, &tasks[i]);
    for (int n = 0; n < 15000; n++) {
        struct proc_struct *p = sc->pick_next(&test_rq);
        counts[p->pid - 1]++;
        sc->dequeue(&test_rq, p);
        assert(p->rq == NULL && p->lab6_run_pool.parent == NULL);
        sc->enqueue(&test_rq, p);
    }
    for (int i = 0; i < 5; i++) {
        int error = (int)counts[i] - 1000 * (i + 1);
        assert(error >= -3 && error <= 3);
        sc->dequeue(&test_rq, &tasks[i]);
    }
    assert(test_rq.proc_num == 0 && test_rq.lab6_run_pool == NULL);

    // 使用反向 PID，确认选中的是较小 stride，而不是恰巧较小的 PID。
    prepare(sc);
    tasks[0].pid = 200;
    tasks[1].pid = 100;
    tasks[1].lab6_stride = 100;
    sc->enqueue(&test_rq, &tasks[0]);
    sc->enqueue(&test_rq, &tasks[1]);
    assert(tasks[1].lab6_stride == 100);
    assert(sc->pick_next(&test_rq) == &tasks[0]);
    sc->dequeue(&test_rq, &tasks[0]);
    sc->dequeue(&test_rq, &tasks[1]);

    prepare(sc);
    tasks[0].lab6_stride = 0xfffffff0U;
    tasks[1].lab6_stride = 0x10U;
    tasks[0].stride_initialized = tasks[1].stride_initialized = 1;
    sc->enqueue(&test_rq, &tasks[0]);
    sc->enqueue(&test_rq, &tasks[1]);
    assert(sc->pick_next(&test_rq) == &tasks[0]);
    sc->dequeue(&test_rq, &tasks[0]);
    assert(sc->pick_next(&test_rq) == &tasks[1]);
    sc->dequeue(&test_rq, &tasks[1]);

    prepare(sc);
    tasks[0].lab6_priority = 0;
    sc->enqueue(&test_rq, &tasks[0]);
    assert(sc->pick_next(&test_rq) == &tasks[0]);
    assert(tasks[0].lab6_stride != 0);
    sc->dequeue(&test_rq, &tasks[0]);
    tasks[0].lab6_priority = 0xffffffffU;
    uint32_t old = tasks[0].lab6_stride;
    sc->enqueue(&test_rq, &tasks[0]);
    assert(sc->pick_next(&test_rq) == &tasks[0]);
    assert(tasks[0].lab6_stride != old);
    sc->dequeue(&test_rq, &tasks[0]);
    cprintf("[Sched selftest] Stride shares, wrap and priority bounds: PASS\n");
}

void test_sched_challenge(void);
void sched_framework_selftest(void);
void sched_selftest(void)
{
    check_rr();
    check_stride();
    test_sched_challenge();
    sched_framework_selftest();
    cprintf("[Sched selftest] ALL PASS\n");
}
#endif
