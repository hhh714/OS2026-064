#include <ulib.h>
#include <stdio.h>
#include <error.h>

#define PAGE_SIZE 4096

static volatile unsigned char data[4 * PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
/* Keep wait's destination off the stack and on its own untouched COW page. */
static volatile int wait_slot[PAGE_SIZE / sizeof(int)] __attribute__((aligned(PAGE_SIZE)));

static void fill_pages(unsigned char value)
{
    for (int i = 0; i < 4; i++) {
        data[i * PAGE_SIZE] = value + i;
        data[(i + 1) * PAGE_SIZE - 1] = value + 0x10 + i;
    }
}

static void check_pages(unsigned char value)
{
    for (int i = 0; i < 4; i++) {
        assert(data[i * PAGE_SIZE] == value + i);
        assert(data[(i + 1) * PAGE_SIZE - 1] == value + 0x10 + i);
    }
}

int main(void)
{
    int pid, code;
    fill_pages(0x20);
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        check_pages(0x20);
        fill_pages(0x50);
        int grandchild = fork();
        assert(grandchild >= 0);
        if (grandchild == 0) {
            check_pages(0x50);
            fill_pages(0x80);
            check_pages(0x80);
            exit(17);
        }
        assert(waitpid(grandchild, &code) == 0 && code == 17);
        check_pages(0x50);
        exit(23);
    }
    assert(waitpid(pid, &code) == 0 && code == 23);
    check_pages(0x20);

    /* Parent stores immediately after each fork; the child retains its snapshot. */
    for (int round = 0; round < 8; round++) {
        data[0] = 0x10 + round;
        pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            assert(data[0] == 0x10 + round);
            data[0] = 0x70 + round;
            exit(30 + round);
        }
        data[0] = 0xa0 + round;
        assert(waitpid(pid, &code) == 0 && code == 30 + round);
        assert(data[0] == 0xa0 + round);
    }
    cprintf("cowtest: parent/child and nested multi-page isolation pass.\n");

    wait_slot[0] = 0x12345678;
    int observer = fork();
    assert(observer >= 0);
    if (observer == 0) {
        while (1) {
            assert(wait_slot[0] == 0x12345678);
            yield();
        }
    }
    pid = fork();
    assert(pid >= 0);
    if (pid == 0) exit(57);
    /* The observer stays alive and maps the old page throughout this copyout. */
    assert(waitpid(pid, (int *)&wait_slot[0]) == 0);
    assert(wait_slot[0] == 57);
    for (int i = 0; i < 16; i++) yield();
    assert(kill(observer) == 0);
    assert(waitpid(observer, &code) == 0 && code == -E_KILLED);
    cprintf("cowtest: wait copyout to untouched COW page pass.\n");

    pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        *(volatile unsigned char *)(uintptr_t)&main = 0;
        panic("COW incorrectly made read-only text writable");
    }
    assert(waitpid(pid, &code) == 0 && code == -E_KILLED);
    cprintf("cowtest: read-only text protection pass.\n");
    cprintf("cowtest pass.\n");
    return 0;
}
