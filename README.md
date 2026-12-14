# uCore Lab6：进程调度

Lab5 让用户程序能够创建、运行、退出；Lab6 研究多个就绪进程如何分配 CPU。时钟中断报告一个节拍，调度器扣减时间片或记录运行时间；需要换人时，将仍可运行的当前进程重新排队，选择下一个进程，再沿用前面实验的上下文切换。

## 已实现的算法

| `SCHED` | 策略 | 行为 |
| --- | --- | --- |
| `rr` | Round Robin，必做 | 按队列轮流运行，默认时间片为 5 个节拍，约 50 ms。 |
| `stride` | Stride，必做、默认 | 选择累计步长最小的进程；优先级数值越大，长期 CPU 份额越多。 |
| `fifo` | FIFO，Challenge 1 | 按入队顺序运行，直到退出、阻塞或主动让出 CPU。 |
| `sjf` | SJF，Challenge 1 | 选择预估 CPU 段最短的进程，非抢占；通过 `sched_hint()` 声明估计值。 |
| `priority` | 固定优先级，Challenge 1 | 优先运行数值较大的优先级，同级按时间片轮转；高优先级任务就绪或当前任务降低优先级时重新评估。 |
| `cfs` | 加权 CFS 教学实现，Challenge 2 | 按实际运行节拍累计虚拟运行时间，选择虚拟时间最小者；相同虚拟时间按入队顺序轮转。 |

这些实现面向单核 QEMU。SJF 的估计值需要任务提供，估计不准会影响结果。固定优先级可能让低优先级任务长时间等待。CFS 使用实验现有的斜堆和 10 ms 节拍，实现虚拟运行时间、权重、最小虚拟时间和唤醒定位；Linux 的完整实现还包含更精细的计时、红黑树、多核与组调度等机制。设计参考 [Linux CFS 文档](https://docs.kernel.org/scheduler/sched-design-CFS.html)。

选择策略时，RR 适合需要轮流响应的交互任务；时间片太长会增加等待，太短会增加切换。FIFO 简单，适合顺序批处理，但长任务会挡住后面的短任务。SJF 在长度估计可靠时可以降低平均等待时间，持续出现短任务时长任务可能挨饿。固定优先级适合明确区分紧急程度的任务，需要额外机制防止低优先级挨饿。Stride 适合按权重分配长期 CPU 份额，主动让出也会消耗一次步长；CFS 根据实际运行时间计费，更适合混合不同运行习惯的任务。实验未提供实时截止期或多核负载均衡保证。

## 编译与运行

在 Linux 或 WSL Ubuntu 中运行：

```bash
git clone --branch lab6 --single-branch https://github.com/hhh714/OS2026-064.git
cd OS2026-064/code
make
make grade
make qemu
```

默认运行 Stride 调度下的 `priority` 程序，完成后进入 `K>` 内核监视器。退出 QEMU：先按 `Ctrl+A`，松开后按 `X`。

切换调度器和测试程序可以直接用一条命令：

```bash
make SCHED=rr run-priority
make SCHED=stride run-fairshare
make SCHED=fifo run-schedbench
make SCHED=sjf run-schedbench
make SCHED=priority run-prioritycheck
make SCHED=cfs run-fairshare
```

每次命令都显式传入需要的 `SCHED`；不传时使用默认的 `stride`。构建系统会检测编译配置变化并重新编译，避免混用旧算法的目标文件。工具链使用 `riscv64-unknown-elf-gcc`、`qemu-system-riscv64` 和 Python 3。

## 验证

```bash
# 官方评分：RR、Stride、优先级示例和基础检查
make grade

# 六种算法的边界测试、用户程序和定量比较
python3 tools/check_schedulers.py

# 继承自 Lab5 的进程与内存回收检查
python3 tools/check_user_programs.py

# 启动时显示额外调度器自测结果
make SELFTEST=1 qemu
```

综合检查保留每个程序的编译日志和 QEMU 日志，并生成 `../validation/schedulers/benchmark.csv` 和 `cpu-shares.json`。`schedbench` 比较长短混合、等长、主动让出三组工作负载，记录响应、等待、周转、CPU 时间和调度次数。各进程在共同释放时间之前轮流等待，因此 FIFO 的首个执行者可能随运行变化；这些测量的粒度为 10 ms。

`fairshare` 在共同的 400 节拍窗口里直接读取内核统计的 CPU 节拍：RR 应大致均分；Stride、CFS 应接近权重 1∶2∶3∶4∶5；固定优先级展示最高优先级任务占据 CPU 的情况。短时间测量会有时间片、启动顺序和取整误差，不能把原始 `priority` 程序打印的整数比值当作精确比例。

调试需要两个终端，先启动暂停等待连接的 QEMU，再连接 GDB：

```bash
# 终端一
make debug

# 终端二，同一目录
make gdb
```

## 代码入口

- 进程调度框架见 `code/kern/schedule/sched.c`。RR 和 Stride 分别在同目录的 `default_sched.c`、`default_sched_stride.c`。
- Challenge 1 的 FIFO、SJF 和固定优先级在 `code/kern/schedule/sched_extra.c`。Challenge 2 的加权 CFS 在 `code/kern/schedule/sched_cfs.c`。
- `code/kern/process/proc.c` 初始化进程的调度字段并处理 fork 时的优先级继承。`code/kern/trap/trap.c` 把时钟节拍交给调度器。
- 用户态测试在 `code/user/` 下，主要有 `schedbench.c`、`fairshare.c` 和 `prioritycheck.c`。

## QEMU 实测结果

2026-12-14，在 WSL Ubuntu 24.04、RISC-V GCC 13.2.0、QEMU 8.2.2 下从干净源码构建。`make grade` 得分 60/60，`check_schedulers.py` 通过全部六种调度器，`check_user_programs.py` 的五个进程回归用例全部通过。

在 `schedbench` 的长短混合任务中，五个任务需要的 CPU 时间分别为 240、40、120、20、80 ms。本轮平均等待时间如下。SJF 根据任务提供的预计长度安排短任务先运行，减少了它们等待长任务完成的时间。

| 调度策略 | RR | Stride | FIFO | SJF | 固定优先级 | CFS |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 平均等待（ms） | 218 | 174 | 268 | 96 | 166 | 210 |

在 `fairshare` 的 400 个节拍内，五个进程的权重依次是 1、2、3、4、5。CFS 实测分别获得 27、53、80、106、134 个节拍，接近按权重计算的 26.7、53.3、80、106.7、133.3。该结果反映本次单核负载下的 CPU 分配，复跑时具体数值会随启动时序略有变化。
