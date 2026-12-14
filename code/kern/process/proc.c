#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <kmonitor.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void switch_to(struct context *from, struct context *to);

//lab4/lab5 function2：新增的退出码、等待状态和亲属指针也必须从零开始。
static struct proc_struct *alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(*proc));
    if (proc != NULL)
    {
        memset(proc, 0, sizeof(*proc));
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->pgdir = boot_pgdir_pa;
        list_init(&proc->list_link);
        list_init(&proc->hash_link);
        //lab6 function1-1 2414137：PCB 清零后还要把链表节点初始化为自环。
        proc->rq = NULL;
        list_init(&proc->run_link);
        proc->time_slice = 0;
        skew_heap_init(&proc->lab6_run_pool);
        proc->lab6_stride = 0;
        proc->lab6_priority = 1;
        proc->sched_expected_ticks = 1;
    }
    return proc;
}

static int init_main(void *arg);

//lab4：更新当前进程及 Sv39 页表，再交换保存在 PCB 中的寄存器现场。
void proc_run(struct proc_struct *proc)
{
    if (proc != current)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        lsatp(proc->pgdir);
        flush_tlb();
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}

void cpu_idle(void)
{
    while (1)
        if (current->need_resched)
            schedule();
}


// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    size_t len = strlen(name);
    if (len > PROC_NAME_LEN) len = PROC_NAME_LEN;
    return memcpy(proc->name, name, len);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}






// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}

//lab5 function2：内核线程仍从 S 态开始，允许内核访问经过检查的用户页面。
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(tf));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE | SSTATUS_SUM)
                & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3：内核线程没有用户 mm；普通 fork 复制，CLONE_VM 显式共享。
static int copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *oldmm = current->mm, *mm;
    if (oldmm == NULL)
        return 0;
    if (clone_flags & CLONE_VM)
    {
        mm = oldmm;
    }
    else
    {
        int ret = -E_NO_MEM;
        if ((mm = mm_create()) == NULL)
            return ret;
        if ((ret = setup_pgdir(mm)) != 0)
            goto fail_mm;
        lock_mm(oldmm);
        ret = dup_mmap(mm, oldmm);
        unlock_mm(oldmm);
        if (ret != 0)
        {
            exit_mmap(mm);
            put_pgdir(mm);
        fail_mm:
            mm_destroy(mm);
            return ret;
        }
    }
    mm_count_inc(mm);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}

//lab4：中断帧在新内核栈中，context 只负责先进入 forkret 恢复入口。
static void copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    proc->tf = (struct trapframe *)(proc->kstack + KSTACKSIZE - sizeof(*tf));
    *proc->tf = *tf;
    proc->tf->gpr.a0 = 0; // 子进程看到 fork 返回 0。
    proc->tf->gpr.sp = stack != 0 ? stack : (uintptr_t)proc->tf;
    proc->context.ra = (uintptr_t)forkret;
    proc->context.sp = (uintptr_t)proc->tf;
}

//lab5 function3：完整准备好子进程后，才接入进程树并置为可运行。
int do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (nr_process >= MAX_PROCESS)
        return -E_NO_FREE_PROC;
    int ret = -E_NO_MEM;
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
        return ret;
    proc->parent = current;
    // fork 继承调度权重；子进程仍可通过系统调用设置自己的优先级。
    proc->lab6_priority = current->lab6_priority;
    if ((ret = setup_kstack(proc)) != 0)
        goto fail_proc;
    if ((ret = copy_mm(clone_flags, proc)) != 0)
        goto fail_stack;
    copy_thread(proc, stack, tf);
    bool intr_flag;
    local_intr_save(intr_flag);
    proc->pid = get_pid();
    hash_proc(proc);
    set_links(proc);
    wakeup_proc(proc);
    local_intr_restore(intr_flag);
    return proc->pid;

fail_stack:
    put_kstack(proc);
fail_proc:
    kfree(proc);
    return ret;
}

//lab5 function2：加载 ELF 段，清零 BSS，提前映射用户栈（最低一页作保护页）。
static int load_icode(unsigned char *binary, size_t size)
{
    if (size < sizeof(struct elfhdr))
        return -E_INVAL_ELF;
    struct elfhdr *elf = (struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC || elf->e_elf[0] != 2 || elf->e_elf[1] != 1 ||
        elf->e_machine != 243 || elf->e_phentsize != sizeof(struct proghdr) ||
        elf->e_phoff > size || elf->e_phnum > (size - elf->e_phoff) / sizeof(struct proghdr))
        return -E_INVAL_ELF;

    int ret = -E_NO_MEM;
    struct mm_struct *mm = mm_create();
    if (mm == NULL)
        return ret;
    if ((ret = setup_pgdir(mm)) != 0)
        goto fail_mm;
    for (size_t i = 0; i < elf->e_phnum; i++)
    {
        struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff) + i;
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0)
            continue;
        ret = -E_INVAL_ELF;
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
            ph->p_filesz > size - ph->p_offset || ph->p_va < USERBASE ||
            ph->p_va >= USERTOP || ph->p_memsz > USERTOP - ph->p_va)
            goto fail_mmap;
        uint32_t flags = 0, perm = PTE_U;
        if (ph->p_flags & ELF_PF_R) { flags |= VM_READ; perm |= PTE_R; }
        if (ph->p_flags & ELF_PF_W) { flags |= VM_WRITE | VM_READ; perm |= PTE_W | PTE_R; }
        if (ph->p_flags & ELF_PF_X) { flags |= VM_EXEC; perm |= PTE_X; }
        if (flags == 0)
            goto fail_mmap;
        if ((ret = mm_map(mm, ph->p_va, ph->p_memsz, flags, NULL)) != 0)
            goto fail_mmap;
        uintptr_t end = ph->p_va + ph->p_memsz;
        uintptr_t file_end = ph->p_va + ph->p_filesz;
        for (uintptr_t va = ROUNDDOWN(ph->p_va, PGSIZE); va < end; va += PGSIZE)
        {
            struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm);
            if (page == NULL) { ret = -E_NO_MEM; goto fail_mmap; }
            void *kva = page2kva(page);
            memset(kva, 0, PGSIZE);
            uintptr_t first = va > ph->p_va ? va : ph->p_va;
            uintptr_t last = va + PGSIZE < file_end ? va + PGSIZE : file_end;
            if (first < last)
                memcpy((char *)kva + first - va,
                       binary + ph->p_offset + first - ph->p_va, last - first);
        }
    }
    struct vma_struct *entry = find_vma(mm, elf->e_entry);
    if (entry == NULL || !(entry->vm_flags & VM_EXEC))
    {
        ret = -E_INVAL_ELF;
        goto fail_mmap;
    }
    if ((ret = mm_map(mm, USTACKTOP - USTACKSIZE, USTACKSIZE,
                      VM_READ | VM_WRITE | VM_STACK, NULL)) != 0)
        goto fail_mmap;
    for (uintptr_t va = USTACKTOP - USTACKSIZE + PGSIZE; va < USTACKTOP; va += PGSIZE)
    {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, PTE_U | PTE_R | PTE_W);
        if (page == NULL) { ret = -E_NO_MEM; goto fail_mmap; }
        memset(page2kva(page), 0, PGSIZE);
    }

    mm_count_inc(mm);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    lsatp(current->pgdir);
    flush_tlb();
    asm volatile("fence.i" ::: "memory");
    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(*tf));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf->e_entry;
    // SPP=0 返回 U 态；SPIE=1 使 sret 后开启中断，内核访问用户内存需要 SUM。
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE | SSTATUS_SUM)
                 & ~(SSTATUS_SPP | SSTATUS_SIE);
    return 0;

fail_mmap:
    exit_mmap(mm);
    put_pgdir(mm);
fail_mm:
    mm_destroy(mm);
    return ret;
}

int do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *oldmm = current->mm;
    if (name == NULL || len == 0 || binary == NULL || size < sizeof(struct elfhdr) ||
        !user_mem_check(oldmm, (uintptr_t)name, len, 0) ||
        !user_mem_check(oldmm, (uintptr_t)binary, size, 0))
        return -E_INVAL;
    char local_name[PROC_NAME_LEN + 1] = {0};
    memcpy(local_name, name, len < PROC_NAME_LEN ? len : PROC_NAME_LEN);
    unsigned char *image = binary;
    if (oldmm != NULL)
    {
        // 用户传来的映像可能位于即将销毁的旧地址空间，先保存到内核缓冲区。
        if (size > (PGSIZE << KMALLOC_MAX_ORDER))
            return -E_TOO_BIG;
        if ((image = kmalloc(size)) == NULL)
            return -E_NO_MEM;
        memcpy(image, binary, size);
    }
    lsatp(boot_pgdir_pa);
    flush_tlb();
    current->pgdir = boot_pgdir_pa;
    current->mm = NULL;
    if (oldmm != NULL && mm_count_dec(oldmm) == 0)
    {
        exit_mmap(oldmm);
        put_pgdir(oldmm);
        mm_destroy(oldmm);
    }
    int ret = load_icode(image, size);
    if (oldmm != NULL)
        kfree(image);
    if (ret != 0)
        do_exit(ret); // 旧程序已经被替换，不能返回到旧的用户指令继续执行。
    set_proc_name(current, local_name);
    return ret;
}

static int kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0)
        return ret;
    // 从内核启动用户程序没有现成的 ecall 返回路径，主动复用中断返回汇编。
    intr_disable();
    forkrets(current->tf);
    panic("kernel_execve returned after entering user mode\n");
}

//lab5 function2：睡眠和父子关系检查放在同一临界区，避免错过退出唤醒。
int do_wait(int pid, int *code_store)
{
    if (pid < 0)
        return -E_BAD_PROC;
    if (code_store != NULL &&
        !user_mem_check(current->mm, (uintptr_t)code_store, sizeof(*code_store), 1))
        return -E_INVAL;
    while (1)
    {
        bool intr_flag, has_child = 0;
        struct proc_struct *child;
        local_intr_save(intr_flag);
        for (child = current->cptr; child != NULL; child = child->optr)
        {
            if (pid != 0 && child->pid != pid)
                continue;
            has_child = 1;
            if (child->state == PROC_ZOMBIE)
                break;
        }
        if (child != NULL)
        {
            if (code_store != NULL)
                *code_store = child->exit_code;
            unhash_proc(child);
            remove_links(child);
            put_kstack(child);
            kfree(child);
            local_intr_restore(intr_flag);
            return 0;
        }
        if (!has_child)
        {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
        local_intr_restore(intr_flag);
        if (current->flags & PF_EXITING)
            do_exit(-E_KILLED);
    }
}

//lab5 function4：先释放用户空间，内核栈和 PCB 留到父进程 wait 时再回收。
int do_exit(int error_code)
{
    if (current == idleproc || current == initproc)
        panic("idle/init must not exit\n");
    struct mm_struct *mm = current->mm;
    lsatp(boot_pgdir_pa);
    flush_tlb();
    current->pgdir = boot_pgdir_pa;
    current->mm = NULL;
    if (mm != NULL && mm_count_dec(mm) == 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
    }
    bool intr_flag;
    local_intr_save(intr_flag);
    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;
    if (current->parent->wait_state == WT_CHILD)
        wakeup_proc(current->parent);
    // 当前进程的孩子交给 init 接管，已经退出的孩子也必须有人回收。
    while (current->cptr != NULL)
    {
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        if (current->cptr != NULL) current->cptr->yptr = NULL;
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL) child->optr->yptr = child;
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE && initproc->wait_state == WT_CHILD)
            wakeup_proc(initproc);
    }
    local_intr_restore(intr_flag);
    schedule();
    panic("zombie process resumed\n");
}

int do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

int do_kill(int pid)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    struct proc_struct *proc = find_proc(pid);
    int ret = -E_INVAL;
    if (proc != NULL && proc != idleproc && proc != initproc)
    {
        ret = -E_KILLED;
        if (!(proc->flags & PF_EXITING) && proc->state != PROC_ZOMBIE)
        {
            proc->flags |= PF_EXITING;
            if (proc->wait_state & WT_INTERRUPTED)
                wakeup_proc(proc);
            ret = 0;
        }
    }
    local_intr_restore(intr_flag);
    return ret;
}


#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


//lab5 function2：选择已经链接进内核镜像的用户 ELF。
static int user_main(void *arg)
{
#ifdef TEST
    KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    KERNEL_EXECVE(priority);
#endif
    panic("user_main: exec failed\n");
}

static int init_main(void *arg)
{
    size_t free_store = nr_free_pages() + kmalloc_pages();
    size_t allocated_store = kallocated();
    int pid = kernel_thread(user_main, NULL, 0);
    assert(pid > 0);
    int ret;
    while ((ret = do_wait(0, NULL)) == 0)
        ;
    assert(ret == -E_BAD_PROC);
    cprintf("all user-mode processes have quit.\n");
    assert(nr_process == 2 && initproc->cptr == NULL);
    assert(list_next(&proc_list) == &initproc->list_link);
    assert(list_prev(&proc_list) == &initproc->list_link);
    // SLOB 会缓存空闲块：分别核对物理页归属和仍在使用的堆对象大小。
    assert(nr_free_pages() + kmalloc_pages() == free_store);
    assert(kallocated() == allocated_store);
    cprintf("init check memory pass.\n");
    kmonitor(NULL);
    return 0;
}

//lab4：idle 复用启动现场，init 负责启动并回收后续用户进程。
void proc_init(void)
{
    list_init(&proc_list);
    for (size_t i = 0; i < HASH_LIST_SIZE; i++)
        list_init(hash_list + i);
    idleproc = alloc_proc();
    assert(idleproc != NULL);
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;
    int pid = kernel_thread(init_main, NULL, 0);
    assert(pid == 1);
    initproc = find_proc(pid);
    assert(initproc != NULL);
    set_proc_name(initproc, "init");
}




// lab6：优先级数值越大，Stride/CFS 分到的 CPU 份额越多。
void lab6_set_priority(uint32_t priority)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    current->lab6_priority = priority == 0 ? 1 : priority;
    sched_priority_changed(current);
    cprintf("set priority to %u\n", current->lab6_priority);
    local_intr_restore(intr_flag);
}
