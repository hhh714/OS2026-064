#include <default_pmm.h>
#include <defs.h>
#include <error.h>
#include <kmalloc.h>
#include <memlayout.h>
#include <mmu.h>
#include <pmm.h>
#include <sbi.h>
#include <dtb.h>
#include <stdio.h>
#include <string.h>
#include <sync.h>
#include <vmm.h>
#include <riscv.h>

// virtual address of physical page array
struct Page *pages;
// amount of physical memory (in pages)
size_t npage = 0;
// The kernel image is mapped at VA=KERNBASE and PA=info.base
uint_t va_pa_offset;
// memory starts at 0x80000000 in RISC-V
const size_t nbase = DRAM_BASE / PGSIZE;

// virtual address of boot-time page directory
pde_t *boot_pgdir_va = NULL;
// physical address of boot-time page directory
uintptr_t boot_pgdir_pa;

// physical memory management
const struct pmm_manager *pmm_manager;

static void check_alloc_page(void);
static void check_pgdir(void);
static void check_boot_pgdir(void);

// init_pmm_manager - initialize a pmm_manager instance
static void init_pmm_manager(void)
{
    pmm_manager = &default_pmm_manager;
    cprintf("memory management: %s\n", pmm_manager->name);
    pmm_manager->init();
}

// init_memmap - call pmm->init_memmap to build Page struct for free memory
static void init_memmap(struct Page *base, size_t n)
{
    pmm_manager->init_memmap(base, n);
}

// alloc_pages - call pmm->alloc_pages to allocate a continuous n*PAGESIZE
// memory
struct Page *alloc_pages(size_t n)
{
    struct Page *page = NULL;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        page = pmm_manager->alloc_pages(n);
    }
    local_intr_restore(intr_flag);
    return page;
}

// free_pages - call pmm->free_pages to free a continuous n*PAGESIZE memory
void free_pages(struct Page *base, size_t n)
{
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        pmm_manager->free_pages(base, n);
    }
    local_intr_restore(intr_flag);
}

// nr_free_pages - call pmm->nr_free_pages to get the size (nr*PAGESIZE)
// of current free memory
size_t nr_free_pages(void)
{
    size_t ret;
    bool intr_flag;
    local_intr_save(intr_flag);
    {
        ret = pmm_manager->nr_free_pages();
    }
    local_intr_restore(intr_flag);
    return ret;
}

//lab2 物理内存初始化。
// Lab2：先保留内核和 Page 数组占用的内存，再把剩余物理页交给分配器。
static void page_init(void)
{
    extern char end[];
    uintptr_t membase = get_memory_base();
    uintptr_t memsize = get_memory_size();
    assert(membase == DRAM_BASE && memsize > 0);

    va_pa_offset = PHYSICAL_MEMORY_OFFSET;
    uintptr_t maxpa = membase + memsize;
    if (maxpa > KERNTOP - va_pa_offset)
    {
        maxpa = KERNTOP - va_pa_offset;
    }
    maxpa = ROUNDDOWN(maxpa, PGSIZE);
    npage = maxpa / PGSIZE;
    pages = (struct Page *)ROUNDUP((uintptr_t)end, PGSIZE);
    uintptr_t freemem = ROUNDUP(PADDR(pages + npage - nbase), PGSIZE);
    assert(freemem < maxpa);

    for (size_t i = 0; i < npage - nbase; i++)
    {
        memset(&pages[i], 0, sizeof(struct Page));
        SetPageReserved(&pages[i]);
    }
    init_memmap(pa2page(freemem), (maxpa - freemem) / PGSIZE);
    cprintf("physical memory: [0x%016lx, 0x%016lx), free pages: %lu\n",
            membase, maxpa, nr_free_pages());
}

static void enable_paging(void)
{
    write_csr(satp, 0x8000000000000000 | (boot_pgdir_pa >> RISCV_PGSHIFT));
}



// boot_map_segment - setup&enable the paging mechanism
// parameters
//  la:   linear address of this memory need to map (after x86 segment map)
//  size: memory size
//  pa:   physical address of this memory
//  perm: permission of this memory
static void boot_map_segment(pde_t *pgdir, uintptr_t la, size_t size,
                             uintptr_t pa, uint32_t perm)
{
    assert(PGOFF(la) == PGOFF(pa));
    size_t n = ROUNDUP(size + PGOFF(la), PGSIZE) / PGSIZE;
    la = ROUNDDOWN(la, PGSIZE);
    pa = ROUNDDOWN(pa, PGSIZE);
    for (; n > 0; n--, la += PGSIZE, pa += PGSIZE)
    {
        pte_t *ptep = get_pte(pgdir, la, 1);
        assert(ptep != NULL);
        *ptep = pte_create(pa >> PGSHIFT, PTE_V | perm);
    }
}

// boot_alloc_page - allocate one page using pmm->alloc_pages(1)
// return value: the kernel virtual address of this allocated page
// note: this function is used to get the memory for PDT(Page Directory
// Table)&PT(Page Table)
static void *boot_alloc_page(void)
{
    struct Page *p = alloc_page();
    if (p == NULL)
    {
        panic("boot_alloc_page failed.\n");
    }
    return page2kva(p);
}

// pmm_init - setup a pmm to manage physical memory, build PDT&PT to setup
// paging mechanism
//         - check the correctness of pmm & paging mechanism, print PDT&PT
void pmm_init(void)
{
    // We need to alloc/free the physical memory (granularity is 4KB or other
    // size).
    // So a framework of physical memory manager (struct pmm_manager)is defined
    // in pmm.h
    // First we should init a physical memory manager(pmm) based on the
    // framework.
    // Then pmm can alloc/free the physical memory.
    // Now the first_fit/best_fit/worst_fit/buddy_system pmm are available.
    init_pmm_manager();

    // detect physical memory space, reserve already used memory,
    // then use pmm->init_memmap to create free page list
    page_init();

    // use pmm->check to verify the correctness of the alloc/free function in a
    // pmm
    check_alloc_page();

    // create boot_pgdir, an initial page directory(Page Directory Table, PDT)
    extern char boot_page_table_sv39[];
    boot_pgdir_va = (pte_t *)boot_page_table_sv39;
    boot_pgdir_pa = PADDR(boot_pgdir_va);

    check_pgdir();

    static_assert(KERNBASE % PTSIZE == 0 && KERNTOP % PTSIZE == 0);

    // now the basic virtual memory map(see memalyout.h) is established.
    // check the correctness of the basic virtual memory map.
    check_boot_pgdir();

    kmalloc_init();
}

// get_pte - get pte and return the kernel virtual address of this pte for la
//        - if the PT contians this pte didn't exist, alloc a page for PT
// parameter:
//  pgdir:  the kernel virtual base address of PDT
//  la:     the linear address need to map
//  create: a logical value to decide if alloc a page for PT
// return vaule: the kernel virtual address of this pte
pte_t *get_pte(pde_t *pgdir, uintptr_t la, bool create)
//pgdir从哪一张根页表开始查 la要查哪个虚拟地址 create查找中途缺少页表时，是否允许创建 1允许 0不允许
{
    pde_t *pdep1 = &pgdir[PDX1(la)];//从虚拟地址中找到一级索引，在根页表里找到对应的那一项
    pde_t old_pde = *pdep1;
    // 记录本次新建的中间页表；下一层分配失败时只回收它，不动已有页表。
    struct Page *new_middle = NULL;
    // Sv39 第一次下降：根页表 L2 → 中间页表 L1。
    if (!(*pdep1 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        // 非叶目录项指向下级页表，U/A/D 保留位必须清零。
        *pdep1 = ptd_create(page2ppn(page));
        new_middle = page;
    }
    pde_t *pdep0 = &((pte_t *)KADDR(PDE_ADDR(*pdep1)))[PDX0(la)];
    // 第二次下降：中间页表 L1 → 最终页表 L0。
    if (!(*pdep0 & PTE_V))
    {
        struct Page *page;
        if (!create || (page = alloc_page()) == NULL)
        {
            if (new_middle != NULL)
            {
                // 恢复原目录项，并归还本次创建的空页表，避免失败时泄漏。
                *pdep1 = old_pde;
                // 非叶项被撤销，先同步本 hart 的地址翻译，再释放物理页。
                asm volatile("sfence.vma" ::: "memory");
                set_page_ref(new_middle, 0);
                free_page(new_middle);
            }
            return NULL;
        }
        set_page_ref(page, 1);
        uintptr_t pa = page2pa(page);
        memset(KADDR(pa), 0, PGSIZE);
        *pdep0 = ptd_create(page2ppn(page));
    }
    return &((pte_t *)KADDR(PDE_ADDR(*pdep0)))[PTX(la)];
}

// get_page - get related Page struct for linear address la using PDT pgdir
struct Page *get_page(pde_t *pgdir, uintptr_t la, pte_t **ptep_store)
{
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep_store != NULL)
    {
        *ptep_store = ptep;
    }
    if (ptep != NULL && *ptep & PTE_V)
    {
        return pte2page(*ptep);
    }
    return NULL;
}

// page_remove_pte - free an Page sturct which is related linear address la
//                - and clean(invalidate) pte which is related linear address la
// note: PT is changed, so the TLB need to be invalidate
static inline void page_remove_pte(pde_t *pgdir, uintptr_t la, pte_t *ptep)
{
    if (*ptep & PTE_V)
    {
        struct Page *page = pte2page(*ptep);
        page_ref_dec(page);
        if (page_ref(page) == 0)
        {
            free_page(page);
        }
        *ptep = 0;
        tlb_invalidate(pgdir, la);
    }
}

void unmap_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    do
    {
        pte_t *ptep = get_pte(pgdir, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDDOWN(start + PTSIZE, PTSIZE);
            continue;
        }
        if (*ptep != 0)
        {
            page_remove_pte(pgdir, start, ptep);
        }
        start += PGSIZE;
    } while (start != 0 && start < end);
}

void exit_range(pde_t *pgdir, uintptr_t start, uintptr_t end)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));

    for (uintptr_t base = ROUNDDOWN(start, PDSIZE); base < end; base += PDSIZE)
    {
        pde_t *root = &pgdir[PDX1(base)];
        if (!(*root & PTE_V))
            continue;
        pde_t *middle = KADDR(PDE_ADDR(*root));
        uintptr_t low = start > base ? ROUNDDOWN(start, PTSIZE) : base;
        uintptr_t high = end < base + PDSIZE ? end : base + PDSIZE;
        for (uintptr_t va = low; va < high; va += PTSIZE)
        {
            pde_t *entry = &middle[PDX0(va)];
            if (!(*entry & PTE_V))
                continue;
            pte_t *table = KADDR(PDE_ADDR(*entry));
            bool empty = 1;
            for (size_t i = 0; i < NPTEENTRY; i++)
                if (table[i] != 0) { empty = 0; break; }
            if (empty)
            {
                free_page(pde2page(*entry));
                *entry = 0;
            }
        }
        // 必须检查整张中间页表，不能因当前 VMA 已清空就释放其他区域的路径。
        bool empty = 1;
        for (size_t i = 0; i < NPDEENTRY; i++)
            if (middle[i] != 0) { empty = 0; break; }
        if (empty)
        {
            free_page(pde2page(*root));
            *root = 0;
        }
    }
    flush_tlb();
}


//lab5 function3：保留立即复制/显式共享接口；普通 fork 使用下面的 COW 接口。
int copy_range(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end, bool share)
{
    assert(start % PGSIZE == 0 && end % PGSIZE == 0 && USER_ACCESS(start, end));
    while (start < end)
    {
        pte_t *ptep = get_pte(from, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDUP(start + 1, PTSIZE);
            continue;
        }
        if (*ptep & PTE_V)
        {
            struct Page *source = pte2page(*ptep), *page = source;
            uint32_t perm = *ptep & (PTE_USER | PTE_A | PTE_D | PTE_COW);
            if (!share)
            {
                if ((page = alloc_page()) == NULL)
                    return -E_NO_MEM;
                memcpy(page2kva(page), page2kva(source), PGSIZE);
                // 源页可能已处于 COW；立即复制出的私有页恢复原本的写权限。
                if (perm & PTE_COW)
                    perm = (perm & ~PTE_COW) | PTE_W;
            }
            int ret = page_insert(to, page, start, perm);
            if (ret != 0)
            {
                if (!share) free_page(page);
                return ret;
            }
        }
        start += PGSIZE;
    }
    return 0;
}


// Challenge：共享用户物理页，仅把原本可写的映射标记为 COW。
int copy_range_cow(pde_t *to, pde_t *from, uintptr_t start, uintptr_t end)
{
    assert(to != from && start % PGSIZE == 0 && end % PGSIZE == 0);
    assert(USER_ACCESS(start, end));
    int ret = 0;
    bool intr_flag;
    // 本实验单核；查表、增加引用、保护父映射之间不能调度其他线程。
    local_intr_save(intr_flag);
    while (start < end)
    {
        pte_t *ptep = get_pte(from, start, 0);
        if (ptep == NULL)
        {
            start = ROUNDUP(start + 1, PTSIZE);
            continue;
        }
        if (*ptep & PTE_V)
        {
            if (!(*ptep & PTE_U))
            {
                ret = -E_INVAL;
                break;
            }
            uint32_t perm = *ptep & (PTE_USER | PTE_A | PTE_D | PTE_COW);
            if (perm & PTE_W)
                perm = (perm & ~PTE_W) | PTE_COW;
            // 先完成可能失败的子页表分配；page_insert 会增加物理页引用。
            ret = page_insert(to, pte2page(*ptep), start, perm);
            if (ret != 0)
                break;
            if (*ptep & PTE_W)
            {
                *ptep = (*ptep & ~PTE_W) | PTE_COW;
                // 父进程可能缓存着可写翻译，返回用户态前必须失效。
                tlb_invalidate(from, start);
            }
        }
        start += PGSIZE;
    }
    local_intr_restore(intr_flag);
    // 中途失败的子映射由调用者回收；父亲留下的 COW 页仍可正常写入。
    return ret;
}


//lab4 页映射及引用计数维护。
void page_remove(pde_t *pgdir, uintptr_t la)
{
    // 删除只查找已有页表，create=0，不能为了删除而分配新页表。
    pte_t *ptep = get_pte(pgdir, la, 0);
    if (ptep != NULL)
    {
        page_remove_pte(pgdir, la, ptep);
    }
}

int page_insert(pde_t *pgdir, struct Page *page, uintptr_t la, uint32_t perm)
{
    pte_t *ptep = get_pte(pgdir, la, 1);
    if (ptep == NULL)
    {
        return -E_NO_MEM;
    }

    // 先增加引用：同一物理页重新映射时，不能因引用暂时归零而被误释放。
    page_ref_inc(page);
    if (*ptep & PTE_V)
    {
        if (pte2page(*ptep) == page)
        {
            // 仍映射同一页，仅更新权限，引用总数保持不变。
            page_ref_dec(page);
        }
        else
        {
            // 换成另一物理页，先撤销旧页的引用和旧映射。
            page_remove_pte(pgdir, la, ptep);
        }
    }
    *ptep = pte_create(page2ppn(page), perm | PTE_V);
    tlb_invalidate(pgdir, la);
    return 0;
}


// invalidate a TLB entry, but only if the page tables being
// edited are the ones currently in use by the processor.
void tlb_invalidate(pde_t *pgdir, uintptr_t la)
{
    asm volatile("sfence.vma %0" : : "r"(la) : "memory");
}

// pgdir_alloc_page - call alloc_page & page_insert functions to
//                  - allocate a page size memory & setup an addr map
//                  - pa<->la with linear address la and the PDT pgdir
struct Page *pgdir_alloc_page(pde_t *pgdir, uintptr_t la, uint32_t perm)
{
    struct Page *page = alloc_page();
    if (page != NULL)
    {
        if (page_insert(pgdir, page, la, perm) != 0)
        {
            free_page(page);
            return NULL;
        }
        // swap_map_swappable(check_mm_struct, la, page, 0);
        page->pra_vaddr = la;
        assert(page_ref(page) == 1);
        // cprintf("get No. %d  page: pra_vaddr %x, pra_link.prev %x,
        // pra_link_next %x in pgdir_alloc_page\n", (page-pages),
        // page->pra_vaddr,page->pra_page_link.prev,
        // page->pra_page_link.next);
    }

    return page;
}

static void check_alloc_page(void)
{
    pmm_manager->check();
    cprintf("check_alloc_page() succeeded!\n");
}

static void check_pgdir(void)
{
    // assert(npage <= KMEMSIZE / PGSIZE);
    // The memory starts at 2GB in RISC-V
    // so npage is always larger than KMEMSIZE / PGSIZE
    size_t nr_free_store;

    nr_free_store = nr_free_pages();

    assert(npage <= KERNTOP / PGSIZE);
    assert(boot_pgdir_va != NULL && (uint32_t)PGOFF(boot_pgdir_va) == 0);
    assert(get_page(boot_pgdir_va, 0x0, NULL) == NULL);

    struct Page *p1, *p2;
    p1 = alloc_page();
    assert(page_insert(boot_pgdir_va, p1, 0x0, 0) == 0);

    pte_t *ptep;
    assert((ptep = get_pte(boot_pgdir_va, 0x0, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert(page_ref(p1) == 1);

    ptep = (pte_t *)KADDR(PDE_ADDR(boot_pgdir_va[0]));
    ptep = (pte_t *)KADDR(PDE_ADDR(ptep[0])) + 1;
    assert(get_pte(boot_pgdir_va, PGSIZE, 0) == ptep);

    p2 = alloc_page();
    assert(page_insert(boot_pgdir_va, p2, PGSIZE, PTE_U | PTE_R | PTE_W) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(*ptep & PTE_U);
    assert(*ptep & PTE_W);
    // Sv39 非叶项的 U/A/D/R/W/X 必须为零，用户权限只在末级叶项设置。
    assert((boot_pgdir_va[0] & (PTE_USER | PTE_A | PTE_D)) == PTE_V);
    pde_t *middle = KADDR(PDE_ADDR(boot_pgdir_va[0]));
    assert((middle[0] & (PTE_USER | PTE_A | PTE_D)) == PTE_V);
    assert(page_ref(p2) == 1);

    assert(page_insert(boot_pgdir_va, p1, PGSIZE, 0) == 0);
    assert(page_ref(p1) == 2);
    assert(page_ref(p2) == 0);
    assert((ptep = get_pte(boot_pgdir_va, PGSIZE, 0)) != NULL);
    assert(pte2page(*ptep) == p1);
    assert((*ptep & PTE_U) == 0);

    page_remove(boot_pgdir_va, 0x0);
    assert(page_ref(p1) == 1);
    assert(page_ref(p2) == 0);

    page_remove(boot_pgdir_va, PGSIZE);
    assert(page_ref(p1) == 0);
    assert(page_ref(p2) == 0);

    assert(page_ref(pde2page(boot_pgdir_va[0])) == 1);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_pgdir() succeeded!\n");
}

static void check_boot_pgdir(void)
{
    size_t nr_free_store;
    nr_free_store = nr_free_pages();
    // 启动表使用 L2 的 1 GiB 叶项，不能按 4 KiB 页表向下遍历。
    pte_t kernel_leaf = boot_pgdir_va[PDX1(KERNBASE)];
    assert((kernel_leaf & PTE_USER) == (PTE_V | PTE_R | PTE_W | PTE_X));
    assert(PTE_ADDR(kernel_leaf) + (KERNBASE & (PDSIZE - 1)) == KERNBASE - va_pa_offset);
    assert(PDX1(KERNBASE) == PDX1(KERNTOP - 1));

    assert(boot_pgdir_va[0] == 0);

    struct Page *p;
    p = alloc_page();
    assert(page_insert(boot_pgdir_va, p, 0x100, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 1);
    assert(page_insert(boot_pgdir_va, p, 0x100 + PGSIZE, PTE_W | PTE_R) == 0);
    assert(page_ref(p) == 2);

    const char *str = "ucore: Hello world!!";
    strcpy((void *)0x100, str);
    assert(strcmp((void *)0x100, (void *)(0x100 + PGSIZE)) == 0);

    *(char *)(page2kva(p) + 0x100) = '\0';
    assert(strlen((const char *)0x100) == 0);

    pde_t *pd1 = boot_pgdir_va, *pd0 = page2kva(pde2page(boot_pgdir_va[0]));
    free_page(p);
    free_page(pde2page(pd0[0]));
    free_page(pde2page(pd1[0]));
    boot_pgdir_va[0] = 0;
    flush_tlb();

    assert(nr_free_store == nr_free_pages());

    cprintf("check_boot_pgdir() succeeded!\n");
}

// perm2str - use string 'u,r,w,-' to present the permission
static const char *perm2str(int perm)
{
    static char str[5];
    str[0] = (perm & PTE_U) ? 'u' : '-';
    str[1] = (perm & PTE_R) ? 'r' : '-';
    str[2] = (perm & PTE_W) ? 'w' : '-';
    str[3] = (perm & PTE_X) ? 'x' : '-';
    str[4] = '\0';
    return str;
}

// get_pgtable_items - In [left, right] range of PDT or PT, find a continuous
// linear addr space
//                  - (left_store*X_SIZE~right_store*X_SIZE) for PDT or PT
//                  - X_SIZE=PTSIZE=4M, if PDT; X_SIZE=PGSIZE=4K, if PT
// paramemters:
//  left:        no use ???
//  right:       the high side of table's range
//  start:       the low side of table's range
//  table:       the beginning addr of table
//  left_store:  the pointer of the high side of table's next range
//  right_store: the pointer of the low side of table's next range
//  return value: 0 - not a invalid item range, perm - a valid item range with
//  perm permission
static int get_pgtable_items(size_t left, size_t right, size_t start,
                             uintptr_t *table, size_t *left_store,
                             size_t *right_store)
{
    if (start >= right)
    {
        return 0;
    }
    while (start < right && !(table[start] & PTE_V))
    {
        start++;
    }
    if (start < right)
    {
        if (left_store != NULL)
        {
            *left_store = start;
        }
        int perm = (table[start++] & PTE_USER);
        while (start < right && (table[start] & PTE_USER) == perm)
        {
            start++;
        }
        if (right_store != NULL)
        {
            *right_store = start;
        }
        return perm;
    }
    return 0;
}

// 同时识别普通页和启动时的 1 GiB 大页，避免把大页误当成下一级页表。
static void print_pgdir_level(pde_t *table, int level, uintptr_t base)
{
    uintptr_t span = (uintptr_t)1 << (PGSHIFT + 9 * level);
    for (size_t i = 0; i < NPTEENTRY; i++)
    {
        pte_t pte = table[i];
        if (!(pte & PTE_V))
            continue;
        uintptr_t va = base + i * span;
        if (level == 2 && (va & ((uintptr_t)1 << 38)))
            va |= ~(((uintptr_t)1 << 39) - 1);
        if (pte & (PTE_R | PTE_W | PTE_X))
        {
            size_t count = 1;
            while (i + count < NPTEENTRY &&
                   (table[i + count] & PTE_USER) == (pte & PTE_USER) &&
                   PTE_ADDR(table[i + count]) == PTE_ADDR(pte) + count * span)
                count++;
            cprintf("L%d VA %016lx -> PA %016lx, size %lx, %s\n",
                    level, va, PTE_ADDR(pte), count * span, perm2str(pte));
            i += count - 1;
        }
        else if (level > 0)
            print_pgdir_level(KADDR(PTE_ADDR(pte)), level - 1, va);
    }
}

void print_pgdir(void)
{
    uintptr_t pa = (read_csr(satp) & SATP64_PPN) << PGSHIFT;
    print_pgdir_level(KADDR(pa), 2, 0);
}
