# Lab 6 Prompt and Interface Specifications

本文按调度框架、基础调度算法、Challenge 扩展、用户态调度接口与统计、构建验证整理任务规格。各项采用 **Prompt、Rely、Guarantee、Specification** 四段结构，内容以当前工程源码、README、测试脚本和实际验证记录为依据。本文描述最终实现应满足的规格，不记录原始对话或开发轮次。所有算法均面向当前单核 QEMU 教学环境；不将其扩展解释为多核或实时调度保证。

## 一、统一调度框架与运行队列

### [PROMPT]

阅读 `kern/schedule/sched.h`、`kern/schedule/sched.c`、`kern/process/proc.c`、`kern/process/proc.h` 和 `kern/trap/trap.c`，建立统一的调度类接口与运行队列，使调度策略能够独立实现进程入队、出队、选择和时钟节拍处理。

保留现有进程状态、PCB、上下文切换和 Trap 返回路径。调度框架负责队列与切换流程，具体算法负责选择规则。不得在公共调度路径中硬编码某一种算法的优先级或步长比较。

### [RELY]

`struct sched_class` 提供以下回调：

- `init(struct run_queue *rq)`：初始化运行队列及算法辅助状态。
- `enqueue(struct run_queue *rq, struct proc_struct *proc)`：将进程加入就绪队列。
- `dequeue(struct run_queue *rq, struct proc_struct *proc)`：将进程从就绪队列移除。
- `pick_next(struct run_queue *rq)`：选择下一个可运行进程。
- `proc_tick(struct run_queue *rq, struct proc_struct *proc)`：处理当前进程的一个时钟节拍。

`struct run_queue` 保存通用链表、进程数量和最大时间片，并为 Stride/CFS 保存斜堆或公平性记账字段。`MAX_TIME_SLICE=5`，本工程时钟节拍约为 10 ms，因此默认时间片约为 50 ms。

进程状态包括 `PROC_UNINIT`、`PROC_SLEEPING`、`PROC_RUNNABLE` 和 `PROC_ZOMBIE`。当前运行进程不应同时留在就绪队列中。`schedule()`、`proc_run()` 和 `switch_to()` 负责完成调度与上下文切换；时钟中断由 `trap.c` 转交调度器处理。

### [GUARANTEE]

所有调度算法使用同一套调度类接口。公共调度框架不依赖具体算法的数据结构。进程不会重复入队或在错误的运行队列中出队；没有普通就绪进程时回退到 idle。时钟节拍处理只更新调度状态并提出重调度请求，实际切换由统一调度路径完成。

### [SPECIFICATION]

**初始化：** `sched_init()` 根据构建选项选择调度类并初始化运行队列。启动日志应显示当前调度类名称，便于测试脚本识别实际运行的内核镜像。默认调度类为 Stride。

**入队与出队：** `enqueue` 只接收尚未属于运行队列的进程；成功后更新队列节点、`proc->rq` 和 `proc_num`。`dequeue` 应验证进程属于当前队列，删除节点并同步清理队列归属和计数。禁止重复入队、重复出队和计数不一致。

**调度选择：** `schedule()` 在必要的中断保护下清理当前进程的重调度标志；若当前进程仍为 `PROC_RUNNABLE`，先将其重新入队；随后调用 `pick_next()`。选中进程应先从就绪队列移除，再交给现有进程切换路径。若没有普通候选进程，则运行 idle。

**时钟节拍：** `sched_class_proc_tick()` 对非 idle 当前进程累计 `cpu_ticks`，并调用调度类的 `proc_tick()`。算法可以扣减时间片或累计虚拟运行量；需要切换时设置 `need_resched`，不得在节拍回调中绕过公共调度路径直接切换。

**唤醒与优先级变更：** `wakeup_proc()` 将符合条件的睡眠进程重新加入运行队列。固定优先级调度需要在高优先级任务变为可运行或当前任务优先级降低时重新评估是否抢占。各算法对新建、唤醒进程的公平性基准应在对应算法规格中定义。

**验证：** 检查运行队列计数、进程队列归属、空队列回退、时钟节拍和重调度标志；通过调度器自测及 QEMU 用户程序验证实际上下文切换。

## 二、Round Robin（RR）时间片轮转调度

### [PROMPT]

阅读 `kern/schedule/default_sched.c`，实现基于就绪队列的 Round Robin 调度。进程按进入就绪队列的先后顺序轮流获得 CPU；时间片耗尽后请求重新调度。

保留公共调度类接口和现有时间片约定。不得将 RR 描述为按优先级分配 CPU，也不得在时间片尚未耗尽时无故跳过队首进程。

### [RELY]

RR 使用运行队列链表组织就绪进程。新进程加入队尾，`pick_next()` 从队首选择。`MAX_TIME_SLICE=5`。进程 PCB 中的 `time_slice` 保存剩余时间片；时钟节拍由调度框架转交当前调度类。

### [GUARANTEE]

RR 按队列顺序轮转。每个持续可运行的进程都能在前面进程用完当前时间片后获得运行机会。时间片耗尽只设置重调度标志，进程重新入队时排到队尾。

### [SPECIFICATION]

**入队：** 新进程加入链表尾部。若 `time_slice` 小于等于零或超过队列允许的最大时间片，则重置为 `MAX_TIME_SLICE`；若仍处于有效范围，则保留剩余时间片。

**选择：** `pick_next()` 选择队首进程；空队列返回 `NULL`，由公共调度框架回退 idle。

**节拍：** 当前进程每经历一个时钟节拍，剩余时间片减一。时间片归零时设置 `need_resched`。不在 `proc_tick()` 中直接执行上下文切换。

**重新入队：** 时间片耗尽或其他原因触发调度时，仍为 `PROC_RUNNABLE` 的当前进程重新进入队尾，之后由队列中的下一个进程获得 CPU。

**验证：** 使用 RR 自测检查队列轮转顺序和时间片行为；使用 `priority`、`schedbench` 与 `fairshare` 检查用户态运行和 CPU 份额。RR 的长期份额应大致均分，但测量结果允许受到启动顺序和节拍粒度影响。

## 三、Stride 加权调度

### [PROMPT]

阅读 `kern/schedule/default_sched_stride.c`、`kern/schedule/sched.h` 和进程调度字段，实现基于累计步长的加权调度。调度器每次选择累计 stride 最小的进程，并按进程权重增加其累计步长，使长期 CPU 份额与权重相对应。

保留现有优先级接口和斜堆结构。优先级数值越大表示权重越大。不得把优先级数值直接解释为固定时间片长度，也不得把 Stride 与 CFS 的记账方式混为一谈。

### [RELY]

PCB 中包含 `lab6_stride`、`lab6_priority`、`stride_initialized` 和斜堆节点 `lab6_run_pool`。运行队列中包含 `lab6_run_pool` 与 `stride_floor`。`lab6_set_priority(uint32_t priority)` 设置进程优先级。

当前工程使用 `BIG_STRIDE = 1 << 30` 的步长基数；每次被选中后的步长增量按 `BIG_STRIDE / priority` 计算。优先级为 0 时按最小权重 1 处理。默认调度算法为 Stride。

### [GUARANTEE]

Stride 选择累计步长最小的就绪进程。权重较大的进程每次运行后累计步长增长较少，因此长期获得更多 CPU 份额。新建或唤醒进程不会仅因历史累计值过小而获得不合理的连续运行优势。算法支持当前实现约定范围内的 32 位步长回绕比较。

### [SPECIFICATION]

**权重处理：** 优先级数值越大，权重越大。将零优先级归一化为 1，避免除零。步长增量即使因整除而得到 0，也必须至少增加 1，避免累计值长期不前进。

**队列结构：** 使用斜堆维护就绪进程，堆顶为累计 stride 最小的进程。比较函数比较进程的 `lab6_stride`；相同时使用确定性的次级规则（以实际源码为准）保证选择稳定。

**选择与记账：** `pick_next()` 取得堆顶进程，并按其权重推进累计 stride；公共调度框架随后将该进程出队。进程下一次重新进入就绪队列时，使用更新后的累计值参与比较。

**回绕比较：** 不能简单使用普通无符号大小比较处理 32 位累计值。应按源码采用的有符号差值规则比较，并保持活跃进程间差值处于该比较方法有效的范围。

**新建与唤醒：** 使用 `stride_floor` 为尚未初始化或重新唤醒的进程设置合理基准，避免进程睡眠期间积累不合理的调度优势。具体更新时机和边界以实现代码为准。

**优先级变更：** 修改权重后，若进程当前在调度结构中，必须保证堆排序状态与新权重一致；若通过重新入队实现，应避免留下旧堆键。

**验证：** 自测覆盖权重份额、步长回绕和唤醒定位；`fairshare` 使用权重 1、2、3、4、5 的进程测量 CPU 节拍；`priority` 用例验证不同优先级进程的实际运行差异。

## 四、Challenge 1：FIFO、SJF 与固定优先级调度

### [PROMPT]

阅读 `kern/schedule/sched_extra.c`、调度接口及用户态测试程序，实现 FIFO、Shortest Job First（SJF）和固定优先级调度。

三种算法复用统一调度框架，但必须保持各自选择规则和抢占行为的区别。SJF 使用任务提供的预计 CPU 执行长度，不得声称内核能够准确预知任意任务的未来运行时间。

### [RELY]

构建选项 `SCHED=fifo`、`SCHED=sjf` 和 `SCHED=priority` 分别选择对应调度类。PCB 保存 `lab6_priority` 与 `sched_expected_ticks` 等调度字段。用户态通过 `sched_hint()` 提供 SJF 的预计 CPU 节拍数。

FIFO 和当前 SJF 实现为非抢占式；固定优先级调度按时间片轮转处理同级进程，并支持高优先级进程就绪后的重新评估。

### [GUARANTEE]

FIFO 按就绪队列进入顺序选择进程；SJF 选择预计 CPU 执行长度最短的就绪进程；固定优先级选择数值最大的优先级进程，同级任务按队列顺序轮转。三种算法的节拍行为与各自抢占约定一致。

### [SPECIFICATION]

**FIFO：**
- 按进程进入就绪队列的先后顺序选择。
- 当前运行进程不会仅因时间片节拍而被抢占。
- 进程退出、阻塞或主动让出 CPU 后，调度器再选择下一个任务。
- 说明长任务可能产生护航效应，使后续短任务等待较长时间。

**SJF：**
- 通过 `sched_hint()` 接收预计 CPU 执行节拍数，并保存到 PCB 的 `sched_expected_ticks`。
- `pick_next()` 在就绪进程中选择预计执行长度最短者；相同估计值按实现中的稳定次序处理。
- 当前实现为非抢占式，新到达的短任务不会立即中断正在运行的任务。
- 明确区分预计执行长度与实测 CPU 时间；估计值由任务提供，估计不准确会影响选择效果。
- 对无效或超范围估计值按系统调用接口约定返回错误，不允许产生未初始化的调度键。

**固定优先级：**
- 选择 `lab6_priority` 数值最大的就绪进程。
- 同一优先级内按时间片轮转。
- 高优先级进程变为可运行时，如果当前进程优先级较低，应设置 `need_resched` 以便重新选择。
- 当前进程降低优先级时也应触发重新评估。
- 说明高优先级任务持续就绪时，低优先级任务可能发生饥饿；本实验不宣称实现了优先级继承或完整实时调度。

**验证：** FIFO/SJF 自测检查选择顺序；`schedbench` 比较混合任务、等长任务和主动 yield 场景；测试脚本检查混合任务中 SJF 平均等待时间低于 FIFO。固定优先级通过 `prioritycheck`、`priority` 和 `fairshare` 验证优先级变化、同级行为与 CPU 份额。

## 五、Challenge 2：加权 CFS 教学实现

### [PROMPT]

阅读 `kern/schedule/sched_cfs.c`、`sched.h`、进程 PCB 调度字段和 `fairshare` 测试，实现基于虚拟运行时间的加权公平调度教学模型。

调度器优先选择虚拟运行时间最小的进程，并根据权重折算真实运行节拍。明确说明当前实现是单核教学版本，不得将其描述为 Linux 内核完整 CFS。

### [RELY]

PCB 保存 `cfs_vruntime`、`cfs_enqueue_seq` 和 `cfs_initialized`。运行队列保存 `cfs_min_vruntime`、`cfs_total_weight`、`cfs_enqueue_seq` 及斜堆根。当前模型按约 10 ms 的时钟节拍记账。

CFS 构建选项为 `SCHED=cfs`。权重使用进程优先级，最小按 1 处理。测试程序 `fairshare` 使用权重 1、2、3、4、5 的任务，在共同的 400 节拍窗口中测量 CPU 份额。

### [GUARANTEE]

CFS 按虚拟运行时间选择就绪进程。进程真正运行的节拍按权重反向折算为虚拟时间；权重越大，虚拟时间增长越慢，长期获得的 CPU 份额越多。相同虚拟运行时间按入队顺序提供稳定轮转。新建和唤醒进程使用当前公平性基准定位，避免睡眠时间直接转化为额外 CPU 优势。

### [SPECIFICATION]

**虚拟运行时间：** 进程每实际运行一个时钟节拍，按源码规定的 `VRUNTIME_UNIT / weight` 更新 `cfs_vruntime`。权重越大，单个真实节拍对应的虚拟时间增量越小。不得把主动 yield 或提前阻塞误记为已经运行了完整时间片。

**队列排序：** 使用斜堆按 `cfs_vruntime` 选择最小者。虚拟时间相同时，使用 `cfs_enqueue_seq` 等实现中的次级键确定顺序，使相同负载下的任务不会因键相同而失去轮转机会。

**时间片分配：** 使用当前就绪进程总权重 `cfs_total_weight` 和进程权重分配运行时间片，至少保证一个节拍。报告应以实际源码公式为准，不推断未实现的 Linux 调度细节。

**最小虚拟时间：** 维护 `cfs_min_vruntime` 作为运行队列公平性基准。新进程或睡眠后唤醒的进程应定位到当前最小虚拟运行时间附近，避免长期睡眠导致不合理的调度优势。

**边界与计数：** 正确维护入队/出队时的总权重和进程数；优先级为 0 时按最小权重处理；斜堆键更新时不得遗留旧节点状态。

**实现范围：** 本实现使用教学工程中的单核运行队列、斜堆和固定节拍，不包含 Linux 完整 CFS 的红黑树、多核负载均衡、组调度及更精细的高精度时间记账。

**验证：** CFS 自测检查虚拟时间排序、同键轮转、权重和唤醒定位；`fairshare` 检查权重 1:2:3:4:5 的 CPU 分配是否接近理论比例。结果应说明统计窗口、节拍粒度和运行时序误差。

## 六、用户态调度接口与性能统计

### [PROMPT]

核对 `user/libs/syscall.c`、`user/libs/syscall.h`、`kern/syscall/syscall.c`、`kern/syscall/syscall.h`、`libs/schedstat.h` 和相关用户程序，完善调度优先级设置、SJF 长度提示和调度统计读取接口。

保持用户态封装、系统调用编号、内核分发和统计结构一致。所有用户指针均应按现有系统调用安全规则检查，不得假定用户传入地址始终有效。

### [RELY]

当前工程提供以下接口：

- `lab6_setpriority(priority)`：设置当前进程的调度优先级/权重。
- `sched_hint(ticks)`：向 SJF 提供预计 CPU 执行节拍数。
- `sched_getstat(&stat)`：读取 CPU 节拍、调度次数和系统墙钟节拍。
- `gettime_msec()`：获取毫秒时间。

统计字段包括 `cpu_ticks`、`dispatches` 和 `wall_ticks`。用户态测试主要包括 `schedbench`、`fairshare` 和 `prioritycheck`。

### [GUARANTEE]

用户态接口与内核系统调用分发使用一致的参数和返回约定。非法输入返回相应错误，不破坏当前进程的调度状态。统计数据能够用于计算响应时间、等待时间、周转时间和 CPU 份额。

### [SPECIFICATION]

**优先级设置：** `lab6_setpriority()` 更新当前进程的优先级。零值按接口约定归一化为 1。固定优先级、Stride 和 CFS 对该字段的解释应在报告中区分：固定优先级用于直接比较；Stride/CFS 将其作为权重。

**SJF 提示：** `sched_hint()` 保存任务预计 CPU 执行节拍数，拒绝 0 或超出接口允许范围的值。该提示只用于 SJF 选择，不应覆盖 `cpu_ticks` 的真实运行统计。

**统计读取：** `sched_getstat()` 返回当前进程 CPU 节拍、调度次数和系统墙钟节拍。向用户内存写统计结构前执行合法性检查，并通过安全的用户内存写回路径完成。

**时间单位：** 明确区分节拍与毫秒。当前实验时钟节拍约为 10 ms；报告中的响应、等待、周转和 CPU 时间以测试程序实际换算结果为准。

**指标定义：**
- 响应时间：任务到达或释放至首次获得 CPU 的时间。
- 等待时间：任务处于就绪状态等待 CPU 的累计时间。
- 周转时间：任务从到达到完成的总时间。
- CPU 时间：任务实际获得 CPU 的时间。
- 调度次数：进程被调度执行的次数。
- CPU 份额：共同统计窗口内进程获得的 CPU 节拍占比。

**验证：** 使用 `schedbench` 检查不同工作负载下的响应、等待、周转、CPU 时间和调度次数；使用 `fairshare` 检查不同策略的 CPU 份额；使用 `prioritycheck` 检查优先级变化后的调度响应。

## 七、构建配置、测试与结果整理

### [PROMPT]

在实际工程环境中构建内核并验证六种调度算法。先确认构建配置和启动日志中的调度类名称，再执行边界自测、用户程序、基准测试和 CPU 份额测试。保留原始日志和数据文件；只报告真实运行结果，不以预期行为代替实测结论。

### [RELY]

当前工程通过 `SCHED` 选择调度算法：

- `rr`：Round Robin。
- `stride`：Stride，默认值。
- `fifo`：FIFO。
- `sjf`：Shortest Job First。
- `priority`：固定优先级。
- `cfs`：加权 CFS 教学实现。

主要测试脚本：

- `tools/check_schedulers.py`：调度器边界自测、六种算法 QEMU 测试、基准数据和 CPU 份额统计。
- `tools/check_user_programs.py`：进程和内存回归测试。
- `make grade`：官方评分。
- `SELFTEST=1`：启动时运行额外调度器自测。

`check_schedulers.py` 会检查启动 banner，避免将旧构建产物误认为当前算法；生成 `benchmark.csv` 和 `cpu-shares.json`，并在结束时恢复默认 Stride 构建。

### [GUARANTEE]

记录实际构建命令、工具环境、调度类 banner、测试程序、测试结果和日志位置。测试失败时保留错误信息并说明原因。不得伪造 PASS、分数、性能数字或截图；单次 QEMU 测量不推广为所有运行环境下的固定结果。

### [SPECIFICATION]

**环境记录：** 记录实际使用的操作系统、交叉编译器、QEMU 和 Python 版本。不要把 README 中的参考环境自动写成本次运行环境，除非确实使用该环境。

**基础构建与评分：**

```bash
make clean
make
make grade
make qemu
```

**切换算法：**

```bash
make SCHED=rr run-priority
make SCHED=stride run-priority
make SCHED=fifo run-schedbench
make SCHED=sjf run-schedbench
make SCHED=priority run-prioritycheck
make SCHED=cfs run-fairshare
```

每次测试显式指定 `SCHED`。以启动日志中的 `sched class` 名称确认当前运行镜像，不能只根据构建命令推断。

**综合测试：**

```bash
python3 tools/check_schedulers.py
python3 tools/check_user_programs.py
make SELFTEST=1 qemu
```

`check_schedulers.py` 默认检查六种算法。脚本运行调度器边界自测，分别执行 `schedbench`、`hello` 和 `exectest`；对 RR、Stride、CFS 和固定优先级执行 `fairshare`；对相应算法执行 `waitkill`、`forkoom`、`prioritycheck`、`priority` 或 `forktree`。脚本核对 15 条基准记录、周转时间记账关系及 CPU 份额容差，并输出 CSV 和 JSON。

**进程回归：** `check_user_programs.py` 检查 `hello`、`forktree`、`waitkill`、`exectest` 和 `forkoom`。这些测试用于确认调度策略变化没有破坏原有进程执行、等待、终止和内存回收行为。

**基准场景：** `schedbench` 覆盖长短混合、等长和主动让出三类工作负载。混合任务长度由测试程序声明，SJF 的选择依赖 `sched_hint()`。FIFO 首个执行者可能受任务释放时序影响；数据统计粒度约为 10 ms。

**CPU 份额：** `fairshare` 在共同的 400 节拍窗口中测量权重 1、2、3、4、5 的任务。RR 预期近似均分；Stride 与 CFS 预期接近权重比例；固定优先级用于展示高优先级任务的占用情况。允许存在节拍、时间片、启动顺序和取整误差。

**已记录的工程实测：** README 记录的 2026-12-14 WSL Ubuntu 24.04、RISC-V GCC 13.2.0、QEMU 8.2.2 环境中，`make grade` 为 60/60，综合脚本通过六种调度器，五项进程回归测试通过。`schedbench` 混合任务平均等待时间记录为 RR 218 ms、Stride 174 ms、FIFO 268 ms、SJF 96 ms、固定优先级 166 ms、CFS 210 ms。该组数据仅代表该次测试记录。

同一 README 记录的 CFS `fairshare` 测量中，权重 1、2、3、4、5 的进程分别获得 27、53、80、106、134 个 CPU 节拍，接近理论比例 26.7、53.3、80、106.7、133.3。若报告引用这些数字，应标明其来自 README 中的实测记录；若重新运行，应以新日志为准。

**失败与边界：** 分别记录编译失败、调度类 banner 不匹配、边界自测失败、基准行数不符、CPU 份额超出容差、用户程序失败和恢复默认构建失败。不能通过删除测试、放宽断言或修改预期结果来获得通过。

## 八、报告整理与事实约束

### [PROMPT]

根据当前 Lab6 源码、README、测试脚本、实际日志和截图撰写实验报告。报告应从调度目标出发，说明统一框架、各算法的实现机制、接口约束、测试方法和结果分析。写作应自然、准确，体现对源码和实验现象的理解。

### [RELY]

报告可使用的事实来源包括：

- 当前工程源码及注释。
- 工程 README 中明确记录的实现和测试说明。
- `check_schedulers.py`、`check_user_programs.py` 等实际测试脚本。
- 本次运行产生的日志、CSV、JSON 和截图。
- 用户提供并确认的成员姓名、学号和分工信息。

算法原理解释可以结合操作系统基础知识，但必须将通用原理与当前工程实际实现区分开。

### [GUARANTEE]

报告中的函数名、字段名、接口行为、测试范围和数值均可追溯到工程文件或实际记录。没有证据的实现和结果明确标为未验证，不补造成员信息、测试输出或性能数字。

### [SPECIFICATION]

**建议报告结构：**
1. 实验目标与实现顺序。
2. 核心功能与源码实现。
3. 接口规格与实现约束。
4. 代码核验与关键问题处理。
5. 实验步骤与验证结果。
6. 调度算法比较与拓展分析。
7. 实验知识与 OS 原理。
8. 尚未覆盖的 OS 原理。

**技术边界：**
- 当前实现面向单核 QEMU，不宣称具备多核负载均衡。
- FIFO 与当前 SJF 为非抢占式。
- SJF 依赖用户提供的预计 CPU 执行长度。
- 固定优先级可能造成低优先级任务饥饿。
- Stride 与 CFS 都体现权重，但累计步长和虚拟运行时间是不同的记账机制。
- 当前 CFS 是教学简化实现，不是 Linux 完整 CFS。
- 本实验没有提供实时截止期保证。

**写作要求：** 避免空泛的“显著提升性能”等结论。每张截图应说明对应的测试目标和能证明的事实。比较算法时同时分析优点、局限和适用场景。不要把某一组运行数字写成普遍规律。

**交付：** 提供完整 Markdown 报告、正确的相对图片路径、实验截图及必要的测试数据文件。成员姓名、学号和任务分工必须使用用户确认的信息；缺失时保留待补字段，不得猜测。
