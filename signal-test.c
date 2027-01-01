// Signals, from the handler of a program to the return from it. This runs as
// the first process, so each test gets a process of its own.
#define _GNU_SOURCE
#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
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
static void forge_many(void)
{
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
    { "nested task flag", nested_task_flag },
    { "bad frames", bad_frames },
    { "forged frames", forged_frames },
};

int main(int argc, char **argv)
{
    int failed = 0;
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
