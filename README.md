# uCore Lab5：用户进程与系统调用

本分支存放 Lab5 代码，源码位于 `code/`。

主要内容包括用户程序加载与用户态返回、系统调用分发、进程创建、执行新程序、等待与退出，以及地址空间复制和资源回收。用户内存采用预先映射方式，普通 fork 复制用户页面。

## 构建环境

在 Linux 或 WSL Ubuntu 中使用 GNU Make、Python 3、`riscv64-unknown-elf-gcc`、`qemu-system-riscv64`、GDB 和 `bc`。GDB 可使用 `riscv64-unknown-elf-gdb` 或 `gdb-multiarch`；QEMU 通过默认 OpenSBI 启动内核。

## 编译与运行

```bash
git clone --branch lab5 --single-branch https://github.com/hhh714/OS2026-064.git
cd OS2026-064/code
make
make qemu
```

默认运行 `hello` 用户程序。程序结束并完成资源回收检查后进入 `K>` 内核监视器。退出 QEMU：先按 `Ctrl+A`，松开后按 `X`。

## 测试

```bash
make grade
python3 tools/check_user_programs.py
```

`make grade` 使用临时目录注入评分测试，检查用户态异常、系统调用和进程控制等功能。额外测试脚本依次运行 `hello`、`forktree`、`waitkill`、`exectest`、`forkoom`，检查程序执行和资源回收；结束后恢复默认的 `hello` 映像，日志保存在 `obj/user-checks/`。

运行指定程序：

```bash
make run-forktree
make run-exectest
make run-forkoom
make build-hello
```

切换测试程序会重新生成内核映像；需要恢复默认示例时运行 `make build-hello`。

## 调试

在第一个终端运行 `make debug`，然后在第二个终端进入同一 `code` 目录运行 `make gdb`。QEMU 启动时会暂停，等待 GDB 连接后继续执行。
