# Lab5 提示词与接口规格

本文按用户态执行、系统调用、进程复制与进程回收整理任务规格。各项采用 Prompt、Rely、Guarantee、Specification 四段结构，内容对应当前工程的实际接口。本文为最终实现的规格整理，不是原始对话或开发轮次记录。

## 一、用户程序加载与用户态返回

### [PROMPT]

阅读 `kern/process/proc.c`、ELF 结构定义、虚拟内存接口和 Trap 返回汇编，完成用户 ELF 装载、exec 替换及首次进入用户态。用户映像来自内存缓冲区，不增加文件系统装载逻辑。

保留现有进程接口与地址布局。检查文件边界、段权限、BSS、用户栈和入口；区分替换旧地址空间之前与之后的失败行为。不得通过跳过 ELF 校验、放宽用户权限或删去测试断言取得通过结果。

### [RELY]

- `load_icode(unsigned char *binary, size_t size)` 是内部装载接口；`do_execve(const char *name, size_t len, unsigned char *binary, size_t size)` 替换当前程序。
- `USERBASE=0x00200000`，`USERTOP=USTACKTOP=0x80000000`，页大小为 4096 字节；栈区为 256 页，最低一页作为未映射保护页。
- VMA 保存逻辑区间与权限，PTE 保存物理映射与权限；本工程预先映射用户页，不依赖缺页按需分配。
- `setup_pgdir` 建立包含内核映射的新根页表；`mm_map`、`pgdir_alloc_page` 建立用户区间和页面。
- `current->tf` 保存返回现场，`forkrets` 经 `__trapret` 执行 `sret`。
- 用户传入的 ELF 缓冲区可能位于即将销毁的旧地址空间。

### [GUARANTEE]

保留 `do_execve`、`kernel_execve` 和 `load_icode` 的现有接口及返回约定。成功时进程 PID 不变，安装新的用户 mm、页表、栈和程序入口；所有分配失败路径具有明确清理责任。不得宣称实现动态链接、参数环境栈或完整 ELF 格式支持。

### [SPECIFICATION]

**输入检查：** 校验 ELF 头长度、魔数、64 位小端格式、RISC-V 机器类型和程序头表范围。对需要装载的段检查 `p_filesz <= p_memsz`、文件偏移与长度不越界、用户虚拟区间合法。避免先相加再检查造成整数溢出。

**段装载：** 建立对应 VMA 和带 `PTE_U` 的映射，按段标志设置读写执行权限；可写段同时具有读权限。每页先清零，再复制与文件内容重叠的部分，正确处理非页对齐段起点与文件尾部。BSS 保持为零，入口必须属于可执行 VMA。

**用户栈：** 栈 VMA 覆盖约定范围，最低一页不建立映射，其余页预分配并清零。初始 sp 为 USTACKTOP。

**用户态现场：** epc 指向 ELF 入口；清除 SPP，设置 SPIE，按当前约定处理 SIE 和 SUM。安装新页表后同步 TLB 与指令取指。由内核启动用户程序时，主动复用 Trap 返回路径。

**exec 生命周期：** 访问参数前检查名称和映像区间。销毁旧空间前保存名称，并将用户映像复制到内核缓冲区，检查缓冲区分配上限。切回安全的内核页表后解除旧 mm，最后一个引用消失时回收它。

**失败分支：** 参数校验或缓冲区申请失败时返回错误，保留旧程序；旧空间已经销毁后装载失败，则清理新空间并退出当前进程，不能返回已经失效的旧指令。成功 exec 不返回旧用户程序。

**验证：** 用 hello 验证首次进入用户态，用 testbss 检查零初始化；用 exectest 验证内存 ELF 执行、PID 保持、非法指针、非法 ELF 失败退出及只读代码页保护。记录实际输出，不将预期结果当作实测。

## 二、系统调用、Trap 栈切换与用户内存检查

### [PROMPT]

核对并接通 `user/libs/syscall.c`、`kern/syscall/syscall.c`、`kern/trap/trap.c` 和 `trapentry.S`，使用户请求能够安全进入内核并返回。沿真实寄存器约定检查两侧参数布局，不套用其他系统的系统调用 ABI。

保留现有服务编号和分发表。完善非法编号、用户指针、跨区间访问与保护页检查，不以设置宽松权限代替参数核验。

### [RELY]

- 本工程 a0 保存调用号，a1 至 a5 保存参数，a0 接收返回值。
- 用户 ecall 进入 `CAUSE_USER_ECALL` 分支，ecall 长度为 4 字节。
- 内核运行期间 `sscratch=0`；返回用户态前，sscratch 保存下一次陷入所用的内核栈顶。
- `trap()` 临时将当前 TrapFrame 安装为 `current->tf`，供分发器使用。
- `user_mem_check(struct mm_struct *mm, uintptr_t addr, size_t len, bool write)` 是用户地址检查接口；实际访问仍由调用方执行。
- 当前服务包括 exit、fork、wait、exec、yield、kill、getpid、putc 和 pgdir。

### [GUARANTEE]

用户封装、异常处理和内核分发表使用一致的取参与返回约定。非法编号返回 `-E_INVAL`，不越界读取分发表。用户异常使用进程退出路径，未预期内核异常保留 panic 行为。

### [SPECIFICATION]

**用户封装：** 显式提供五个参数槽，不足填零；使用与机器字宽一致的寄存器参数，正确声明内联汇编输入、输出与内存影响。不读取未提供的可变参数，不将 64 位存储写入 32 位返回值对象。

**分发：** 系统调用前将 epc 前移 4，避免重复执行 ecall；检查编号范围和函数指针后调用服务，把有符号结果写回 a0。

**栈切换：** 用户陷入时保存用户 sp 并取得内核栈；内核陷入继续使用当前内核栈。保存现场后清零 sscratch，返回用户态前重新设置内核栈顶。恢复通用寄存器时最后恢复 sp。

**地址校验：** 先检查地址长度运算是否溢出；用户 mm 下要求区间完整处于用户地址范围，VMA 连续覆盖且权限满足请求，实际 PTE 具有 V、U 和所需读写位。不为校验创建缺失页表。内核线程没有用户 mm 时，按既有 KERN_ACCESS 规则检查。

**异常：** 本实验没有按需分页；非法用户访问应终止出错进程，不能错误地让内核继续访问无效用户地址，也不能将所有用户错误都升级为内核 panic。

**验证：** 检查 getpid 返回值、非法调用号、epc 前移、badarg、内核地址读取和代码页写入。模拟 TrapFrame 的测试仅验证 C 层分发，不能替代真实用户态执行测试。

## 三、fork 与地址空间复制

### [PROMPT]

完成 `do_fork`、`copy_mm`、`copy_thread`、`dup_mmap` 与 `copy_range` 的协作，支持普通用户 fork 的独立页面复制，以及明确指定 CLONE_VM 时的地址空间共享。

保留现有 PCB、进程关系、调度和页表接口。特别检查部分复制失败的回滚，不把普通 fork 改成共享可写页面，也不把现有 share 参数当成写时复制实现。

### [RELY]

- PCB 包含 parent、cptr、optr、yptr、mm、pgdir、tf、context 和独立内核栈。
- `do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)` 返回子 PID 或负错误码。
- `copy_mm` 对没有用户 mm 的内核线程、CLONE_VM 和普通 fork 分别处理。
- `dup_mmap` 逐个复制 VMA，并以 share=0 调用 `copy_range`。
- `copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)` 操作页对齐用户区间；普通复制为有效源页分配新页并复制内容。
- `page_insert` 维护映射引用，`exit_mmap`、`put_pgdir`、`mm_destroy` 分层释放地址空间。

### [GUARANTEE]

成功时子进程具有完整 PCB、内核栈和执行现场，再被登记为可运行。父进程得到子 PID，子进程得到返回值零；普通 fork 的用户数据修改相互隔离。准备失败对象不进入全局进程关系和调度链。

### [SPECIFICATION]

**初始化：** 新 PCB 字段具有明确初值，退出码、等待状态和亲属指针不得含未初始化数据；检查进程数量限制。

**地址空间：** 无用户 mm 时不复制用户页；CLONE_VM 增加原 mm 引用；普通 fork 建立新 mm 与根页表，保留公共内核映射，复制 VMA、用户页内容和访问权限。未映射源页保持未映射。

**返回现场：** 子 TrapFrame 位于新内核栈，a0=0，用户 sp 与调用约定一致。context 首次进入 forkret，再通过 Trap 返回现场继续执行。父返回值由系统调用路径写回。

**发布顺序：** 资源与现场准备成功后，在本地中断保护下分配 PID、登记哈希和父子链、更新计数并唤醒。

**失败清理：** 未成功安装的新页由 copy_range 释放；已安装页和已复制区间由 copy_mm 的失败路径统一回收；do_fork 回收内核栈与 PCB。清理不得影响父进程映射，也不得重复释放。

**验证：** 用 exectest 的私有变量检查父子隔离；用 forktree 检查多层关系；用 forkoom 耗尽内存后回收全部孩子，再次 fork 并检查退出码 42。必须同时验证失败返回和恢复后可继续使用。

## 四、等待、退出、终止与调度

### [PROMPT]

完成进程生命周期的后半段，使用户进程能够等待孩子、保存退出结果、终止其他进程并安全回收资源。核对 do_wait、do_exit、do_kill、do_yield、wakeup_proc、schedule 和 Trap 返回检查之间的关系。

保留单核教学调度方式，不实现未要求的信号系统或多核调度。禁止在当前进程仍使用自己的内核栈时释放该栈。

### [RELY]

- 状态包括 UNINIT、RUNNABLE、SLEEPING、ZOMBIE。
- wait 的 pid=0 表示任意孩子，正数表示指定孩子；当前实现拒绝负 pid。
- WT_CHILD 带可中断等待标志，PF_EXITING 表示待退出请求。
- init 接管孤儿并负责回收；idle 和 init 不允许经普通 exit 结束。
- 时钟中断设置 need_resched；来自用户态的 Trap 在返回前检查退出和调度标志。
- mm 引用降到零后可释放用户空间；内核栈和 PCB 由等待者回收。

### [GUARANTEE]

wait 仅回收当前进程的孩子，退出码传递正确；exit 释放用户空间并变成僵尸，随后交出 CPU；kill 发出终止请求并按等待状态唤醒，不直接释放目标现场。所有用户后代退出后，init 能完成关系和内存检查。

### [SPECIFICATION]

**wait：** 写退出码前检查结果指针。存在匹配僵尸时读取退出码、注销关系、释放栈和 PCB；不存在匹配孩子时返回错误；存在但未退出时登记睡眠和 WT_CHILD 后调度。条件检查与睡眠登记处于同一临界区，恢复后重新检查条件并处理 PF_EXITING。

**exit：** 先切换到安全内核页表，解除 mm 引用，最后一个引用消失时清理用户资源。再设置僵尸状态与退出码，唤醒等待中的父进程。把所有孩子移交 init，已有僵尸也应通知相应等待者。当前栈和 PCB 暂不释放；调度出去后不应再次运行僵尸。

**页表清理：** 先撤销全部 VMA 的数据映射，再回收空的中间页表。释放前检查整张表是否为空，不能仅因为当前区间已清空就破坏其他区间的路径。

**kill 与 yield：** kill 拒绝无效目标及受保护的 idle/init，对可终止目标设置退出标志，唤醒可中断等待；yield 设置重调度需求，用户返回路径执行切换。时钟能使忙循环用户程序进入调度检查。

**调度：** 仅选择 RUNNABLE，循环扫描时跳过哨兵头，无普通候选时回退 idle。保存并恢复进入临界区前的中断状态，不在嵌套调用中提前开中断。

**验证：** exit 检查等待和退出码，spin 检查忙循环可被终止，waitkill 检查父进程被杀后的孤儿交接。最终核对只剩 idle/init、孩子链为空、进程链正确，以及物理页归属和堆对象使用量恢复。

## 五、构建、验证与结果整理

### [PROMPT]

在实际环境构建工程，依次执行默认用户程序、基础评分与额外用户程序检查。先解决首条构建错误，再解释测试结果。兼容性修改只作用于明确需要调整的位置，不删测试、不伪造输出、不把尚未运行的场景写成通过。

### [RELY]

本次已确认环境为 WSL2 Ubuntu 22.04.5 LTS、riscv64-unknown-elf-gcc 10.2.0、gdb-multiarch 12.1、QEMU 7.0.0 与 OpenSBI v1.0。运行副本使用 `-march=rv64imac` 兼容本次工具链，其他 ABI 参数保持原设置。

基础评分通过临时副本注入测试；额外脚本位于 `tools/check_user_programs.py`。无程序名运行曾在参数解析时出现 `invalid choice: []`，本次通过显式传入五个名称执行，不修改断言。

### [GUARANTEE]

输出实际执行命令、错误及处理方式、每项测试结果与适用范围。保留截图和原始日志，报告中的结论能对应到证据。开发参数与测试环境应能复现，不将单次测试推广为所有边界均正确。

### [SPECIFICATION]

**构建：** 核对工具版本；本次旧 GCC 无法识别原 `rv64imac_zicsr_zifencei` 写法，运行副本调整为 rv64imac 后清理重建。不把这一环境兼容处理说成内核算法修复。

**执行命令：**

```bash
make clean
make
make qemu
# 退出 QEMU 后继续
make grade
python3 tools/check_user_programs.py hello forktree waitkill exectest forkoom
```

**默认程序验收：** 出现 hello 输出、全部用户进程退出、内存检查通过及 K> 提示符。

**基础评分验收：** 查看各程序 result、output 和最终分数，不仅检查编译成功。

**额外测试验收：** 五个程序分别通过，并完成资源回收；日志保存于 obj/user-checks，脚本结束后恢复默认 hello 映像。

**失败处理：** 编译错误、参数解析错误、用户断言失败、内核 panic 和超时分别记录。testbss 的主动越界测试引发编译警告，应结合其测试目的与实际结果说明，不能删掉测试写入来消除警告。

**本次已取得的证据：** 默认 hello 运行及回收通过；基础评分为 130/130；额外五项全部通过。截图分别见 [默认程序](images/01-hello.jpg)、[基础评分](images/02-grade.jpg)、[额外测试](images/03-user-checks.jpg)。这些是实际验证结果，不代表写时复制、按需分页或多核机制已经实现。
