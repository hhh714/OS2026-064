#ifndef __LIBS_SCHEDSTAT_H__
#define __LIBS_SCHEDSTAT_H__
#include <defs.h>
// 单核 100 Hz 时钟下的实际 CPU 节拍数；统计粒度为 10 ms。
struct sched_stat {
    uint64_t cpu_ticks;
    uint64_t dispatches;
    uint64_t wall_ticks;
};
#endif
