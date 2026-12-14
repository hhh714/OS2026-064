#include <assert.h>
#include <default_sched.h>
#include <proc.h>

// 三种策略共用先到先排的链表。只有固定优先级使用时钟抢占。
static void queue_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->proc_num = 0;
    if (rq->max_time_slice <= 0)
        rq->max_time_slice = MAX_TIME_SLICE;
}

static void queue_enqueue(struct run_queue *rq, struct proc_struct *p)
{
    assert(p->rq == NULL && list_empty(&p->run_link));
    list_add_before(&rq->run_list, &p->run_link);
    p->rq = rq;
    rq->proc_num++;
}

static void queue_dequeue(struct run_queue *rq, struct proc_struct *p)
{
    assert(p->rq == rq && rq->proc_num > 0 && !list_empty(&p->run_link));
    list_del_init(&p->run_link);
    p->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *fifo_pick(struct run_queue *rq)
{
    if (list_empty(&rq->run_list))
        return NULL;
    return le2proc(list_next(&rq->run_list), run_link);
}

static void nonpreemptive_tick(struct run_queue *rq, struct proc_struct *p)
{
    // FIFO、SJF 在阻塞、退出或主动让出 CPU 时才重新选择进程。
    (void)rq;
    (void)p;
}

static struct proc_struct *sjf_pick(struct run_queue *rq)
{
    struct proc_struct *best = NULL;
    for (list_entry_t *e = list_next(&rq->run_list); e != &rq->run_list; e = list_next(e)) {
        struct proc_struct *p = le2proc(e, run_link);
        // 比较用户声明的 CPU 段长度。相等时保留先入队者。
        if (best == NULL || p->sched_expected_ticks < best->sched_expected_ticks)
            best = p;
    }
    return best;
}

static struct proc_struct *priority_pick(struct run_queue *rq)
{
    struct proc_struct *best = NULL;
    for (list_entry_t *e = list_next(&rq->run_list); e != &rq->run_list; e = list_next(e)) {
        struct proc_struct *p = le2proc(e, run_link);
        if (best == NULL || p->lab6_priority > best->lab6_priority)
            best = p;
    }
    // 用完时间片后重新排队，同优先级按到达顺序轮转。
    if (best != NULL)
        best->time_slice = rq->max_time_slice;
    return best;
}

static void priority_tick(struct run_queue *rq, struct proc_struct *p)
{
    (void)rq;
    if (p->time_slice > 0)
        p->time_slice--;
    if (p->time_slice == 0)
        p->need_resched = 1;
}

struct sched_class fifo_sched_class = {
    .name = "fifo_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = fifo_pick, .proc_tick = nonpreemptive_tick,
};

struct sched_class sjf_sched_class = {
    .name = "sjf_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = sjf_pick, .proc_tick = nonpreemptive_tick,
};

struct sched_class priority_sched_class = {
    .name = "priority_scheduler", .init = queue_init, .enqueue = queue_enqueue,
    .dequeue = queue_dequeue, .pick_next = priority_pick, .proc_tick = priority_tick,
};
