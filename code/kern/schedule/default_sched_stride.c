#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>
#include <stdio.h>

//lab6 function3 2414077：每次选择累计步长最小的进程；优先级越大，增长越慢。
// 小于 2^31，使活跃进程的步长差可用有符号减法跨越 uint32_t 回绕比较。
#define BIG_STRIDE (1U << 30)

static int proc_stride_comp_f(void *a, void *b)
{
    struct proc_struct *pa = le2proc(a, lab6_run_pool);
    struct proc_struct *pb = le2proc(b, lab6_run_pool);
    int32_t diff = (int32_t)(pa->lab6_stride - pb->lab6_stride);
    if (diff != 0) return diff < 0 ? -1 : 1;
    return pa->pid < pb->pid ? -1 : (pa->pid > pb->pid ? 1 : 0);
}

static void stride_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->lab6_run_pool = NULL;
    rq->proc_num = 0;
    rq->stride_floor = 0;
    if (rq->max_time_slice <= 0) rq->max_time_slice = MAX_TIME_SLICE;
}

static void stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL);
    // 新建/唤醒由框架明确标记，不能用 32 位差值猜测睡了多久。
    // 活跃进程只保留有限的步长差；跨过任意多次回绕的睡眠进程重新落在基线。
    if (!proc->stride_initialized && proc->lab6_stride == 0)
        proc->lab6_stride = rq->stride_floor;
    proc->stride_initialized = 1;
    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool,
                                       &proc->lab6_run_pool, proc_stride_comp_f);
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
        proc->time_slice = rq->max_time_slice;
    proc->rq = rq;
    rq->proc_num++;
}

static void stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0);
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool,
                                       &proc->lab6_run_pool, proc_stride_comp_f);
    skew_heap_init(&proc->lab6_run_pool);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *stride_pick_next(struct run_queue *rq)
{
    if (rq->lab6_run_pool == NULL) return NULL;
    struct proc_struct *proc = le2proc(rq->lab6_run_pool, lab6_run_pool);
    rq->stride_floor = proc->lab6_stride;
    uint32_t priority = proc->lab6_priority ? proc->lab6_priority : 1;
    uint32_t step = BIG_STRIDE / priority;
    // 极大的优先级也至少走一步，不能因整除得到 0 而永远占据堆顶。
    proc->lab6_stride += step ? step : 1;
    // 框架紧接着将堆顶出队；进程下次入队时按新 stride 重排。
    return proc;
}

static void stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->time_slice > 0) proc->time_slice--;
    if (proc->time_slice <= 0) {
        proc->time_slice = 0;
        proc->need_resched = 1;
    }
}

struct sched_class stride_sched_class = {
    .name = "stride_scheduler",
    .init = stride_init,
    .enqueue = stride_enqueue,
    .dequeue = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
