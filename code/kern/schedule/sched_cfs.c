#include <assert.h>
#include <default_sched.h>
#include <proc.h>

// 教学版 CFS：斜堆维护虚拟运行时间，单核时钟节拍是最小调度粒度。
// 参考 https://docs.kernel.org/scheduler/sched-design-CFS.html
#define VRUNTIME_UNIT (1ULL << 32)

static uint64_t weight(const struct proc_struct *p)
{
    return p->lab6_priority ? p->lab6_priority : 1;
}

static int compare_vruntime(void *a, void *b)
{
    const struct proc_struct *pa = le2proc(a, lab6_run_pool);
    const struct proc_struct *pb = le2proc(b, lab6_run_pool);
    if (pa->cfs_vruntime != pb->cfs_vruntime)
        return pa->cfs_vruntime < pb->cfs_vruntime ? -1 : 1;
    // 虚拟时间相等时先入队者先运行，主动 yield 后会排在同组队尾。
    int64_t diff = (int64_t)(pa->cfs_enqueue_seq - pb->cfs_enqueue_seq);
    if (diff == 0)
        return 0;
    return diff < 0 ? -1 : 1;
}

static void cfs_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->lab6_run_pool = NULL;
    rq->proc_num = 0;
    rq->cfs_total_weight = 0;
    rq->cfs_enqueue_seq = 0;
    rq->cfs_min_vruntime = 0;
    if (rq->max_time_slice <= 0)
        rq->max_time_slice = MAX_TIME_SLICE;
}

static void cfs_enqueue(struct run_queue *rq, struct proc_struct *p)
{
    assert(p->rq == NULL);
    // 睡眠期间不积攒 CPU 额度；唤醒后至多从当前最小虚拟时间开始。
    if (!p->cfs_initialized || p->cfs_vruntime < rq->cfs_min_vruntime)
        p->cfs_vruntime = rq->cfs_min_vruntime;
    p->cfs_initialized = 1;
    p->cfs_enqueue_seq = rq->cfs_enqueue_seq++;
    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool, &p->lab6_run_pool, compare_vruntime);
    rq->cfs_total_weight += weight(p);
    rq->proc_num++;
    p->rq = rq;
}

static void cfs_dequeue(struct run_queue *rq, struct proc_struct *p)
{
    assert(p->rq == rq && rq->proc_num > 0 && rq->cfs_total_weight >= weight(p));
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool, &p->lab6_run_pool, compare_vruntime);
    skew_heap_init(&p->lab6_run_pool);
    rq->cfs_total_weight -= weight(p);
    rq->proc_num--;
    p->rq = NULL;
}

static struct proc_struct *cfs_pick(struct run_queue *rq)
{
    if (rq->lab6_run_pool == NULL)
        return NULL;
    struct proc_struct *p = le2proc(rq->lab6_run_pool, lab6_run_pool);
    // 此时待选进程都在堆中。按权重分摊目标周期，至少运行一个节拍。
    assert(p->cfs_vruntime >= rq->cfs_min_vruntime);
    rq->cfs_min_vruntime = p->cfs_vruntime;
    uint64_t slice = rq->max_time_slice * weight(p) / rq->cfs_total_weight;
    p->time_slice = slice ? slice : 1;
    return p;
}

static void cfs_tick(struct run_queue *rq, struct proc_struct *p)
{
    // 只对实际执行的节拍计费，提前阻塞或主动让出不会支付整个时间片。
    p->cfs_vruntime += VRUNTIME_UNIT / weight(p);
    uint64_t minimum = p->cfs_vruntime;
    if (rq->lab6_run_pool != NULL) {
        struct proc_struct *first = le2proc(rq->lab6_run_pool, lab6_run_pool);
        if (first->cfs_vruntime < minimum)
            minimum = first->cfs_vruntime;
    }
    if (minimum > rq->cfs_min_vruntime)
        rq->cfs_min_vruntime = minimum;
    if (p->time_slice > 0)
        p->time_slice--;
    if (p->time_slice == 0)
        p->need_resched = 1;
}

struct sched_class cfs_sched_class = {
    .name = "cfs_scheduler", .init = cfs_init, .enqueue = cfs_enqueue,
    .dequeue = cfs_dequeue, .pick_next = cfs_pick, .proc_tick = cfs_tick,
};
