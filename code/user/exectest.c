#include <ulib.h>
#include <stdio.h>
#include <string.h>
#include <elf.h>
#include <error.h>

// 一个最小的用户 ELF：取得自己的 PID，然后把 PID 作为退出码。
static struct {
    struct elfhdr elf;
    struct proghdr ph;
    uint32_t code[5];
} image = {
    .elf = {
        .e_magic = ELF_MAGIC, .e_elf = {2, 1, 1},
        .e_type = 2, .e_machine = 243, .e_version = 1,
        .e_entry = 0x800000, .e_phoff = sizeof(struct elfhdr),
        .e_ehsize = sizeof(struct elfhdr),
        .e_phentsize = sizeof(struct proghdr), .e_phnum = 1,
    },
    .ph = {
        .p_type = ELF_PT_LOAD, .p_flags = ELF_PF_R | ELF_PF_X,
        .p_offset = sizeof(struct elfhdr) + sizeof(struct proghdr),
        .p_va = 0x800000, .p_filesz = 5 * sizeof(uint32_t), .p_memsz = 4096,
        .p_align = 1,
    },
    .code = {0x01200513, 0x00000073, 0x00050593, 0x00100513, 0x00000073},
};

static volatile int private_value = 7;

int main(void)
{
    int code, pid;
    assert(exec("bad-pointer", (unsigned char *)0, sizeof(image)) == -E_INVAL);
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        private_value = 99;
        exec("tiny-elf", (unsigned char *)&image, sizeof(image));
        panic("successful exec returned to the old program");
    }
    assert(waitpid(pid, &code) == 0 && code == pid);
    assert(private_value == 7);

    // 非法 ELF 在销毁旧映像后装载失败，应退出子进程，且不泄漏资源。
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        image.elf.e_magic = 0;
        exec("invalid-elf", (unsigned char *)&image, sizeof(image));
        panic("invalid exec resumed the discarded program");
    }
    assert(waitpid(pid, &code) == 0 && code == -E_INVAL_ELF);

    // 用户态确实不能读高地址内核映射，也不能改写自己的只读代码页。
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        private_value = *(volatile int *)0xffffffffc0200000UL;
        panic("kernel memory was readable from user mode");
    }
    assert(waitpid(pid, &code) == 0 && code == -E_KILLED);
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        *(volatile uint32_t *)(uintptr_t)&main = 0;
        panic("user text was writable");
    }
    assert(waitpid(pid, &code) == 0 && code == -E_KILLED);
    cprintf("exectest pass.\n");
    return 0;
}
