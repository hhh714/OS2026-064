# uCore Lab5：用户进程与系统调用

本分支存放 Lab5 代码，源码位于 `code/`。

主要内容包括用户程序加载与用户态返回、系统调用分发、进程创建、执行新程序、等待与退出，以及地址空间复制和资源回收。用户内存采用预先映射方式；普通 fork 使用写时复制（COW），先共享物理页，写入时再分离。

实验报告见 [report/report.md](report/report.md)，COW 的页状态转换、内核写回、失败处理及 Dirty COW 分析见 [report/cow.md](report/cow.md)。

## 构建环境

在 Linux 或 WSL Ubuntu 中使用 GNU Make、Python 3、`riscv64-unknown-elf-gcc`、`qemu-system-riscv64`、GDB 和 `bc`。GDB 可使用 `riscv64-unknown-elf-gdb` 或 `gdb-multiarch`；QEMU 通过默认 OpenSBI 启动内核。

Makefile 自动探测编译器是否接受 `rv64imac_zicsr_zifencei`，不接受时选择 `rv64imac`；需要指定 ISA 时可通过 `RISCV_ARCH` 覆盖。

2026 年 12 月 2 日，当前 COW 代码在以下两套工具链中实际编译、运行通过：

| Ubuntu 用户空间 | RISC-V GCC | QEMU / OpenSBI | GDB | Python |
| --- | --- | --- | --- | --- |
| 24.04.4（WSL） | 13.2.0 | 8.2.2 / 1.3 | 15.1 | 3.12.3 |
| 22.04.5（WSL 中的隔离环境） | 10.2.0 | 7.0.0 / 1.0 | 12.1 | 3.10.12 |

两套环境均通过基础评分 130/130、八组 COW 内核检查和六项用户程序回归。旧版环境还验证了 `make debug` 与 `make gdb` 的连接、断点及寄存器查看。具体测试范围见 [COW 验证](report/cow.md#7-运行与验证)。

## 编译与运行

```bash
git clone --branch lab5 --single-branch https://github.com/hhh714/OS2026-064.git
cd OS2026-064/code
make
make qemu
```

默认运行 `hello` 用户程序。程序结束并完成资源回收检查后进入 `K>` 内核监视器。退出 QEMU：先按 `Ctrl+A`，松开后按 `X`。

已有仓库可在仓库根目录更新 `lab5` 分支，再清理旧的编译产物：

```bash
git switch lab5
git pull --ff-only origin lab5
cd code
make clean
make
```

更新源码或切换编译器后先执行 `make clean`，避免沿用旧工具链生成的目标文件。

## 测试

```bash
make grade
python3 tools/check_user_programs.py
python3 tools/check_cow.py
```

`make grade` 使用临时目录注入评分测试，检查用户态异常、系统调用和进程控制等功能。额外测试脚本依次运行 `hello`、`forktree`、`waitkill`、`exectest`、`cowtest`、`forkoom`，检查程序执行和资源回收；结束后恢复默认的 `hello` 映像，日志保存在 `obj/user-checks/`。`check_cow.py` 在临时副本注入内核断言，直接核验物理页共享、权限、引用、失败回滚和内核写入路径，覆盖范围见 COW 文档。

运行指定程序：

```bash
make run-forktree
make run-exectest
make run-forkoom
make run-cowtest
make build-hello
```

切换测试程序会重新生成内核映像；需要恢复默认示例时运行 `make build-hello`。

## 调试

在第一个终端运行 `make debug`，然后在第二个终端进入同一 `code` 目录运行 `make gdb`。QEMU 启动时会暂停，等待 GDB 连接后继续执行。
