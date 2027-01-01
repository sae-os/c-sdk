// Signals, from the handler of a program to the return from it. This runs as
// the first process, so each test gets a process of its own.
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            printf("signal-test: line %d, errno %d: %s\n", __LINE__, errno, #condition); \
            _exit(1); \
        } \
    } while (0)

static volatile sig_atomic_t calls, depth, deepest;

static void count(int number)
{
    (void)number;
    calls++;
}

static void set(int number, void (*handler)(int), int flags)
{
    struct sigaction action = { .sa_handler = handler, .sa_flags = flags };
    CHECK(!sigaction(number, &action, NULL));
}

/* Run `body` in a child and return its wait status. */
static int in_child(void (*body)(void))
{
    int status;
    fflush(stdout);
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        body();
        _exit(0);
    }
    CHECK(waitpid(child, &status, 0) == child);
    return status;
}

static int raised;
static void raise_default(void)
{
    raise(raised);
}

static void all_signals(void)
{
    for (int number = 1; number <= 31; number++) {
        struct sigaction old = { .sa_flags = -1 };
        if (number == SIGKILL || number == SIGSTOP) {
            CHECK(signal(number, count) == SIG_ERR);
            continue;
        }
        calls = 0;
        set(number, count, 0);
        CHECK(!raise(number) && calls == 1);
        CHECK(!kill(getpid(), number) && calls == 2);
        CHECK(!sigaction(number, NULL, &old) && old.sa_handler == count && !old.sa_flags);
        set(number, SIG_IGN, 0);
        CHECK(!raise(number) && calls == 2);
        set(number, SIG_DFL, 0);
        if (number == SIGTSTP || number == SIGTTIN || number == SIGTTOU)
            continue;
        raised = number;
        int ignored = number == SIGCHLD || number == SIGCONT || number == SIGURG || number == SIGWINCH;
        CHECK(in_child(raise_default) == (ignored ? 0 : number));
    }
    CHECK(raise(0) == 0 && raise(65) != 0);
}

static void with_info(int number, siginfo_t *info, void *context)
{
    (void)number, (void)info, (void)context;
    calls++;
}

static void old_action(void)
{
    struct sigaction action = { .sa_sigaction = with_info, .sa_flags = SA_SIGINFO | SA_RESTART };
    struct sigaction old;
    sigaddset(&action.sa_mask, SIGUSR2);
    CHECK(!sigaction(SIGUSR1, &action, NULL) && !sigaction(SIGUSR1, NULL, &old));
    CHECK(old.sa_sigaction == with_info && old.sa_flags == (SA_SIGINFO | SA_RESTART));
    CHECK(sigismember(&old.sa_mask, SIGUSR2) == 1 && sigismember(&old.sa_mask, SIGUSR1) == 0);
    /* Put back what sigaction returned. */
    CHECK(!sigaction(SIGUSR1, &old, NULL) && !sigaction(SIGUSR1, NULL, &action));
    CHECK(action.sa_sigaction == with_info);
    CHECK(signal(SIGUSR1, SIG_DFL) != SIG_ERR && !sigaction(SIGUSR1, NULL, &old));
    CHECK(old.sa_handler == SIG_DFL && !old.sa_sigaction);
}

static void nest(int number)
{
    if (++depth > deepest)
        deepest = depth;
    if (++calls < 200)
        raise(number);
    depth--;
}

static void nodefer(void)
{
    set(SIGUSR1, nest, 0);
    raise(SIGUSR1);
    CHECK(calls == 200 && deepest == 1);
    calls = deepest = 0;
    set(SIGUSR1, nest, SA_NODEFER);
    raise(SIGUSR1);
    CHECK(calls == 200 && deepest == 200);
}

static void twice(void)
{
    set(SIGUSR2, count, SA_RESETHAND);
    raise(SIGUSR2);
    if (calls == 1)
        raise(SIGUSR2);
}

static void resethand(void)
{
    struct sigaction old;
    CHECK(in_child(twice) == SIGUSR2);
    set(SIGUSR2, count, SA_RESETHAND);
    raise(SIGUSR2);
    CHECK(calls == 1 && !sigaction(SIGUSR2, NULL, &old) && old.sa_handler == SIG_DFL);
}

static void nocldstop(void)
{
    for (int flags = 0; flags <= SA_NOCLDSTOP; flags++) {
        int status;
        calls = 0;
        set(SIGCHLD, count, SA_RESTART | flags);
        pid_t child = fork();
        CHECK(child >= 0);
        if (!child)
            for (;;)
                sleep(1);
        CHECK(!kill(child, SIGSTOP) && waitpid(child, &status, WUNTRACED) == child);
        CHECK(WIFSTOPPED(status) && calls == !flags);
        CHECK(!kill(child, SIGCONT) && waitpid(child, &status, WCONTINUED) == child);
        CHECK(WIFCONTINUED(status) && calls == 2 * !flags);
        CHECK(!kill(child, SIGKILL) && waitpid(child, &status, 0) == child);
        CHECK(WIFSIGNALED(status) && calls == 2 * !flags + 1);
    }
}

static sigset_t mask_now(void)
{
    sigset_t mask;
    CHECK(!sigprocmask(SIG_SETMASK, NULL, &mask));
    return mask;
}

static siginfo_t seen;
static ucontext_t context;
static struct _libc_fpstate fpu;

static void remember(int number, siginfo_t *info, void *pointer)
{
    (void)number;
    calls++;
    seen = *info;
    context = *(ucontext_t *)pointer;
    fpu = *context.uc_mcontext.fpregs;
}

static void arguments(void)
{
    struct sigaction action = { .sa_sigaction = remember, .sa_flags = SA_SIGINFO };
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGHUP);
    CHECK(!sigprocmask(SIG_SETMASK, &blocked, NULL));
    CHECK(!sigaction(SIGUSR1, &action, NULL) && !raise(SIGUSR1) && calls == 1);
    CHECK(seen.si_signo == SIGUSR1 && !seen.si_code && !seen.si_errno && !seen.si_addr);
    greg_t *regs = context.uc_mcontext.gregs;
    uintptr_t here = (uintptr_t)&blocked;
    CHECK((uintptr_t)regs[REG_RSP] <= here && (uintptr_t)regs[REG_RSP] > here - 4096);
    CHECK(regs[REG_RIP] && !regs[REG_RAX] && regs[REG_RDX] == SIGUSR1);
    CHECK(context.uc_sigmask == blocked && mask_now() == blocked && !context.uc_link);
    /* No secrets of the kernel in the unused parts. */
    for (int i = 0; i < 8; i++)
        CHECK(!context.uc_mcontext.__reserved[i]);
    for (int i = 0; i < 24; i++)
        CHECK(!fpu.__reserved[i]);
}

/* SIGUSR1 from here, with known registers. Changes what the handler changed. */
static void raise_with(uint64_t regs[4], uint64_t xmm[2], uint32_t *mxcsr)
{
    register uint64_t r12 __asm__("r12") = regs[0], r13 __asm__("r13") = regs[1];
    register uint64_t r8 __asm__("r8") = regs[2], rbx __asm__("rbx") = regs[3];
    uint64_t result = 234;
    __asm__ volatile("movups (%[xmm]), %%xmm9\n ldmxcsr (%[mxcsr])\n syscall\n"
                     "movups %%xmm9, (%[xmm])\n stmxcsr (%[mxcsr])"
                     : "+a"(result), "+r"(r12), "+r"(r13), "+r"(r8), "+r"(rbx)
                     : "D"((long)getpid()), "S"((long)getpid()), "d"(SIGUSR1),
                       [xmm] "r"(xmm), [mxcsr] "r"(mxcsr)
                     : "rcx", "r11", "xmm9", "memory");
    CHECK(!result);
    regs[0] = r12, regs[1] = r13, regs[2] = r8, regs[3] = rbx;
}

static void change(int number, siginfo_t *info, void *pointer)
{
    ucontext_t *uc = pointer;
    greg_t *regs = uc->uc_mcontext.gregs;
    uint32_t mxcsr;
    uint16_t control;
    (void)number, (void)info;
    __asm__("stmxcsr %0\n fnstcw %1" : "=m"(mxcsr), "=m"(control));
    CHECK(mxcsr == 0x1f80 && control == 0x37f);
    CHECK(uc->uc_mcontext.fpregs->mxcsr == 0x7f80);
    CHECK(uc->uc_mcontext.fpregs->_xmm[9].element[0] == 77);
    __asm__ volatile("pcmpeqd %%xmm9, %%xmm9" : : : "xmm9");
    CHECK(regs[REG_R12] == 1 && regs[REG_R13] == 2 && regs[REG_R8] == 3 && regs[REG_RBX] == 4);
    regs[REG_R12] = 10, regs[REG_RBX] = 40;
    uc->uc_mcontext.fpregs->_xmm[9].element[0] = 88;
    uc->uc_mcontext.fpregs->mxcsr = 0x3f80;
    sigaddset(&uc->uc_sigmask, SIGUSR2);
    sigaddset(&uc->uc_sigmask, SIGKILL);
}

static void clean_fpu(int number, siginfo_t *info, void *pointer)
{
    (void)number, (void)info;
    ((ucontext_t *)pointer)->uc_mcontext.fpregs = NULL;
}

static void changed_context(void)
{
    struct sigaction action = { .sa_sigaction = change, .sa_flags = SA_SIGINFO };
    uint64_t regs[4] = { 1, 2, 3, 4 }, xmm[2] = { 77, 5 };
    uint32_t mxcsr = 0x7f80;
    CHECK(!sigaction(SIGUSR1, &action, NULL));
    raise_with(regs, xmm, &mxcsr);
    CHECK(regs[0] == 10 && regs[1] == 2 && regs[2] == 3 && regs[3] == 40);
    CHECK(xmm[0] == 88 && xmm[1] == 5 && mxcsr == 0x3f80);
    CHECK(mask_now() == 1ul << (SIGUSR2 - 1));
    action.sa_sigaction = clean_fpu;
    CHECK(!sigaction(SIGUSR1, &action, NULL));
    raise_with(regs, xmm, &mxcsr);
    CHECK(!xmm[0] && !xmm[1] && mxcsr == 0x1f80 && regs[0] == 10);
}

static jmp_buf escape;
static void jump(int number)
{
    longjmp(escape, number);
}

static void long_jumps(void)
{
    static volatile int i;
    set(SIGUSR1, jump, 0);
    for (i = 0; i < 1000; i++) {
        sigset_t none;
        sigemptyset(&none);
        CHECK(!sigprocmask(SIG_SETMASK, &none, NULL));
        if (!setjmp(escape)) {
            raise(SIGUSR1);
            CHECK(!"the handler returned");
        }
    }
}

/* A signal without room for its handler. */
static void no_stack_child(void)
{
    set(SIGUSR1, count, 0);
    set(raised, count, 0);
    __asm__ volatile("mov %0, %%rsp\n mov $234, %%eax\n syscall\n ud2"
                     : : "r"(raised == SIGSEGV ? 64l : -4096l), "D"((long)getpid()),
                       "S"((long)getpid()), "d"(SIGUSR1) : "rax", "memory");
}

static void no_stack(void)
{
    raised = SIGUSR2;
    CHECK(in_child(no_stack_child) == SIGSEGV);
    raised = SIGSEGV;
    CHECK(in_child(no_stack_child) == SIGSEGV);
}

/* Real faults. `escape_info` leaves the handler, as the fault would repeat. */
static void escape_info(int number, siginfo_t *info, void *pointer)
{
    remember(number, info, pointer);
    longjmp(escape, 1);
}

static void set_info(int number, void (*handler)(int, siginfo_t *, void *), int flags)
{
    struct sigaction action = { .sa_sigaction = handler, .sa_flags = SA_SIGINFO | flags };
    CHECK(!sigaction(number, &action, NULL));
}

static char *page;
static volatile int zero;
#define NON_CANONICAL ((char *)0x8000000000000000)

static void read_null(void) { (void)*(volatile char *)16; }
static void write_hole(void) { *(volatile char *)(page + 4096) = 1; }
static void read_kernel(void) { (void)*(volatile char *)0xffffffff80000000; }
static void write_read_only(void) { page[7] = 1; }
static void read_forbidden(void) { mprotect(page, 4096, PROT_NONE); (void)*(volatile char *)page; }
static void write_code(void) { *(volatile char *)write_code = 1; }
static void run_data(void) { ((void (*)(void))page)(); }
static void run_null(void) { ((void (*)(void))(uintptr_t)zero)(); }
static void read_non_canonical(void) { (void)*(volatile char *)NON_CANONICAL; }
static void privileged(void) { __asm__ volatile("hlt"); }
static void old_syscall(void) { __asm__ volatile("int $0x80"); }
static void undefined(void) { __asm__ volatile("ud2"); }
static void divide(void)
{
    __asm__ volatile("xorl %%edx, %%edx\n movl $1, %%eax\n divl %0" : : "m"(zero) : "eax", "edx");
}
static void breakpoint(void) { __asm__ volatile("int3"); }
static void single_step(void)
{
    __asm__ volatile("pushfq\n orq $0x100, (%%rsp)\n popfq\n nop\n nop" : : : "cc", "memory");
}
static void icebp(void) { __asm__ volatile(".byte 0xf1"); }
static void x87_divide(void)
{
    uint16_t control = 0x37f & ~4;
    __asm__ volatile("fldcw %0\n fld1\n fldz\n fdivrp\n fwait" : : "m"(control));
}
static void sse(unsigned unmasked, double a, double b, int divides)
{
    uint32_t mxcsr = 0x1f80 & ~unmasked;
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr));
    if (divides)
        __asm__ volatile("divsd %1, %0" : "+x"(a) : "x"(b));
    else
        __asm__ volatile("mulsd %1, %0" : "+x"(a) : "x"(b));
}
static void sse_divide(void) { sse(0x200, 1, 0, 1); }
static void sse_invalid(void) { sse(0x80, 0, 0, 1); }
static void sse_overflow(void) { sse(0x400, 1e300, 1e300, 0); }
static void sse_underflow(void) { sse(0x800, 1e-300, 1e-300, 0); }
static void sse_inexact(void) { sse(0x1000, 1, 3, 1); }
static void bad_stack_access(void)
{
    __asm__ volatile("mov %%rsp, %%rbx\n mov %0, %%rbp\n mov (%%rbp), %%rax"
                     : : "r"(NON_CANONICAL) : "rax", "rbx", "memory");
}

enum { NOWHERE, AT_RIP, AT_PAGE, AT_VALUE };
static const struct {
    const char *name;
    void (*run)(void);
    int number, code, where;
    intptr_t address;
    int trap, error; /* -1 if the CPU decides */
} causes[] = {
    { "read null", read_null, SIGSEGV, SEGV_MAPERR, AT_VALUE, 16, 14, 4 },
    { "write a hole", write_hole, SIGSEGV, SEGV_MAPERR, AT_PAGE, 4096, 14, 6 },
    { "read the kernel", read_kernel, SIGSEGV, SEGV_MAPERR, AT_VALUE, -0x80000000l, 14, 5 },
    { "write read-only", write_read_only, SIGSEGV, SEGV_ACCERR, AT_PAGE, 7, 14, -1 },
    { "read PROT_NONE", read_forbidden, SIGSEGV, SEGV_ACCERR, AT_PAGE, 0, 14, -1 },
    { "write code", write_code, SIGSEGV, SEGV_ACCERR, AT_VALUE, (intptr_t)write_code, 14, 7 },
    { "run data", run_data, SIGSEGV, SEGV_ACCERR, AT_PAGE, 0, 14, -1 },
    { "run null", run_null, SIGSEGV, SEGV_MAPERR, AT_VALUE, 0, 14, 20 },
    { "non-canonical", read_non_canonical, SIGSEGV, SI_KERNEL, NOWHERE, 0, 13, 0 },
    { "hlt", privileged, SIGSEGV, SI_KERNEL, NOWHERE, 0, 13, 0 },
    { "int 0x80", old_syscall, SIGSEGV, SI_KERNEL, NOWHERE, 0, 13, -1 },
    { "stack segment", bad_stack_access, SIGBUS, SI_KERNEL, NOWHERE, 0, 12, 0 },
    { "ud2", undefined, SIGILL, ILL_ILLOPN, AT_RIP, 0, 6, 0 },
    { "divide", divide, SIGFPE, FPE_INTDIV, AT_RIP, 0, 0, 0 },
    { "int3", breakpoint, SIGTRAP, SI_KERNEL, NOWHERE, 0, 3, 0 },
    { "single step", single_step, SIGTRAP, TRAP_TRACE, AT_RIP, 0, 1, 0 },
    { "int1", icebp, SIGTRAP, TRAP_BRKPT, AT_RIP, 0, 1, 0 },
    { "x87 divide", x87_divide, SIGFPE, FPE_FLTDIV, AT_RIP, 0, 16, 0 },
    { "SSE divide", sse_divide, SIGFPE, FPE_FLTDIV, AT_RIP, 0, 19, 0 },
    { "SSE invalid", sse_invalid, SIGFPE, FPE_FLTINV, AT_RIP, 0, 19, 0 },
    { "SSE overflow", sse_overflow, SIGFPE, FPE_FLTOVF, AT_RIP, 0, 19, 0 },
    { "SSE underflow", sse_underflow, SIGFPE, FPE_FLTUND, AT_RIP, 0, 19, 0 },
    { "SSE inexact", sse_inexact, SIGFPE, FPE_FLTRES, AT_RIP, 0, 19, 0 },
};
static int cause;

static void catch_cause(void)
{
    greg_t *regs = context.uc_mcontext.gregs;
    page = mmap(NULL, 8192, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(page != MAP_FAILED && !munmap(page + 4096, 4096));
    set_info(causes[cause].number, escape_info, 0);
    if (!setjmp(escape)) {
        causes[cause].run();
        CHECK(!"no fault");
    }
    uintptr_t address = causes[cause].address;
    if (causes[cause].where == AT_PAGE)
        address += (uintptr_t)page;
    else if (causes[cause].where == AT_RIP)
        address = regs[REG_RIP];
    if (calls == 1 && seen.si_signo == causes[cause].number && seen.si_code == causes[cause].code &&
        seen.si_addr == (void *)address && regs[REG_TRAPNO] == causes[cause].trap &&
        (causes[cause].error < 0 || regs[REG_ERR] == causes[cause].error) &&
        regs[REG_CR2] == (causes[cause].trap == 14 ? (greg_t)address : 0))
        return;
    printf("signal-test: signal %d code %d address %p trap %lld error %#llx cr2 %#llx\n", seen.si_signo,
           seen.si_code, seen.si_addr, regs[REG_TRAPNO], regs[REG_ERR], regs[REG_CR2]);
    _exit(1);
}

static void die_of_cause(void)
{
    sigset_t blocked;
    page = mmap(NULL, 8192, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(page != MAP_FAILED && !munmap(page + 4096, 4096));
    if (raised == 1)
        set(causes[cause].number, SIG_IGN, 0);
    if (raised == 2) {
        set(causes[cause].number, count, 0);
        sigemptyset(&blocked);
        sigaddset(&blocked, causes[cause].number);
        CHECK(!sigprocmask(SIG_BLOCK, &blocked, NULL));
    }
    causes[cause].run();
}

static void faults(void)
{
    int failed = 0;
    for (cause = 0; cause < (int)(sizeof(causes) / sizeof(causes[0])); cause++) {
        int status = in_child(catch_cause);
        if (status) {
            printf("signal-test: %s gave status %#x\n", causes[cause].name, status);
            failed = 1;
        }
        /* By default, ignored, and blocked. */
        for (raised = 0; raised <= 2; raised++) {
            status = in_child(die_of_cause);
            if (status != causes[cause].number) {
                printf("signal-test: %s, way %d, gave status %#x\n", causes[cause].name, raised, status);
                failed = 1;
            }
        }
    }
    if (failed)
        _exit(1);
}

static void allow_page(int number, siginfo_t *info, void *pointer)
{
    (void)number, (void)pointer;
    calls++;
    if (mprotect((void *)((uintptr_t)info->si_addr & ~4095ul), 4096, PROT_READ | PROT_WRITE))
        _exit(9);
}

static void skip_ud2(int number, siginfo_t *info, void *pointer)
{
    (void)number, (void)info;
    calls++;
    ((ucontext_t *)pointer)->uc_mcontext.gregs[REG_RIP] += 2;
}

/* Handlers that repair the cause, so the program goes on. */
static void repaired(void)
{
    const size_t pages = 64;
    char *memory = mmap(NULL, pages * 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(memory != MAP_FAILED);
    set_info(SIGSEGV, allow_page, 0);
    for (size_t i = 0; i < pages; i++) {
        memory[i * 4096 + i] = (char)i;
        CHECK(calls == (int)i + 1);
    }
    for (size_t i = 0; i < pages; i++)
        CHECK(memory[i * 4096 + i] == (char)i && calls == (int)pages);
    calls = 0;
    set_info(SIGILL, skip_ud2, 0);
    uint64_t kept = 1;
    for (int i = 0; i < 100; i++)
        __asm__ volatile("lea (%0, %0, 2), %0\n ud2\n inc %0" : "+r"(kept) : : "cc");
    uint64_t expected = 1;
    for (int i = 0; i < 100; i++)
        expected = expected * 3 + 1;
    CHECK(calls == 100 && kept == expected);
}

static void fault_again(int number)
{
    (void)number;
    calls++;
    if (calls < 3)
        undefined();
    read_null();
}

static void fault_in_handler_child(void)
{
    set(SIGILL, fault_again, 0);
    undefined();
}

static void broken_stack(void)
{
    set(SIGSEGV, count, 0);
    __asm__ volatile("xor %%esp, %%esp\n push %%rax" : : : "memory");
}

static void hopeless(void)
{
    /* The handler faults with its own signal blocked, or has no stack. */
    CHECK(in_child(fault_in_handler_child) == SIGILL);
    CHECK(in_child(broken_stack) == SIGSEGV);
}

/* Bad pointers in system calls are errors and no signals. */
static void system_calls(void)
{
    int fds[2];
    set(SIGSEGV, count, 0);
    CHECK(!pipe(fds));
    CHECK(write(fds[1], (void *)16, 1) == -1 && errno == EFAULT);
    CHECK(write(fds[1], "x", 1) == 1 && read(fds[0], (void *)-4096, 1) == -1 && errno == EFAULT);
    CHECK(!calls);
}

static __thread jmp_buf thread_escape;
static __thread void *volatile thread_address;
static void escape_thread(int number, siginfo_t *info, void *pointer)
{
    (void)number, (void)pointer;
    thread_address = info->si_addr;
    longjmp(thread_escape, 1);
}

static void *fault_often(void *argument)
{
    static volatile uintptr_t base = 0x100000000000;
    volatile uintptr_t number = (uintptr_t)argument;
    for (volatile int i = 0; i < 2000; i++) {
        volatile uintptr_t address = base + number * 65536 + (uintptr_t)i;
        if (!setjmp(thread_escape)) {
            *(volatile char *)address = 1;
            return "no fault";
        }
        if (thread_address != (void *)address)
            return "wrong address";
    }
    return NULL;
}

static void threads(void)
{
    pthread_t ids[8];
    set_info(SIGSEGV, escape_thread, SA_NODEFER);
    for (uintptr_t i = 0; i < 8; i++)
        CHECK(!pthread_create(&ids[i], NULL, fault_often, (void *)i));
    for (int i = 0; i < 8; i++) {
        void *result;
        CHECK(!pthread_join(ids[i], &result));
        if (result)
            printf("signal-test: %s\n", (char *)result);
        CHECK(!result);
    }
}

/* Handlers on a stack of their own. */
static __thread char handler_stack[SIGSTKSZ] __attribute__((aligned(16)));

static int on_handler_stack(void)
{
    char *here = __builtin_frame_address(0);
    return here >= handler_stack && here < handler_stack + sizeof(handler_stack);
}

static void use_handler_stack(void)
{
    stack_t stack = { .ss_sp = handler_stack, .ss_size = sizeof(handler_stack) };
    CHECK(!sigaltstack(&stack, NULL));
}

static volatile sig_atomic_t away;
static void where_am_i(int number, siginfo_t *info, void *pointer)
{
    stack_t now, off = { .ss_flags = SS_DISABLE };
    remember(number, info, pointer);
    away = on_handler_stack();
    CHECK(!sigaltstack(NULL, &now) && now.ss_flags == (away ? SS_ONSTACK : 0));
    /* It is in use. */
    if (away)
        CHECK(sigaltstack(&off, NULL) == -1 && errno == EPERM);
    /* A handler without SA_ONSTACK stays here. */
    if (number == SIGUSR1) {
        int outer = away;
        raise(SIGUSR2);
        CHECK(away == outer);
    }
}

static void handler_stacks(void)
{
    stack_t old, bad = { .ss_sp = handler_stack, .ss_size = MINSIGSTKSZ - 1 };
    CHECK(!sigaltstack(NULL, &old) && old.ss_flags == SS_DISABLE && !old.ss_size);
    set_info(SIGUSR1, where_am_i, SA_ONSTACK);
    set_info(SIGUSR2, where_am_i, 0);
    /* Without a stack, the flag does nothing. */
    set(SIGHUP, count, SA_ONSTACK);
    CHECK(!raise(SIGHUP) && calls == 1);
    CHECK(sigaltstack(&bad, NULL) == -1 && errno == ENOMEM);
    bad.ss_flags = 4, bad.ss_size = SIGSTKSZ;
    CHECK(sigaltstack(&bad, NULL) == -1 && errno == EINVAL);
    CHECK(sigaltstack((stack_t *)16, NULL) == -1 && errno == EFAULT);
    use_handler_stack();
    CHECK(!raise(SIGUSR1) && away && !raise(SIGUSR2) && !away);
    CHECK(context.uc_stack.ss_sp == handler_stack && context.uc_stack.ss_size == SIGSTKSZ);
    CHECK(!sigaltstack(NULL, &old) && old.ss_sp == handler_stack && !old.ss_flags);
    old.ss_flags = SS_DISABLE;
    calls = 0;
    set(SIGHUP, count, SA_ONSTACK);
    CHECK(!sigaltstack(&old, NULL) && !raise(SIGHUP) && calls == 1);
    CHECK(!sigaltstack(NULL, &old) && old.ss_flags == SS_DISABLE);
}

static void keeps_stack(void)
{
    stack_t now;
    CHECK(!sigaltstack(NULL, &now) && now.ss_sp == handler_stack && now.ss_size == SIGSTKSZ);
}

static void *has_no_stack(void *argument)
{
    stack_t now;
    CHECK(!sigaltstack(NULL, &now) && now.ss_flags == SS_DISABLE);
    return argument;
}

static void executed(void)
{
    execl("/test/signal", "signal", "no-stack", NULL);
}

static void inherited_stacks(void)
{
    pthread_t thread;
    use_handler_stack();
    CHECK(!in_child(keeps_stack));
    CHECK(!pthread_create(&thread, NULL, has_no_stack, NULL) && !pthread_join(thread, NULL));
    CHECK(!in_child(executed));
}

static void fill_handler_stack(int number)
{
    (void)number;
    volatile char space[700];
    space[0] = 0;
    if (++calls < 100)
        raise(SIGUSR1);
}

static void full_child(void)
{
    use_handler_stack();
    set(SIGUSR1, fill_handler_stack, SA_ONSTACK | SA_NODEFER);
    raise(SIGUSR1);
}

static __attribute__((noinline)) int overflow(int depth)
{
    volatile char space[512];
    space[0] = (char)depth;
    return depth < 0 ? 0 : overflow(depth + 1) + space[0];
}

static void overflow_caught(int number, siginfo_t *info, void *pointer)
{
    uintptr_t rsp = (uintptr_t)((ucontext_t *)pointer)->uc_mcontext.gregs[REG_RSP];
    uintptr_t address = (uintptr_t)info->si_addr;
    (void)number;
    thread_address = on_handler_stack() && address + 4096 > rsp && address < rsp + 4096 ? info->si_addr : NULL;
    longjmp(thread_escape, 1);
}

static void *overflow_often(void *argument)
{
    use_handler_stack();
    for (volatile int i = 0; i < 20; i++) {
        if (!setjmp(thread_escape)) {
            overflow(0);
            return "no overflow";
        }
        if (!thread_address)
            return "wrong address or stack";
    }
    return argument;
}

static void overflow_child(void)
{
    /* No stack for the handler: nothing can help. */
    set_info(SIGSEGV, overflow_caught, SA_ONSTACK | SA_NODEFER);
    overflow(0);
}

static void overflows(void)
{
    pthread_t threads[4];
    void *result;
    set_info(SIGSEGV, overflow_caught, SA_ONSTACK | SA_NODEFER);
    CHECK(in_child(overflow_child) == SIGSEGV);
    CHECK(in_child(full_child) == SIGSEGV);
    CHECK(!overflow_often(NULL));
    for (int i = 0; i < 4; i++)
        CHECK(!pthread_create(&threads[i], NULL, overflow_often, NULL));
    for (int i = 0; i < 4; i++) {
        CHECK(!pthread_join(threads[i], &result));
        if (result)
            printf("signal-test: %s\n", (char *)result);
        CHECK(!result);
    }
}

/* A signal for the whole process goes to one thread. The others must not
   notice, even in calls that a handler would end. */
static atomic_int early, ready;
static void *wait_calmly(void *argument)
{
    struct timespec half = { .tv_nsec = 500000000 }, start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    ready++;
    int failed = (uintptr_t)argument % 2 ? nanosleep(&half, NULL) : poll(NULL, 0, 500);
    clock_gettime(CLOCK_MONOTONIC, &end);
    long ms = (end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000;
    if (failed || ms < 490 || ms > 900)
        early++;
    return NULL;
}

static void one_thread(void)
{
    pthread_t threads[6];
    set(SIGUSR1, count, 0);
    for (uintptr_t i = 0; i < 6; i++)
        CHECK(!pthread_create(&threads[i], NULL, wait_calmly, (void *)i));
    while (ready < 6)
        sched_yield();
    usleep(50000);
    CHECK(!kill(getpid(), SIGUSR1));
    for (int i = 0; i < 6; i++)
        CHECK(!pthread_join(threads[i], NULL));
    CHECK(calls == 1 && early <= 1);
}

/*
 * Everything at once: threads that check their registers, block, repair faults
 * and fork, while others send them signals.
 */
enum { VICTIMS = 8 };
static atomic_int stop, sent, handled;
static atomic_long victims[VICTIMS];

static void disturb(int number, siginfo_t *info, void *pointer)
{
    uint32_t mxcsr;
    (void)pointer;
    __asm__ volatile("stmxcsr %0" : "=m"(mxcsr));
    CHECK(info->si_signo == number && mxcsr == 0x1f80 && on_handler_stack());
    mxcsr = 0x5f80;
    __asm__ volatile("ldmxcsr %0\n fninit\n fld1\n"
                     "pcmpeqd %%xmm0, %%xmm0\n movdqa %%xmm0, %%xmm1\n movdqa %%xmm0, %%xmm2\n"
                     "movdqa %%xmm0, %%xmm7\n movdqa %%xmm0, %%xmm8\n movdqa %%xmm0, %%xmm15"
                     : : "m"(mxcsr) : "xmm0", "xmm1", "xmm2", "xmm7", "xmm8", "xmm15");
    handled++;
}

/* All registers hold `seed` plus their number for a while. Returns the number of
   wrong ones. */
uint64_t check_registers(uint64_t seed, uint64_t turns);
#define EACH(do) do(rax, 1) do(rbx, 2) do(rdx, 3) do(rbp, 4) do(rsi, 5) do(r8, 6) do(r9, 7) \
    do(r10, 8) do(r11, 9) do(r12, 10) do(r13, 11) do(r14, 12) do(r15, 13)
#define LOAD(reg, n) "lea " #n "(%rdi), %" #reg "\n"
#define COMPARE(reg, n) "sub $" #n ", %" #reg "\n cmp %rdi, %" #reg "\n je 1f\n incq (%rsp)\n1:\n"
__asm__(".globl check_registers\ncheck_registers:\n"
        "push %rbx\n push %rbp\n push %r12\n push %r13\n push %r14\n push %r15\n push $0\n"
        "mov %rsi, %rcx\n"
        "movq %rdi, %xmm0\n movq %rdi, %xmm8\n movq %rdi, %xmm15\n movq %rdi, %mm3\n"
        EACH(LOAD) "stc\n"
        "0: dec %rcx\n jnz 0b\n"
        "jc 1f\n incq (%rsp)\n1:\n" EACH(COMPARE)
        "movq %xmm0, %rax\n cmp %rdi, %rax\n je 1f\n incq (%rsp)\n1:\n"
        "movq %xmm8, %rax\n cmp %rdi, %rax\n je 1f\n incq (%rsp)\n1:\n"
        "movq %xmm15, %rax\n cmp %rdi, %rax\n je 1f\n incq (%rsp)\n1:\n"
        "movq %mm3, %rax\n cmp %rdi, %rax\n je 1f\n incq (%rsp)\n1:\n emms\n"
        "pop %rax\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rbp\n pop %rbx\n ret");

static void *victim(void *argument)
{
    uintptr_t self = (uintptr_t)argument;
    char *memory = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int fds[2];
    use_handler_stack();
    CHECK(memory != MAP_FAILED && !pipe(fds));
    victims[self] = (long)pthread_self();
    for (uint64_t turn = 0; !stop; turn++) {
        switch (self % 4) {
        case 0:
        case 1:
            CHECK(!check_registers(turn * 0x123456789abcdef + self, 20000));
            break;
        case 2:
            /* SIGSEGV repairs this, and other signals come in between. */
            memory[turn % 4096] = (char)turn;
            CHECK(memory[turn % 4096] == (char)turn && !mprotect(memory, 4096, PROT_NONE));
            break;
        case 3: {
            /* A read that the handlers interrupt and restart. */
            char byte = 0;
            pid_t child = fork();
            CHECK(child >= 0);
            if (!child) {
                raise(SIGUSR2);
                _exit(write(fds[1], "x", 1) != 1);
            }
            int status;
            CHECK(read(fds[0], &byte, 1) == 1 && byte == 'x');
            CHECK(waitpid(child, &status, 0) == child && !status);
            break;
        }
        }
    }
    victims[self] = 0;
    return NULL;
}

/* The number of a thread is its pthread_t. */
static void signal_thread(long thread, int number)
{
    long result = 234;
    __asm__ volatile("syscall" : "+a"(result)
                     : "D"((long)getpid()), "S"(thread), "d"((long)number) : "rcx", "r11", "memory");
    CHECK(!result || result == -ESRCH);
}

static void *sender(void *argument)
{
    uint64_t x = (uintptr_t)argument + 1;
    /* A signal for the whole process can land here. */
    use_handler_stack();
    while (!stop) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        int number = x & 64 ? SIGUSR1 : SIGUSR2;
        long target = victims[x % VICTIMS];
        if (x % 16 == 15)
            kill(getpid(), number);
        else if (target)
            signal_thread(target, number);
        sent++;
        if (x % 8 == 7)
            sched_yield();
    }
    return NULL;
}

static void stress(void)
{
    pthread_t threads[VICTIMS + 2];
    use_handler_stack();
    set_info(SIGUSR1, disturb, SA_ONSTACK | SA_RESTART);
    set_info(SIGUSR2, disturb, SA_ONSTACK | SA_RESTART);
    set_info(SIGSEGV, allow_page, SA_ONSTACK);
    for (uintptr_t i = 0; i < VICTIMS + 2; i++)
        CHECK(!pthread_create(&threads[i], NULL, i < VICTIMS ? victim : sender, (void *)i));
    struct timespec left = { .tv_sec = 5 };
    while (nanosleep(&left, &left))
        CHECK(errno == EINTR);
    stop = 1;
    for (int i = 0; i < VICTIMS + 2; i++)
        CHECK(!pthread_join(threads[i], NULL));
    printf("signal-test: %d signals sent, %d handled\n", sent, handled);
    CHECK(handled > 1000);
}

/*
 * Frames that no handler left. Calling rt_sigreturn with one of them must end
 * this process or continue at `landing`, and never harm the kernel.
 */
static union {
    struct {
        ucontext_t context;
        struct _libc_fpstate fpu;
    };
    uint64_t words[(sizeof(ucontext_t) + sizeof(struct _libc_fpstate)) / 8];
} *forged;
/* Shared with the child, which can end at any time. */
static struct {
    uint64_t tried, landed, caught, random;
} *shared;
uintptr_t landing_stack;
void landing(void);
void landed(void);
__asm__(".globl landing\nlanding:\n cld\n mov landing_stack(%rip), %rsp\n"
        "push $0x202\n popfq\n call landed\n ud2");

static __attribute__((noreturn)) void sigreturn_with(const void *frame)
{
    __asm__ volatile("mov %0, %%rsp\n mov $15, %%eax\n syscall\n ud2" : : "r"(frame) : "rax");
    __builtin_unreachable();
}

static uint64_t random_word(void)
{
    uint64_t x = shared->random;
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return shared->random = x;
}

void landed(void)
{
    shared->landed++;
    longjmp(escape, 1);
}

static void forge_one(void)
{
    static const uint64_t bad[] = {
        0, 1, 0x1000, 1ull << 46, (1ull << 47) - 4096, (1ull << 47) - 1, 1ull << 47, 1ull << 63,
        0xffff7fffffffffff, 0xffff800000000000, 0xffffffff80000000, 0xffffffffffffffff,
        0xffffffffffe00000, 0x8000000000001000, 0x3000, 0x40000, 0x202, 0x200000,
    };
    const size_t words = sizeof(forged->words) / 8;
    forged->context = context;
    forged->fpu = fpu;
    forged->context.uc_mcontext.fpregs = &forged->fpu;
    forged->context.uc_mcontext.gregs[REG_RIP] = (greg_t)landing;
    forged->context.uc_mcontext.gregs[REG_RSP] = (greg_t)landing_stack;
    /* Mostly a few bad words, and sometimes only noise. */
    int changes = random_word() % 64 ? 1 + random_word() % 6 : (int)words;
    for (int i = 0; i < changes; i++) {
        size_t at = changes == (int)words ? (size_t)i : random_word() % words;
        /* Half of the time, one of the words that matter most. */
        static const uint8_t important[] = { 20, 21, 22, 23, 28, 37, 41 };
        if (changes != (int)words && random_word() % 2)
            at = important[random_word() % sizeof(important)];
        uint64_t value = random_word();
        switch (random_word() % 4) {
        case 0: value = bad[value % (sizeof(bad) / sizeof(bad[0]))]; break;
        case 1: value = forged->words[at] ^ 1ull << value % 64; break;
        case 2: value = forged->words[at] + value % 64 - 32; break;
        }
        /* Nothing may run but `landing`, such as the rest of this test. */
        if (at == 21 && value < 1ull << 47 && value >= 0x10000 && value != 1ull << 46 &&
            value < (1ull << 47) - 4096)
            value = (uint64_t)landing;
        forged->words[at] = value;
    }
    sigreturn_with(forged);
}

static uint64_t frames = 100000;
static void escape_forged(int number)
{
    shared->caught++;
    longjmp(escape, number);
}

static void forge_many(void)
{
    static const int numbers[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP };
    for (int i = 0; i < 5; i++)
        set(numbers[i], escape_forged, SA_ONSTACK);
    use_handler_stack();
    for (;;) {
        if (shared->tried >= frames)
            _exit(0);
        shared->tried++;
        landing_stack = ((uintptr_t)__builtin_frame_address(0) - 8192) & ~15ul;
        sigset_t none;
        sigemptyset(&none);
        if (!setjmp(escape)) {
            sigprocmask(SIG_SETMASK, &none, NULL);
            forge_one();
        }
    }
}

static void prepare_forging(void)
{
    struct sigaction action = { .sa_sigaction = remember, .sa_flags = SA_SIGINFO };
    CHECK(!sigaction(SIGUSR1, &action, NULL) && !raise(SIGUSR1));
    /* One page, with nothing after it. */
    forged = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int fd = memfd_create("signal-test", 0);
    CHECK(fd >= 0 && !ftruncate(fd, 4096));
    shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(forged != MAP_FAILED && shared != MAP_FAILED);
    CHECK(!munmap((char *)forged + 4096, 4096));
}

static void forged_frames(void)
{
    prepare_forging();
    shared->random = 0x9e3779b97f4a7c15;
    int deaths = 0;
    while (shared->tried < frames) {
        int status = in_child(forge_many);
        CHECK(!status || WIFSIGNALED(status));
        deaths += !!status;
    }
    printf("signal-test: %lu forged frames, %lu continued, %lu caught, %d ended the process\n",
           shared->tried, shared->landed, shared->caught, deaths);
    CHECK(shared->landed > frames / 20 && deaths + shared->caught > frames / 20);
}

static int variant;
static void forge_by_hand(void)
{
    ucontext_t *uc = &forged->context;
    greg_t *regs = uc->uc_mcontext.gregs;
    *uc = context;
    forged->fpu = fpu;
    uc->uc_mcontext.fpregs = &forged->fpu;
    regs[REG_RIP] = (greg_t)landing;
    regs[REG_RSP] = landing_stack = ((uintptr_t)__builtin_frame_address(0) - 8192) & ~15ul;
    const void *frame = forged;
    switch (variant) {
    /* These continue. */
    case 0: break;
    case 1: regs[REG_CSGSFS] = 0x08; break; /* the code segment of the kernel */
    case 2: regs[REG_CSGSFS] = -1; break;
    case 3: regs[REG_EFL] = ~0x100l; break; /* every flag but single step */
    case 4: uc->uc_mcontext.fpregs = NULL; break;
    case 5: uc->uc_mcontext.fpregs = (fpregset_t)((char *)&forged->fpu + 1);
            memmove((char *)&forged->fpu + 1, &forged->fpu, sizeof(forged->fpu)); break;
    /* These do not. */
    case 6: regs[REG_RIP] = 1l << 47; break;
    case 7: regs[REG_RIP] = -4096; break;
    case 8: regs[REG_RSP] = 1l << 47; break;
    case 9: regs[REG_RSP] = -4096; break;
    case 10: forged->fpu.mxcsr |= 1u << 31; break;
    case 11: uc->uc_mcontext.fpregs = (fpregset_t)-512l; break;
    case 12: uc->uc_mcontext.fpregs = (fpregset_t)16; break;
    case 13: frame = NULL; break;
    case 14: frame = (void *)0xffffffff80000000; break;
    case 15: frame = (char *)forged + 4096 - 300; memmove((void *)frame, uc, 300); break;
    case 16: regs[REG_RIP] = 0; break;
    }
    if (setjmp(escape))
        _exit(0);
    sigreturn_with(frame);
}

static void bad_frames(void)
{
    prepare_forging();
    for (variant = 0; variant <= 16; variant++) {
        int status = in_child(forge_by_hand);
        if (status != (variant <= 5 ? 0 : SIGSEGV)) {
            printf("signal-test: frame %d gave status %#x\n", variant, status);
            _exit(1);
        }
    }
}

/* IRET faults in the kernel if the nested task flag survives a system call. */
static void nested_task_flag(void)
{
    for (int i = 0; i < 100; i++) {
        long result = 39;
        __asm__ volatile("pushfq\n orq $0x4000, (%%rsp)\n popfq\n syscall"
                         : "+a"(result) : : "rcx", "r11", "cc", "memory");
        CHECK(result == getpid());
    }
    __asm__ volatile("pushfq\n andq $~0x4000, (%%rsp)\n popfq" : : : "cc", "memory");
}

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    { "all signals", all_signals },
    { "old action", old_action },
    { "SA_NODEFER", nodefer },
    { "SA_RESETHAND", resethand },
    { "SA_NOCLDSTOP", nocldstop },
    { "arguments", arguments },
    { "changed context", changed_context },
    { "longjmp", long_jumps },
    { "no stack", no_stack },
    { "faults", faults },
    { "repaired faults", repaired },
    { "faults in handlers", hopeless },
    { "system calls", system_calls },
    { "threads", threads },
    { "handler stacks", handler_stacks },
    { "inherited stacks", inherited_stacks },
    { "stack overflows", overflows },
    { "one thread", one_thread },
    { "stress", stress },
    { "nested task flag", nested_task_flag },
    { "bad frames", bad_frames },
    { "forged frames", forged_frames },
};

int main(int argc, char **argv)
{
    int failed = 0;
    if (argc > 1 && !strcmp(argv[1], "no-stack"))
        return !!has_no_stack(NULL);
    if (argc > 1)
        frames = strtoul(argv[1], NULL, 10);
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int status = in_child(tests[i].run);
        printf("signal-test: %s %s", tests[i].name, status ? "FAIL" : "PASS");
        printf(status ? " (status %#x)\n" : "\n", status);
        failed |= status;
    }
    printf("signal-test: %s\n", failed ? "FAIL" : "all PASS");
    return !!failed;
}
