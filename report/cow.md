# Lab5 Challenge：写时复制

普通 `fork` 为子进程建立独立的 mm、VMA 和页表，暂时共享用户物理页；第一次写入时才为写入方准备独占页面。父子进程仍然具有私有地址空间的语义。`CLONE_VM` 继续共享整个 mm，与这里的 COW 路径不同。

## 1. 接口与表示

| 位置 | 接口或标记 | 职责 |
| --- | --- | --- |
| `kern/mm/mmu.h` | `PTE_COW = 0x100` | 使用 PTE 第 8 位，区分暂时禁止写入的 COW 页与真正只读页 |
| `kern/mm/pmm.c` | `copy_range_cow(to, from, start, end)` | 共享用户物理页、增加引用、保护父子映射并同步 TLB |
| `kern/mm/vmm.c` | `dup_mmap(to, from)` | 复制 VMA 后调用 `copy_range_cow` |
| `kern/mm/vmm.c` | `cow_resolve(mm, addr)` | 校验 COW 写入并完成复制或原页恢复写权限 |
| `kern/mm/vmm.c` | `user_mem_check`、`copy_to_user` | 区分逻辑可写与当前 PTE 可写，安全完成内核到用户的写入 |
| `kern/trap/trap.c` | 用户 store page fault 分支 | 成功处理后重试原指令，其他错误进入进程退出路径 |
| `kern/process/proc.c` | `do_wait` | 经 `copy_to_user` 写退出码，成功后再回收孩子 |

本节的源码路径均相对于 `code/`。保留原 `copy_range(..., share)` 接口及其立即复制/显式共享语义，普通 `fork` 改用新增函数。对原可写页仅将 share 置真会保留共享可写映射，不能实现 COW 隔离。兼容已存在的 COW 源页时，立即复制所得的新页恢复 W 并清除 COW；显式共享则保留 COW 保护。

Sv39 的 RSW 字段留给主管态软件使用，硬件忽略其中的值；本实现选用其中一位记录 COW。CPU 仍依据 W 位触发写异常，软件再检查 COW 位决定能否修复。页表更新后使用 `sfence.vma` 同步本 hart 的地址翻译。参见 [RISC-V Supervisor-Level ISA](https://docs.riscv.org/reference/isa/v20260120/priv/supervisor.html)。

## 2. 页面状态与转换

下表描述普通 fork 路径中一个用户虚拟页的映射状态。`ref` 是对应物理页的映射引用数，不是 mm 的共享引用数；表中的有效用户页具有 V、U，保留原有 R/X 权限。

| 状态 | VMA 与 PTE | 物理页引用 | 允许的后续处理 |
| --- | --- | --- | --- |
| 私有可写 | `VM_WRITE`，`W=1, COW=0` | 通常为 1 | 用户直接写；普通 fork 后父子都转为 COW |
| 共享 COW | `VM_WRITE`，`R=1, W=0, COW=1` | 大于 1 | 读时共享；写入方复制整页并转为私有可写 |
| 独占 COW | `VM_WRITE`，`R=1, W=0, COW=1` | 等于 1 | 下次写入直接恢复 W 并清除 COW，无须分配 |
| 真正只读 | 不授予逻辑写权限，`W=0, COW=0` | 至少为 1 | fork 后可继续共享；写入必须失败 |
| 未映射 | 无有效用户叶子 PTE | 不持有该映射引用 | 保持未映射，访问按非法用户访问处理 |

```mermaid
stateDiagram-v2
    state "私有可写" as Private
    state "共享 COW" as Shared
    state "独占 COW" as Exclusive
    state "真正只读" as ReadOnly
    state "未映射" as Unmapped
    [*] --> Private: 装载可写页
    [*] --> ReadOnly: 装载只读页
    Private --> Shared: 普通 fork
    Shared --> Shared: 再次 fork，增加引用
    Shared --> Private: 当前映射写入，复制到新页
    Shared --> Exclusive: 其他映射释放，旧页 ref 降为 1
    Exclusive --> Private: 当前映射写入，原页恢复 W
    Exclusive --> Shared: 普通 fork
    ReadOnly --> ReadOnly: fork 共享，保持只读
    Private --> Unmapped: exit 或 exec
    Shared --> Unmapped: exit 或 exec
    Exclusive --> Unmapped: exit 或 exec
    ReadOnly --> Unmapped: exit 或 exec
```

图中的“共享 COW → 私有可写”只描述写入方。其他进程仍映射旧页；若旧页引用降到 1，其剩余映射成为独占 COW，不需要立即查找并修改另一进程的 PTE。每次撤销映射都减少一次物理页引用，只有引用归零才释放物理页。

## 3. fork 的共享与失败回滚

`dup_mmap` 先复制 VMA，再逐页处理源映射。未映射页不补页；真正只读的用户页共享原页并保持权限。原本可写的用户页在父子两侧清除 `PTE_W`、设置 `PTE_COW`；原本已是 COW 的页在嵌套 fork 中继续共享并保留标记。每多一个有效映射，物理页引用增加一次。

单页操作先成功安装子映射，再降低父映射的写权限并刷新父地址的 TLB。父进程不能带着旧的可写 TLB 翻译返回用户态，否则可能绕过首次写异常。子进程的 mm、内核栈和返回现场全部准备完毕后，`do_fork` 才登记并唤醒子进程。

内存不足可能发生在 VMA、根页表或中间页表分配阶段。已安装的子映射由 `copy_mm` 的失败路径统一撤销，随后释放页表和 mm；PCB 与内核栈由 `do_fork` 清理。失败对象不会进入可运行进程链。

已经降权的父 PTE 可以继续保留 COW。回滚撤销子引用后，如果父页只剩一个引用，下次写入走独占 COW 的恢复路径。这保留了父进程的数据和逻辑写权限，不需要在复杂的失败路径中逐项恢复父 PTE。回滚不得留下无引用物理页、错误引用数或共享可写映射。

## 4. 用户写异常

`cow_resolve(mm, addr)` 在本地中断保护下重新检查当前状态：地址属于有效用户区间；对应 VMA 覆盖该地址且允许写入；PTE 具有 V、U、R、COW，并且尚未设置 W。单有 COW 位并不足以授权写入。只读代码页、保护页、内核映射及普通未映射地址都不能通过这一检查。

| 条件 | 操作 | 成功后的引用与权限 |
| --- | --- | --- |
| `ref > 1` | 分配新页，复制旧页全部 4096 字节，再替换当前映射 | 新页引用为 1，旧页引用减 1；当前 PTE 设置 W、清除 COW |
| `ref == 1` | 在原页上恢复写权限 | PFN 和引用数不变；设置 W、清除 COW |
| 分配失败 | 返回内存不足 | 原 PFN、内容、PTE 权限和引用保持不变 |
| 校验失败 | 返回错误 | 不分配页面，不放宽权限 |

新页必须完整复制后才能替换 PTE。安装新页及原页权限提升都需要同步 TLB。成功后异常处理不增加 `epc`，`sret` 会重试原来的 store；这与 ecall 返回前必须增加 4 的处理不同。COW 分配失败时用户进程以 `-E_NO_MEM` 退出；非法访问以 `-E_KILLED` 退出。内核未预期的异常仍保留原有 panic 行为。

## 5. 内核向用户地址写入

COW 不只涉及用户 store。wait 要由内核把退出码写进用户缓冲区；直接向只读用户地址写会在内核触发异常，直接向旧物理页的内核映射写又可能绕过 COW，破坏其他进程的数据。

`user_mem_check(..., write=1)` 检查逻辑写权限：VMA 必须允许写，实际 PTE 可以是可写页，也可以是合法 COW 页。W 与 COW 同时设置、W 存在而 R 缺失等非法组合在整段检查时拒绝。该函数不分配、不复制页面，因此校验成功不代表调用者可以直接 `memcpy` 到用户地址。

`copy_to_user` 在同一本地中断保护区内完成以下步骤：

1. 检查完整目标范围，排除溢出、VMA 空洞、缺失映射、只读页、内核页和栈保护页。
2. 逐页处理范围中的 COW 映射，确保每一页都允许当前 mm 独立写入。
3. 再次查询当前 PTE，取得当前物理页的内核映射，按页内剩余长度分段复制。

重新查询不能省略：COW 分离已可能改变 PFN，分离前缓存的物理地址此时属于另一个映射。处理跨页数据时，不能假设相邻用户虚拟页对应连续物理页。

所有目标页准备成功后才复制数据。若后续页分离失败，前面已成功分离的页可以保持新映射，但尚未写入源数据；因此准备阶段失败不会写入部分目标数据，不保证页面身份全部回滚。

`do_wait` 睡眠恢复后重新核验用户结果范围，并通过这一接口传递退出码。复制失败时保留僵尸孩子及退出结果，不先注销关系或释放 PCB；调用方可在条件允许时重试。成功写回后才执行原有的进程回收。

## 6. Dirty COW 原理与教学复现边界

Dirty COW（CVE-2016-5195）是 Linux 私有只读映射的 COW 竞态，可让本地低权限用户改写本应只读的内容。参见 [漏洞说明](https://dirtycow.ninja/)。

旧 GUP 路径完成一次 COW 后会清除 `FOLL_WRITE`，重试被当成读取。若另一线程用 `madvise(MADV_DONTNEED)` 撤销私有副本，重试可能重新取得文件页缓存页，后续内核写入便落到错误对象。`/proc/self/mem` 是已公开的触发入口之一。参见 [漏洞项目的调用链分析](https://github.com/dirtycow/dirtycow.github.io/wiki/VulnerabilityDetails)。

Linux 的修复保留 `FOLL_WRITE`，另用 `FOLL_COW` 记录已完成 COW；跟随不可写 PTE 的特例要求 `FOLL_FORCE`、`FOLL_COW` 和当前 PTE 的 dirty 状态同时成立，避免沿用失效的“已完成 COW”判断。这里的 `FOLL_COW` 是 GUP 内部标志，不是本实验的 `PTE_COW`。参见 [Linux 修复提交 19be0ea](https://github.com/torvalds/linux/commit/19be0eaffa3ac7d8eb6784ad9bdbc7d67ed8e619)。

本实验没有文件后备 mmap、`madvise`、GUP 或 `/proc/self/mem`，不能直接运行或复现上述 Linux 漏洞。测试采用确定的“映射已改变，仍向旧物理地址写入”时序，说明需要重新校验的原因：

| 步骤 | 测试操作 | 应观察的对象 |
| --- | --- | --- |
| 1 | 父子共享旧页 P，测试保存 P 的内核映射地址 | 父子 PFN 相同，均为只读 COW |
| 2 | 对子进程执行 `cow_resolve`，使其改指新页 Q | 父映射 P，子映射 Q，内容相同 |
| 3 | 仅在测试中故意通过保存的 P 地址写入 | 父页被改写，子页 Q 不变，证明旧地址已不代表子页 |
| 4 | 恢复测试数据，经生产接口 `copy_to_user` 向子进程写入 | 重新查询后写入 Q，父页 P 保持原值 |

本组调用安全接口时，子页已经完成分离，验证的是旧地址指向错误对象的风险，以及按当前映射选取写入目标。`copy_to_user` 在自身内部完成 COW 分离后是否重新查询 PTE，由第 7 节的嵌套 fork 与跨页复制测试另行覆盖。

该测试只在隔离的测试内核中执行，错误写入代码不进入正常内核路径。它不包含真实并发竞态、文件改写或权限提升，也不构成 Linux Dirty COW 利用程序。

## 7. 运行与验证

2026 年 12 月 2 日验证使用 WSL Ubuntu 24.04.4 LTS、`riscv64-unknown-elf-gcc` 13.2.0、QEMU 8.2.2、Python 3.12.3、GNU Make 4.3 和 GDB 15.1。Makefile 自动为该编译器选择 `rv64imac_zicsr_zifencei`，QEMU 使用单 hart、128 MiB 内存。在 Linux/WSL 中进入 `code/` 后执行：

```bash
python3 tools/check_cow.py
python3 tools/check_user_programs.py
make grade
```

`check_cow.py` 在临时工程中注入内核断言，可直接检查 PFN、PTE、引用计数与失败分支；默认日志为 `obj/cow-checks/cow-build.log` 和 `obj/cow-checks/cow.log`。用户态 `cowtest` 经真实 fork 和 store 检查异常重试、数据隔离及 wait 写回，用户程序日志保存在 `obj/user-checks/`。普通用户程序回归和基础评分用于核对 COW 对现有装载、进程控制与资源回收行为的影响。

2026 年 12 月 2 日的内核专项包含以下八组，均已通过。测试代码位于 `tools/test_cow.c`；每组清理后都检查 `nr_free_pages()+kmalloc_pages()` 与 `kallocated()` 恢复到进入该组前的值。

| 组别 | 实际断言 |
| --- | --- |
| 共享与旧复制接口 | fork 后 PFN 相同、引用为 2、父子均为 COW；旧接口立即复制 COW 源页时得到独立可写页，显式共享保留 COW |
| 嵌套 fork 与页隔离 | 三个 mm 共享三页；只分离指定页，未写页继续共享；跨页写仅改变目标 mm；真正只读的可执行页保持保护 |
| 非法 PTE 预检 | 拒绝 W/COW 同时存在及 W 无 R；非法页位于跨页目标的后半段时，前页数据也未写入 |
| 用户目标边界 | 拒绝 U=0、栈保护页、缺失 PTE、VMA 外地址、用户上界及地址长度溢出；正常栈页可写 |
| 分配失败、重试与独占恢复 | 暂时持有全部空闲页，验证分离失败不改原 PTE、内容和引用；释放一页可重试；零空闲页时 ref=1 仍可原页恢复 W |
| 跨页复制 OOM | 仅留一页使第一目标页分离成功、第二页失败；两页均未写入新数据；再释放一页后整段重试成功 |
| 部分 fork 清理 | 子页表仅能映射第一段，下一段分配失败；清理后引用恢复，父数据不变，父独占 COW 页无需分配即可恢复 |
| 旧物理地址教学模型 | 分离后故意写旧地址会改变父页；恢复数据后经 `copy_to_user` 写入只改变子页，核对当前映射和引用 |

作为对照，引入 COW 前的立即复制实现实际在 `get_page(child->pgdir, UTEXT, NULL) == original` 断言处失败，因此首组能区分“值隔离正确”与“确实共享物理页”。当前八组通过后，日志继续出现 `check_cow() succeeded.`、`hello pass.`、`init check memory pass.` 并进入 `K>`。

用户态 `cowtest` 的实际构造如下：

| 场景 | 可观察结果 |
| --- | --- |
| 四页数据与嵌套 fork | 子进程和孙进程分别写四页的首尾字节，逐级 wait 后各自仍保留自己的值 |
| 父进程立即写入 | 连续八轮 fork 后父进程立刻改写，子进程仍读到 fork 时的值，再写自己的值 |
| wait 的 COW 写回 | 单独页保存初值；观察进程始终核对初值，父进程把另一个孩子的退出码 57 写入该页，再让出 CPU 16 次，观察进程仍可正常被终止和回收 |
| 真正只读代码页 | 子进程尝试写 `main` 所在页，被以 `-E_KILLED` 结束，父进程继续完成测试 |

`forkoom` 保留“创建数大于 0 且小于 256”“失败为 `-E_NO_MEM`”“回收全部孩子后再次 fork 并取得退出码 42”等断言。由于 COW 减少了每个孩子的数据页开销，测试增加 96 MiB 预映射 BSS，在 128 MiB QEMU 内存下由各孩子仍需独立分配的页表等资源形成压力。本次在 118 个孩子后返回 ENOMEM，随后回收与恢复创建均通过；118 是本次观测值，不是测试的固定成功条件。

| 验证层次 | 核验内容 | 结果 |
| --- | --- | --- |
| COW 内核断言 | 上述八组与随后 hello 启动、退出回收 | 2026-12-02 全部通过 |
| COW 用户态程序 | 上述四种场景，最后输出 `cowtest pass.` | 2026-12-02 通过并完成资源回收 |
| 现有程序回归 | hello、forktree、waitkill、exectest、forkoom 与资源回收 | 2026-12-02 五项通过；默认列表连同 cowtest 共六项通过 |
| 基础评分 | 13 个程序的 result/output 检查 | 2026-12-02 COW 版本全部 OK，130/130 |

当前 `check_user_programs.py` 不带程序名即可运行全部六项，日志均包含全部用户进程退出、`init check memory pass.` 和 `K>`，结束后恢复 hello 映像。

同日追加旧工具链实测：将 GitHub `lab5` 分支的 `9f1017f` 源码放入 WSL 中隔离的 Ubuntu 22.04.5 用户空间，使用实际 GCC 10.2.0、Binutils 2.35.1、GDB 12.1、Python 3.10.12、Make 4.3，以及由官方签名源码构建的 QEMU 7.0.0（内置 OpenSBI 1.0）。Makefile 自动选择 `rv64imac`，没有手动修改编译参数。

该环境中，整数与指针转换、函数指针类型、隐式函数声明和返回类型均按编译错误检查，构建通过；八组内核 COW 测试、默认六项用户程序测试和基础评分 130/130 全部通过。`forkoom` 同样在 118 个孩子后返回 ENOMEM，清理后再次创建成功。另实际运行 `make debug` 与 `make gdb`，在 `kern_init` 停住、读取 PC 与调用栈并正常脱离。`testbss` 主动越界产生的数组边界警告保留，不作为类型检查失败，也不删除对应测试。

这是独立环境中的旧版二进制实测，替代了先前仅用 GCC 13 包装器验证 ISA 回退分支的有限证据；它不代表已远程检查每位成员的本地文件与安装状态。

基础版本 2026 年 11 月 30 日的截图保留在 [实验报告](report.md)；该历史结果不替代本节的 COW 验证。

## 8. 适用范围

当前运行环境为单 hart，内核不在任意位置抢占调度。COW 的 PTE、引用计数操作和内核复制使用本地中断保护，与这一模型一致。扩展到多核需要跨核锁、引用计数同步和远端 TLB shootdown，单纯关本地中断不足以满足这些要求。

测试分别覆盖了 `cow_resolve`/`copy_to_user` 的 OOM 与重试，以及真实 wait 向共享 COW 页写回。尚未通过用户态故障注入直接触发“store COW 分配失败后以 ENOMEM 退出”，也未直接触发“wait 写回 OOM 后重试回收同一僵尸”；这两条失败出口依据代码核对，不能由上述分开的测试推定为已完成端到端验证。`CLONE_VM` 保留原共享 mm 路径，本次没有新增对应的用户调用测试。

本实现处理预先映射的 4 KiB 用户页，没有增加合法缺页分配、页面换出、文件后备映射、共享文件页写回或 Linux GUP 语义。对于这些扩展，VMA 权限、映射生存期和内核写入目标仍需重新定义并验证。
