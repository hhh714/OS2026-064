#include <list.h>
#include <sync.h>
#include <proc.h>
#include <sched.h>
#include <stdio.h>
#include <assert.h>
#include <default_sched.h>
#include <string.h>

// the list of timer
static list_entry_t timer_list;

static struct sched_class *sched_class;

static struct run_queue *rq;

static inline void
sched_class_enqueue(struct proc_struct *proc)
{
    if (proc != idleproc)
    {
        sched_class->enqueue(rq, proc);
    }
}

static inline void
sched_class_dequeue(struct proc_struct *proc)
{
    sched_class->dequeue(rq, proc);
}

static inline struct proc_struct *
sched_class_pick_next(void)
{
    return sched_class->pick_next(rq);
}

void sched_class_proc_tick(struct proc_struct *proc)
{
    if (proc != idleproc)
    {
        proc->cpu_ticks++;
        sched_class->proc_tick(rq, proc);
    }
    else
    {
        proc->need_resched = 1;
    }
}

static struct run_queue __rq;

void sched_init(void)
{
    list_init(&timer_list);

    // lab6：统一框架不写死策略，编译时选择调度类。
#if defined(SCHED_rr)
    sched_class = &default_sched_class;
#elif defined(SCHED_fifo)
    sched_class = &fifo_sched_class;
#elif defined(SCHED_sjf)
    sched_class = &sjf_sched_class;
#elif defined(SCHED_priority)
    sched_class = &priority_sched_class;
#elif defined(SCHED_cfs)
    sched_class = &cfs_sched_class;
#else
    sched_class = &stride_sched_class;
#endif

    rq = &__rq;
    rq->max_time_slice = MAX_TIME_SLICE;
    sched_class->init(rq);

    cprintf("sched class: %s\n", sched_class->name);
#if SCHED_SELFTEST
    sched_selftest();
#endif
}

void wakeup_proc(struct proc_struct *proc)
{
    assert(proc->state != PROC_ZOMBIE);
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        if (proc->state != PROC_RUNNABLE)
        {
            proc->state = PROC_RUNNABLE;
            proc->wait_state = 0;
            proc->stride_initialized = 0;
            proc->lab6_stride = 0;
            if (proc != current)
            {
                sched_class_enqueue(proc);
                // 固定优先级：新到达的高优先级进程在返回用户态前即可抢占。
                if (sched_class == &priority_sched_class && current != NULL &&
                    proc->lab6_priority > current->lab6_priority)
                    current->need_resched = 1;
            }
        }
        else
        {
            warn("wakeup runnable process.\n");
        }
    }
    local_intr_restore(intr_flag);
}

void sched_priority_changed(struct proc_struct *proc)
{
    // 只重新评估当前进程；它不在队列中，因此不会破坏堆的键或权重统计。
    assert(proc == current && proc->rq == NULL);
    if (sched_class == &priority_sched_class)
        proc->need_resched = 1;
}

//lab4/lab6：当前进程只在等待 CPU 时入队，运行中不留在运行队列里。
void schedule(void)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    current->need_resched = 0;
    assert(current->rq == NULL);
    if (current->state == PROC_RUNNABLE)
        sched_class_enqueue(current);
    struct proc_struct *next = sched_class_pick_next();
    if (next != NULL) {
        assert(next->state == PROC_RUNNABLE);
        sched_class_dequeue(next);
    } else {
        next = idleproc;
    }
    next->runs++;
    if (next != current)
        proc_run(next);
    local_intr_restore(intr_flag);
}

#if SCHED_SELFTEST
// 在启动进程前检查真实的 wakeup_proc 接线，不只测试调度类的孤立回调。
void sched_framework_selftest(void)
{
    static struct proc_struct runner, sleeper;
    static struct run_queue trial;
    struct run_queue *saved_rq = rq;
    struct sched_class *saved_class = sched_class;
    assert(current == NULL && idleproc == NULL && rq->proc_num == 0);
    memset(&runner, 0, sizeof(runner));
    memset(&sleeper, 0, sizeof(sleeper));
    memset(&trial, 0, sizeof(trial));
    runner.state = PROC_RUNNABLE;
    runner.pid = 101;
    sleeper.pid = 102;
    list_init(&runner.run_link);
    list_init(&sleeper.run_link);
    current = &runner;
    rq = &trial;
    sched_class = &stride_sched_class;
    sched_class->init(rq);
    const uint32_t floors[] = {0x80000001U, 0xfffffff0U, 0x10U, 0x80000011U, 0x20U};
    for (unsigned i = 0; i < sizeof(floors) / sizeof(floors[0]); i++) {
        rq->stride_floor = floors[i];
        sleeper.state = PROC_SLEEPING;
        sleeper.stride_initialized = 1;
        sleeper.lab6_stride = 0;
        wakeup_proc(&sleeper);
        assert(sleeper.lab6_stride == floors[i]);
        sched_class->dequeue(rq, &sleeper);
    }
    sched_class = &priority_sched_class;
    sched_class->init(rq);
    runner.lab6_priority = 1;
    runner.need_resched = 0;
    sleeper.state = PROC_SLEEPING;
    sleeper.lab6_priority = 9;
    wakeup_proc(&sleeper);
    assert(runner.need_resched);
    runner.need_resched = 0;
    runner.lab6_priority = 10;
    lab6_set_priority(1);
    assert(runner.need_resched);
    sched_class->dequeue(rq, &sleeper);
    current = NULL;
    rq = saved_rq;
    sched_class = saved_class;
    cprintf("[Sched selftest] long sleep wakeup and priority preemption: PASS\n");
}
#endif
