#include <vmm.h>
#include <sync.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <error.h>
#include <pmm.h>
#include <riscv.h>
#include <kmalloc.h>

/*
  vmm design include two parts: mm_struct (mm) & vma_struct (vma)
  mm is the memory manager for the set of continuous virtual memory
  area which have the same PDT. vma is a continuous virtual memory area.
  There a linear link list for vma & a redblack link list for vma in mm.
---------------
  mm related functions:
   golbal functions
     struct mm_struct * mm_create(void)
     void mm_destroy(struct mm_struct *mm)
     int do_pgfault(struct mm_struct *mm, uint32_t error_code, uintptr_t addr)
--------------
  vma related functions:
   global functions
     struct vma_struct * vma_create (uintptr_t vm_start, uintptr_t vm_end,...)
     void insert_vma_struct(struct mm_struct *mm, struct vma_struct *vma)
     struct vma_struct * find_vma(struct mm_struct *mm, uintptr_t addr)
   local functions
     inline void check_vma_overlap(struct vma_struct *prev, struct vma_struct *next)
---------------
   check correctness functions
     void check_vmm(void);
     void check_vma_struct(void);
     void check_pgfault(void);
*/

static void check_vmm(void);
static void check_vma_struct(void);

// mm_create -  alloc a mm_struct & initialize it.
struct mm_struct *
mm_create(void)
{
    struct mm_struct *mm = kmalloc(sizeof(struct mm_struct));

    if (mm != NULL)
    {
        list_init(&(mm->mmap_list));
        mm->mmap_cache = NULL;
        mm->pgdir = NULL;
        mm->map_count = 0;

        mm->sm_priv = NULL;

        set_mm_count(mm, 0);
        lock_init(&(mm->mm_lock));
    }
    return mm;
}

// vma_create - alloc a vma_struct & initialize it. (addr range: vm_start~vm_end)
struct vma_struct *
vma_create(uintptr_t vm_start, uintptr_t vm_end, uint32_t vm_flags)
{
    struct vma_struct *vma = kmalloc(sizeof(struct vma_struct));

    if (vma != NULL)
    {
        vma->vm_start = vm_start;
        vma->vm_end = vm_end;
        vma->vm_flags = vm_flags;
    }
    return vma;
}

// find_vma - find a vma  (vma->vm_start <= addr <= vma_vm_end)
struct vma_struct *
find_vma(struct mm_struct *mm, uintptr_t addr)
{
    struct vma_struct *vma = NULL;
    if (mm != NULL)
    {
        vma = mm->mmap_cache;
        if (!(vma != NULL && vma->vm_start <= addr && vma->vm_end > addr))
        {
            bool found = 0;
            list_entry_t *list = &(mm->mmap_list), *le = list;
            while ((le = list_next(le)) != list)
            {
                vma = le2vma(le, list_link);
                if (vma->vm_start <= addr && addr < vma->vm_end)
                {
                    found = 1;
                    break;
                }
            }
            if (!found)
            {
                vma = NULL;
            }
        }
        if (vma != NULL)
        {
            mm->mmap_cache = vma;
        }
    }
    return vma;
}

// check_vma_overlap - check if vma1 overlaps vma2 ?
static inline void
check_vma_overlap(struct vma_struct *prev, struct vma_struct *next)
{
    assert(prev->vm_start < prev->vm_end);
    assert(prev->vm_end <= next->vm_start);
    assert(next->vm_start < next->vm_end);
}

// insert_vma_struct -insert vma in mm's list link
void insert_vma_struct(struct mm_struct *mm, struct vma_struct *vma)
{
    assert(vma->vm_start < vma->vm_end);
    list_entry_t *list = &(mm->mmap_list);
    list_entry_t *le_prev = list, *le_next;

    list_entry_t *le = list;
    while ((le = list_next(le)) != list)
    {
        struct vma_struct *mmap_prev = le2vma(le, list_link);
        if (mmap_prev->vm_start > vma->vm_start)
        {
            break;
        }
        le_prev = le;
    }

    le_next = list_next(le_prev);

    /* check overlap */
    if (le_prev != list)
    {
        check_vma_overlap(le2vma(le_prev, list_link), vma);
    }
    if (le_next != list)
    {
        check_vma_overlap(vma, le2vma(le_next, list_link));
    }

    vma->vm_mm = mm;
    list_add_after(le_prev, &(vma->list_link));

    mm->map_count++;
}

// mm_destroy - free mm and mm internal fields
void mm_destroy(struct mm_struct *mm)
{
    assert(mm_count(mm) == 0);

    list_entry_t *list = &(mm->mmap_list), *le;
    while ((le = list_next(list)) != list)
    {
        list_del(le);
        kfree(le2vma(le, list_link)); // kfree vma
    }
    kfree(mm); // kfree mm
    mm = NULL;
}

int mm_map(struct mm_struct *mm, uintptr_t addr, size_t len, uint32_t vm_flags,
           struct vma_struct **vma_store)
{
    if (len == 0 || addr >= USERTOP || len > USERTOP - addr)
        return -E_INVAL;
    uintptr_t start = ROUNDDOWN(addr, PGSIZE), end = ROUNDUP(addr + len, PGSIZE);
    if (!USER_ACCESS(start, end))
    {
        return -E_INVAL;
    }

    assert(mm != NULL);

    int ret = -E_INVAL;

    struct vma_struct *vma;
    // find_vma 只查包含 start 的区域，不能发现新区间覆盖后续区域的情况。
    list_entry_t *le = &mm->mmap_list;
    while ((le = list_next(le)) != &mm->mmap_list)
    {
        vma = le2vma(le, list_link);
        if (vma->vm_start >= end)
            break;
        if (vma->vm_end > start)
            goto out;
    }
    ret = -E_NO_MEM;

    if ((vma = vma_create(start, end, vm_flags)) == NULL)
    {
        goto out;
    }
    insert_vma_struct(mm, vma);
    if (vma_store != NULL)
    {
        *vma_store = vma;
    }
    ret = 0;

out:
    return ret;
}

//lab5 function3：复制区域描述；用户页面通过只读 COW 映射暂时共享。
int dup_mmap(struct mm_struct *to, struct mm_struct *from)
{
    assert(to != NULL && from != NULL && to->pgdir != NULL);
    list_entry_t *le = &from->mmap_list;
    while ((le = list_next(le)) != &from->mmap_list)
    {
        struct vma_struct *vma = le2vma(le, list_link);
        int ret = mm_map(to, vma->vm_start, vma->vm_end - vma->vm_start,
                         vma->vm_flags, NULL);
        if (ret != 0)
            return ret;
        ret = copy_range_cow(to->pgdir, from->pgdir, vma->vm_start, vma->vm_end);
        if (ret != 0)
            return ret; // 调用者统一释放已经复制的区域、页面和页表。
    }
    return 0;
}



void exit_mmap(struct mm_struct *mm)
{
    assert(mm != NULL && mm_count(mm) == 0);
    pde_t *pgdir = mm->pgdir;
    list_entry_t *list = &(mm->mmap_list), *le = list;
    while ((le = list_next(le)) != list)
    {
        struct vma_struct *vma = le2vma(le, list_link);
        unmap_range(pgdir, vma->vm_start, vma->vm_end);
    }
    while ((le = list_next(le)) != list)
    {
        struct vma_struct *vma = le2vma(le, list_link);
        exit_range(pgdir, vma->vm_start, vma->vm_end);
    }
}

bool copy_from_user(struct mm_struct *mm, void *dst, const void *src, size_t len, bool writable)
{
    if (!user_mem_check(mm, (uintptr_t)src, len, writable))
    {
        return 0;
    }
    memcpy(dst, src, len);
    return 1;
}

// 只处理合法的 COW 写入，不能把真正的只读页或未映射页升级为可写。
int cow_resolve(struct mm_struct *mm, uintptr_t addr)
{
    int ret = -E_INVAL;
    bool intr_flag;
    local_intr_save(intr_flag);
    if (mm == NULL || mm->pgdir == NULL || addr < USERBASE || addr >= USERTOP)
        goto out;
    struct vma_struct *vma = find_vma(mm, addr);
    if (vma == NULL || !(vma->vm_flags & VM_WRITE) ||
        ((vma->vm_flags & VM_STACK) && addr < vma->vm_start + PGSIZE))
        goto out;
    uintptr_t va = ROUNDDOWN(addr, PGSIZE);
    pte_t *ptep = get_pte(mm->pgdir, va, 0);
    uint32_t required = PTE_V | PTE_U | PTE_R | PTE_COW;
    if (ptep == NULL || (*ptep & required) != required || (*ptep & PTE_W))
        goto out;
    struct Page *old = pte2page(*ptep);
    assert(page_ref(old) > 0);
    uint32_t perm = (*ptep & (PTE_USER | PTE_A | PTE_D)) | PTE_W | PTE_A | PTE_D;
    if (page_ref(old) == 1)
    {
        // 已经没有其他映射使用这页，无需再申请或复制物理页。
        *ptep = pte_create(page2ppn(old), perm);
        tlb_invalidate(mm->pgdir, va);
        ret = 0;
        goto out;
    }
    struct Page *page = alloc_page();
    if (page == NULL)
    {
        ret = -E_NO_MEM;
        goto out; // 申请失败时旧映射、内容和引用数都保持不变。
    }
    memcpy(page2kva(page), page2kva(old), PGSIZE);
    ret = page_insert(mm->pgdir, page, va, perm);
    if (ret != 0)
        free_page(page);
    else if (perm & PTE_X)
        asm volatile("fence.i" ::: "memory");
out:
    local_intr_restore(intr_flag);
    return ret;
}

bool copy_to_user(struct mm_struct *mm, void *dst, const void *src, size_t len)
{
    bool intr_flag, ok = 0;
    local_intr_save(intr_flag);
    uintptr_t addr = (uintptr_t)dst;
    if (!user_mem_check(mm, addr, len, 1))
        goto out;
    if (mm == NULL || len == 0)
    {
        if (len != 0) memcpy(dst, src, len);
        ok = 1;
        goto out;
    }
    uintptr_t end = addr + len;
    // 先完成整段的私有化；中途内存不足时，不向用户写入一半结果。
    for (uintptr_t va = ROUNDDOWN(addr, PGSIZE); va < end; va += PGSIZE)
    {
        pte_t *ptep = get_pte(mm->pgdir, va, 0);
        if (!(*ptep & PTE_W) && cow_resolve(mm, va) != 0)
            goto out;
    }
    const char *source = src;
    while (addr < end)
    {
        // COW 可能换掉物理页，必须重新查表，不能复用处理前的物理地址。
        pte_t *ptep = get_pte(mm->pgdir, addr, 0);
        uint32_t required = PTE_V | PTE_U | PTE_W;
        if (ptep == NULL || (*ptep & required) != required || (*ptep & PTE_COW))
            goto out;
        size_t count = PGSIZE - PGOFF(addr);
        if (count > end - addr) count = end - addr;
        memcpy((char *)page2kva(pte2page(*ptep)) + PGOFF(addr), source, count);
        if (*ptep & PTE_X)
            asm volatile("fence.i" ::: "memory");
        source += count;
        addr += count;
    }
    ok = 1;
out:
    local_intr_restore(intr_flag);
    return ok;
}

// vmm_init - initialize virtual memory management
//          - now just call check_vmm to check correctness of vmm
void vmm_init(void)
{
    check_vmm();
}

// check_vmm - check correctness of vmm
static void
check_vmm(void)
{
    // size_t nr_free_pages_store = nr_free_pages();

    check_vma_struct();
    // check_pgfault();

    cprintf("check_vmm() succeeded.\n");
}

static void
check_vma_struct(void)
{
    // size_t nr_free_pages_store = nr_free_pages();

    struct mm_struct *mm = mm_create();
    assert(mm != NULL);

    int step1 = 10, step2 = step1 * 10;

    int i;
    for (i = step1; i >= 1; i--)
    {
        struct vma_struct *vma = vma_create(i * 5, i * 5 + 2, 0);
        assert(vma != NULL);
        insert_vma_struct(mm, vma);
    }

    for (i = step1 + 1; i <= step2; i++)
    {
        struct vma_struct *vma = vma_create(i * 5, i * 5 + 2, 0);
        assert(vma != NULL);
        insert_vma_struct(mm, vma);
    }

    list_entry_t *le = list_next(&(mm->mmap_list));

    for (i = 1; i <= step2; i++)
    {
        assert(le != &(mm->mmap_list));
        struct vma_struct *mmap = le2vma(le, list_link);
        assert(mmap->vm_start == i * 5 && mmap->vm_end == i * 5 + 2);
        le = list_next(le);
    }

    for (i = 5; i <= 5 * step2; i += 5)
    {
        struct vma_struct *vma1 = find_vma(mm, i);
        assert(vma1 != NULL);
        struct vma_struct *vma2 = find_vma(mm, i + 1);
        assert(vma2 != NULL);
        struct vma_struct *vma3 = find_vma(mm, i + 2);
        assert(vma3 == NULL);
        struct vma_struct *vma4 = find_vma(mm, i + 3);
        assert(vma4 == NULL);
        struct vma_struct *vma5 = find_vma(mm, i + 4);
        assert(vma5 == NULL);

        assert(vma1->vm_start == i && vma1->vm_end == i + 2);
        assert(vma2->vm_start == i && vma2->vm_end == i + 2);
    }

    for (i = 4; i >= 0; i--)
    {
        struct vma_struct *vma_below_5 = find_vma(mm, i);
        if (vma_below_5 != NULL)
        {
            cprintf("vma_below_5: i %x, start %x, end %x\n", i, vma_below_5->vm_start, vma_below_5->vm_end);
        }
        assert(vma_below_5 == NULL);
    }

    mm_destroy(mm);

    cprintf("check_vma_struct() succeeded!\n");
}
bool user_mem_check(struct mm_struct *mm, uintptr_t addr, size_t len, bool write)
{
    if (len > (uintptr_t)-1 - addr)
        return 0;
    if (len == 0)
        return 1;
    if (mm != NULL)
    {
        if (!USER_ACCESS(addr, addr + len))
        {
            return 0;
        }
        struct vma_struct *vma;
        uintptr_t start = addr, end = addr + len;
        while (start < end)
        {
            if ((vma = find_vma(mm, start)) == NULL || start < vma->vm_start)
            {
                return 0;
            }
            if (!(vma->vm_flags & ((write) ? VM_WRITE : VM_READ)))
            {
                return 0;
            }
            if (write && (vma->vm_flags & VM_STACK))
            {
                if (start < vma->vm_start + PGSIZE)
                { // check stack start & size
                    return 0;
                }
            }
            start = vma->vm_end;
        }
        // Lab5 采用预映射；VMA 合法还不够，实际页面也必须存在且允许访问。
        for (uintptr_t va = ROUNDDOWN(addr, PGSIZE); va < end; va += PGSIZE)
        {
            pte_t *ptep = get_pte(mm->pgdir, va, 0);
            uint32_t required = PTE_V | PTE_U | PTE_R;
            if (ptep == NULL || (*ptep & required) != required)
                return 0;
            // COW 与 W 不能同时出现；先检查完整区间，避免跨页复制到一半才拒绝。
            if ((*ptep & (PTE_W | PTE_COW)) == (PTE_W | PTE_COW))
                return 0;
            // COW 是暂时只读：VMA 已确认可写，写前再由 copy_to_user 私有化。
            if (write && !(*ptep & PTE_W) &&
                (*ptep & (PTE_COW | PTE_R)) != (PTE_COW | PTE_R))
                return 0;
        }
        return 1;
    }
    return KERN_ACCESS(addr, addr + len);
}
