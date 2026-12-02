#include <assert.h>
#include <error.h>
#include <kmalloc.h>
#include <pmm.h>
#include <stdio.h>
#include <string.h>
#include <vmm.h>

/* Injected into an isolated test build only; never linked by the normal build. */
#define TEST_COW 0x100

static struct mm_struct *test_mm(void)
{
    struct mm_struct *mm = mm_create();
    struct Page *root = alloc_page();
    assert(mm != NULL && root != NULL);
    mm->pgdir = page2kva(root);
    memcpy(mm->pgdir, boot_pgdir_va, PGSIZE);
    return mm;
}

static void test_mm_destroy(struct mm_struct *mm)
{
    exit_mmap(mm);
    free_page(kva2page(mm->pgdir));
    mm_destroy(mm);
}

static void check_invalid_permissions(void)
{
    struct mm_struct *mm = test_mm();
    assert(mm_map(mm, UTEXT, 2 * PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    struct Page *first = pgdir_alloc_page(mm->pgdir, UTEXT, PTE_U | PTE_R | PTE_W);
    struct Page *second = pgdir_alloc_page(mm->pgdir, UTEXT + PGSIZE,
                                          PTE_U | PTE_R | PTE_W);
    assert(first != NULL && second != NULL);
    memset(page2kva(first), 0x3a, PGSIZE);
    memset(page2kva(second), 0x3a, PGSIZE);
    pte_t *ptep = get_pte(mm->pgdir, UTEXT + PGSIZE, 0);
    pte_t valid = *ptep;
    unsigned char replacement[2] = {0x51, 0x52};
    /* Deliberately malformed leaves must fail the whole-range preflight. */
    *ptep = valid | TEST_COW;
    assert(!user_mem_check(mm, UTEXT + PGSIZE, 1, 1));
    assert(!copy_to_user(mm, (void *)(UTEXT + PGSIZE - 1), replacement, 2));
    assert(((unsigned char *)page2kva(first))[PGSIZE - 1] == 0x3a);
    assert(((unsigned char *)page2kva(second))[0] == 0x3a);
    *ptep = valid & ~PTE_R;
    assert(!user_mem_check(mm, UTEXT + PGSIZE, 1, 1));
    assert(!copy_to_user(mm, (void *)(UTEXT + PGSIZE - 1), replacement, 2));
    assert(((unsigned char *)page2kva(first))[PGSIZE - 1] == 0x3a);
    assert(((unsigned char *)page2kva(second))[0] == 0x3a);
    *ptep = valid;
    test_mm_destroy(mm);
}

static void check_sharing_and_legacy(void)
{
    struct mm_struct *parent = test_mm(), *child = test_mm();
    assert(mm_map(parent, UTEXT, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    struct Page *original = pgdir_alloc_page(parent->pgdir, UTEXT,
                                             PTE_U | PTE_R | PTE_W);
    assert(original != NULL);
    memset(page2kva(original), 0x3a, PGSIZE);
    assert(dup_mmap(child, parent) == 0);
    /* An eager-copy fork must fail here, before any COW-only API is needed. */
    assert(get_page(child->pgdir, UTEXT, NULL) == original);
    assert(get_page(parent->pgdir, UTEXT, NULL) == original);
    assert(page_ref(original) == 2);
    assert((*get_pte(parent->pgdir, UTEXT, 0) & (PTE_W | TEST_COW)) == TEST_COW);
    assert((*get_pte(child->pgdir, UTEXT, 0) & (PTE_W | TEST_COW)) == TEST_COW);
    /* Legacy eager-copy callers must receive an independently writable page. */
    struct mm_struct *eager = test_mm(), *shared = test_mm();
    assert(mm_map(eager, UTEXT, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    assert(mm_map(shared, UTEXT, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    assert(copy_range(eager->pgdir, parent->pgdir, UTEXT, UTEXT + PGSIZE, 0) == 0);
    assert(get_page(eager->pgdir, UTEXT, NULL) != original);
    assert((*get_pte(eager->pgdir, UTEXT, 0) & (PTE_W | TEST_COW)) == PTE_W);
    assert(page_ref(original) == 2);
    assert((*get_pte(parent->pgdir, UTEXT, 0) & (PTE_W | TEST_COW)) == TEST_COW);
    assert(copy_range(shared->pgdir, parent->pgdir, UTEXT, UTEXT + PGSIZE, 1) == 0);
    assert(get_page(shared->pgdir, UTEXT, NULL) == original);
    assert((*get_pte(shared->pgdir, UTEXT, 0) & (PTE_W | TEST_COW)) == TEST_COW);
    assert(page_ref(original) == 3);
    test_mm_destroy(shared);
    test_mm_destroy(eager);
    test_mm_destroy(child);
    test_mm_destroy(parent);
}

static pte_t test_leaf(struct mm_struct *mm, uintptr_t addr)
{
    pte_t *ptep = get_pte(mm->pgdir, addr, 0);
    assert(ptep != NULL && (*ptep & PTE_V));
    return *ptep;
}

static unsigned char test_byte(struct mm_struct *mm, uintptr_t addr)
{
    struct Page *page = get_page(mm->pgdir, addr, NULL);
    assert(page != NULL);
    return ((unsigned char *)page2kva(page))[PGOFF(addr)];
}

static struct Page *test_page(struct mm_struct *mm, uintptr_t addr,
                              uint32_t perm, unsigned char value)
{
    struct Page *page = pgdir_alloc_page(mm->pgdir, addr, perm);
    assert(page != NULL);
    memset(page2kva(page), value, PGSIZE);
    return page;
}

/* Keep real allocated pages on an intrusive list stored in their own contents. */
static struct Page *hold_free_pages(void)
{
    struct Page *head = NULL, *page;
    while ((page = alloc_page()) != NULL)
    {
        *(struct Page **)page2kva(page) = head;
        head = page;
    }
    assert(head != NULL && nr_free_pages() == 0);
    return head;
}

static void release_one_page(struct Page **head)
{
    struct Page *page = *head;
    assert(page != NULL);
    *head = *(struct Page **)page2kva(page);
    free_page(page);
}

static void release_held_pages(struct Page *head)
{
    while (head != NULL)
        release_one_page(&head);
}

static void check_split_and_nested_fork(void)
{
    struct mm_struct *parent = test_mm(), *child = test_mm(), *grand = test_mm();
    assert(mm_map(parent, UTEXT, 3 * PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    assert(mm_map(parent, UTEXT + 4 * PGSIZE, PGSIZE, VM_READ | VM_EXEC, NULL) == 0);
    struct Page *original[3];
    for (int i = 0; i < 3; i++)
        original[i] = test_page(parent, UTEXT + i * PGSIZE,
                               PTE_U | PTE_R | PTE_W | PTE_A | PTE_D, 0x30 + i);
    struct Page *readonly = test_page(parent, UTEXT + 4 * PGSIZE,
                                      PTE_U | PTE_R | PTE_X | PTE_A, 0x71);
    assert(dup_mmap(child, parent) == 0);
    assert(dup_mmap(grand, child) == 0);
    for (int i = 0; i < 3; i++)
    {
        uintptr_t va = UTEXT + i * PGSIZE;
        assert(get_page(child->pgdir, va, NULL) == original[i]);
        assert(get_page(grand->pgdir, va, NULL) == original[i]);
        assert(page_ref(original[i]) == 3);
        assert((test_leaf(parent, va) & (PTE_W | TEST_COW)) == TEST_COW);
        assert((test_leaf(child, va) & (PTE_W | TEST_COW)) == TEST_COW);
        assert((test_leaf(grand, va) & (PTE_W | TEST_COW)) == TEST_COW);
        assert((test_leaf(child, va) & (PTE_U | PTE_R | PTE_A | PTE_D)) ==
               (PTE_U | PTE_R | PTE_A | PTE_D));
        assert(user_mem_check(child, va, PGSIZE, 1));
    }
    size_t free_store = nr_free_pages();
    assert(cow_resolve(child, UTEXT + PGSIZE + 37) == 0);
    struct Page *private = get_page(child->pgdir, UTEXT + PGSIZE, NULL);
    assert(private != original[1] && page_ref(private) == 1);
    assert(page_ref(original[1]) == 2 && nr_free_pages() + 1 == free_store);
    assert(memcmp(page2kva(private), page2kva(original[1]), PGSIZE) == 0);
    assert((test_leaf(child, UTEXT + PGSIZE) & (PTE_W | TEST_COW)) == PTE_W);
    unsigned char value = 0x82;
    assert(copy_to_user(child, (void *)(UTEXT + PGSIZE + 37), &value, 1));
    assert(test_byte(parent, UTEXT + PGSIZE + 37) == 0x31);
    assert(test_byte(grand, UTEXT + PGSIZE + 37) == 0x31);
    assert(test_byte(child, UTEXT + PGSIZE + 37) == 0x82);
    assert(get_page(child->pgdir, UTEXT, NULL) == original[0]);
    assert(get_page(child->pgdir, UTEXT + 2 * PGSIZE, NULL) == original[2]);

    unsigned char cross[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    free_store = nr_free_pages();
    assert(copy_to_user(parent, (void *)(UTEXT + PGSIZE - 8), cross, sizeof(cross)));
    assert(nr_free_pages() + 2 == free_store);
    for (size_t i = 0; i < sizeof(cross); i++)
    {
        uintptr_t va = UTEXT + PGSIZE - 8 + i;
        assert(test_byte(parent, va) == i + 1);
        assert(test_byte(child, va) == (i < 8 ? 0x30 : 0x31));
        assert(test_byte(grand, va) == (i < 8 ? 0x30 : 0x31));
    }
    assert(page_ref(original[0]) == 2 && page_ref(original[1]) == 1);
    assert(page_ref(original[2]) == 3);

    /* A genuine read-only executable page never acquires COW or write access. */
    uintptr_t ro = UTEXT + 4 * PGSIZE;
    assert(get_page(child->pgdir, ro, NULL) == readonly);
    assert(get_page(grand->pgdir, ro, NULL) == readonly && page_ref(readonly) == 3);
    assert((test_leaf(parent, ro) & (PTE_W | TEST_COW)) == 0);
    assert((test_leaf(child, ro) & (PTE_W | TEST_COW)) == 0);
    assert((test_leaf(grand, ro) & (PTE_W | TEST_COW)) == 0);
    assert((test_leaf(child, ro) & (PTE_U | PTE_R | PTE_X)) == (PTE_U | PTE_R | PTE_X));
    assert(!user_mem_check(child, ro, 1, 1));
    assert(cow_resolve(child, ro) == -E_INVAL);
    assert(!copy_to_user(child, (void *)ro, &value, 1));
    assert(test_byte(parent, ro) == 0x71 && test_byte(child, ro) == 0x71);
    test_mm_destroy(grand);
    test_mm_destroy(child);
    test_mm_destroy(parent);
}

static void check_invalid_destinations(void)
{
    struct mm_struct *mm = test_mm();
    unsigned char value = 0x92;
    assert(mm_map(mm, UTEXT, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    test_page(mm, UTEXT, PTE_R | TEST_COW, 0x35); /* supervisor-only */
    assert(!user_mem_check(mm, UTEXT, 1, 1));
    assert(!copy_to_user(mm, (void *)UTEXT, &value, 1));
    assert(cow_resolve(mm, UTEXT) == -E_INVAL);
    assert(test_byte(mm, UTEXT) == 0x35);

    uintptr_t stack = UTEXT + 2 * PGSIZE;
    assert(mm_map(mm, stack, 2 * PGSIZE, VM_READ | VM_WRITE | VM_STACK, NULL) == 0);
    test_page(mm, stack, PTE_U | PTE_R | TEST_COW, 0x36);
    test_page(mm, stack + PGSIZE, PTE_U | PTE_R | TEST_COW, 0x37);
    assert(!user_mem_check(mm, stack, 1, 1));
    assert(!copy_to_user(mm, (void *)stack, &value, 1));
    assert(cow_resolve(mm, stack) == -E_INVAL);
    assert(test_byte(mm, stack) == 0x36);
    assert(copy_to_user(mm, (void *)(stack + PGSIZE), &value, 1));
    assert(test_byte(mm, stack + PGSIZE) == 0x92);

    uintptr_t missing = UTEXT + 5 * PGSIZE;
    assert(mm_map(mm, missing, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    assert(!user_mem_check(mm, missing, 1, 1));
    assert(!copy_to_user(mm, (void *)missing, &value, 1));
    assert(cow_resolve(mm, missing) == -E_INVAL);
    assert(!copy_to_user(mm, (void *)(UTEXT - PGSIZE), &value, 1));
    assert(cow_resolve(mm, UTEXT - PGSIZE) == -E_INVAL);
    assert(!copy_to_user(mm, (void *)USERTOP, &value, 1));
    assert(!copy_to_user(mm, (void *)((uintptr_t)-4), &value, 8));
    test_mm_destroy(mm);
}

static void check_allocation_failure_and_promotion(void)
{
    struct mm_struct *parent = test_mm(), *child = test_mm();
    assert(mm_map(parent, UTEXT, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    struct Page *original = test_page(parent, UTEXT, PTE_U | PTE_R | PTE_W, 0x48);
    assert(dup_mmap(child, parent) == 0);
    pte_t old_parent = test_leaf(parent, UTEXT), old_child = test_leaf(child, UTEXT);
    struct Page *held = hold_free_pages();
    assert(cow_resolve(child, UTEXT) == -E_NO_MEM);
    unsigned char value = 0xa1;
    assert(!copy_to_user(child, (void *)UTEXT, &value, 1));
    assert(test_leaf(parent, UTEXT) == old_parent && test_leaf(child, UTEXT) == old_child);
    assert(page_ref(original) == 2 && nr_free_pages() == 0);
    assert(test_byte(parent, UTEXT) == 0x48 && test_byte(child, UTEXT) == 0x48);

    release_one_page(&held);
    assert(cow_resolve(child, UTEXT) == 0);
    assert(nr_free_pages() == 0);
    assert(get_page(child->pgdir, UTEXT, NULL) != original && page_ref(original) == 1);
    /* No free pages: sole owner must promote in place, without allocation. */
    assert(copy_to_user(parent, (void *)UTEXT, &value, 1));
    assert(get_page(parent->pgdir, UTEXT, NULL) == original && page_ref(original) == 1);
    assert((test_leaf(parent, UTEXT) & (PTE_W | TEST_COW)) == PTE_W);
    assert(nr_free_pages() == 0);
    assert(test_byte(parent, UTEXT) == 0xa1 && test_byte(child, UTEXT) == 0x48);
    release_held_pages(held);
    test_mm_destroy(child);
    test_mm_destroy(parent);
}

static void check_cross_page_oom(void)
{
    struct mm_struct *parent = test_mm(), *child = test_mm();
    assert(mm_map(parent, UTEXT, 2 * PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    struct Page *first = test_page(parent, UTEXT, PTE_U | PTE_R | PTE_W, 0x58);
    struct Page *second = test_page(parent, UTEXT + PGSIZE, PTE_U | PTE_R | PTE_W, 0x59);
    assert(dup_mmap(child, parent) == 0);
    struct Page *held = hold_free_pages();
    release_one_page(&held);
    unsigned char cross[8] = {0x91, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98};
    uintptr_t address = UTEXT + PGSIZE - 4;
    /* First split succeeds, second runs out: no payload bytes may be copied. */
    assert(!copy_to_user(child, (void *)address, cross, sizeof(cross)));
    assert(nr_free_pages() == 0);
    assert(get_page(child->pgdir, UTEXT, NULL) != first && page_ref(first) == 1);
    assert(get_page(child->pgdir, UTEXT + PGSIZE, NULL) == second && page_ref(second) == 2);
    for (size_t i = 0; i < sizeof(cross); i++)
    {
        assert(test_byte(child, address + i) == (i < 4 ? 0x58 : 0x59));
        assert(test_byte(parent, address + i) == (i < 4 ? 0x58 : 0x59));
    }
    release_one_page(&held);
    assert(copy_to_user(child, (void *)address, cross, sizeof(cross)));
    assert(nr_free_pages() == 0 && page_ref(second) == 1);
    for (size_t i = 0; i < sizeof(cross); i++)
    {
        assert(test_byte(child, address + i) == 0x91 + i);
        assert(test_byte(parent, address + i) == (i < 4 ? 0x58 : 0x59));
    }
    release_held_pages(held);
    test_mm_destroy(child);
    test_mm_destroy(parent);
}

static void check_partial_fork_cleanup(void)
{
    struct mm_struct *parent = test_mm(), *child = test_mm();
    uintptr_t far = UTEXT + PTSIZE;
    assert(mm_map(parent, UTEXT, PTSIZE + PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    struct Page *first = test_page(parent, UTEXT, PTE_U | PTE_R | PTE_W, 0x68);
    struct Page *second = test_page(parent, far, PTE_U | PTE_R | PTE_W, 0x69);
    /* Warm one SLOB slot so metadata does not consume either page-table page. */
    struct vma_struct *warm = vma_create(UTEXT, far + PGSIZE, VM_READ | VM_WRITE);
    assert(warm != NULL);
    kfree(warm);
    struct Page *held = hold_free_pages();
    release_one_page(&held);
    release_one_page(&held);
    assert(dup_mmap(child, parent) == -E_NO_MEM);
    assert(nr_free_pages() == 0);
    assert(get_page(child->pgdir, UTEXT, NULL) == first && page_ref(first) == 2);
    assert(get_page(child->pgdir, far, NULL) == NULL && page_ref(second) == 1);
    assert((test_leaf(parent, UTEXT) & (PTE_W | TEST_COW)) == TEST_COW);
    assert((test_leaf(parent, far) & (PTE_W | TEST_COW)) == PTE_W);
    test_mm_destroy(child);
    assert(page_ref(first) == 1 && page_ref(second) == 1);
    size_t free_store = nr_free_pages();
    assert(cow_resolve(parent, UTEXT) == 0);
    assert(nr_free_pages() == free_store && get_page(parent->pgdir, UTEXT, NULL) == first);
    assert(test_byte(parent, UTEXT) == 0x68 && test_byte(parent, far) == 0x69);
    release_held_pages(held);
    test_mm_destroy(parent);
}

static void check_stale_alias_model(void)
{
    struct mm_struct *parent = test_mm(), *child = test_mm();
    assert(mm_map(parent, UTEXT, PGSIZE, VM_READ | VM_WRITE, NULL) == 0);
    struct Page *original = test_page(parent, UTEXT, PTE_U | PTE_R | PTE_W, 0x78);
    assert(dup_mmap(child, parent) == 0);
    unsigned char *stale_alias = page2kva(original);
    assert(cow_resolve(child, UTEXT) == 0);
    assert(get_page(child->pgdir, UTEXT, NULL) != original);
    /* Deliberate test-only bypass: a cached high alias still names the old Page. */
    stale_alias[27] = 0xe1;
    assert(test_byte(parent, UTEXT + 27) == 0xe1);
    assert(test_byte(child, UTEXT + 27) == 0x78);
    stale_alias[27] = 0x78; /* restore the fixture before testing the safe path */
    unsigned char value = 0xe2;
    assert(copy_to_user(child, (void *)(UTEXT + 27), &value, 1));
    assert(test_byte(parent, UTEXT + 27) == 0x78);
    assert(test_byte(child, UTEXT + 27) == 0xe2);
    assert(page_ref(original) == 1);
    test_mm_destroy(child);
    test_mm_destroy(parent);
}

static void check_case(const char *name, void (*run)(void))
{
    /* SLOB retains reusable heap pages; count those like init_main does. */
    size_t free_store = nr_free_pages() + kmalloc_pages();
    size_t allocated_store = kallocated();
    run();
    assert(nr_free_pages() + kmalloc_pages() == free_store);
    assert(kallocated() == allocated_store);
    cprintf("COW kernel: %s passed.\n", name);
}

void check_cow(void)
{
    assert(PTE_COW == TEST_COW);
    check_case("sharing and legacy copy", check_sharing_and_legacy);
    check_case("nested fork and page isolation", check_split_and_nested_fork);
    check_case("invalid PTE preflight", check_invalid_permissions);
    check_case("supervisor, guard, and invalid destinations", check_invalid_destinations);
    check_case("allocation failure, retry, and ref1 promotion", check_allocation_failure_and_promotion);
    check_case("cross-page OOM without partial data write", check_cross_page_oom);
    check_case("partial fork cleanup", check_partial_fork_cleanup);
    check_case("stale high-alias model and safe current-PTE copy", check_stale_alias_model);
    cprintf("check_cow() succeeded.\n");
}
