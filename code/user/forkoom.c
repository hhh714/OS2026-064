#include <ulib.h>
#include <stdio.h>
#include <error.h>

static int children[256];
/* The loader eagerly maps BSS. COW shares this 96 MiB payload, but each child
 * still needs its own page tables; at 128 MiB QEMU RAM, fork must exhaust memory
 * before the 256-child limit without relying on child writes or scheduler timing. */
static volatile unsigned char reservation[96 * 1024 * 1024];

int main(void)
{
    int count = 0, pid, code;
    reservation[0] = 0x5a; /* retain the BSS section under --gc-sections */
    assert(reservation[sizeof(reservation) - 1] == 0);
    while (count < 256) {
        pid = fork();
        if (pid == 0) {
            while (1) yield();
        }
        if (pid < 0) {
            assert(pid == -E_NO_MEM);
            break;
        }
        children[count++] = pid;
    }
    assert(count > 0 && count < 256);
    cprintf("forkoom: allocation failed cleanly after %d children.\n", count);
    for (int i = 0; i < count; i++)
        assert(kill(children[i]) == 0);
    for (int i = 0; i < count; i++)
        assert(waitpid(children[i], &code) == 0 && code == -E_KILLED);
    // 回收完毕后再次创建，验证内存不足没有留下半初始化的 PCB/页表。
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) exit(42);
    assert(waitpid(pid, &code) == 0 && code == 42);
    cprintf("forkoom pass.\n");
    return 0;
}
