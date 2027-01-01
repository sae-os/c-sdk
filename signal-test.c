// Signals, from the handler of a program to the return from it. This runs as
// the first process, so each test gets a process of its own.
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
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
    if (++calls < 6)
        raise(number);
    depth--;
}

static void nodefer(void)
{
    set(SIGUSR1, nest, 0);
    raise(SIGUSR1);
    CHECK(calls == 6 && deepest == 1);
    calls = deepest = 0;
    set(SIGUSR1, nest, SA_NODEFER);
    raise(SIGUSR1);
    CHECK(calls == 6 && deepest == 6);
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

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    { "all signals", all_signals },
    { "old action", old_action },
    { "SA_NODEFER", nodefer },
    { "SA_RESETHAND", resethand },
    { "SA_NOCLDSTOP", nocldstop },
};

int main(void)
{
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int status = in_child(tests[i].run);
        printf("signal-test: %s %s", tests[i].name, status ? "FAIL" : "PASS");
        printf(status ? " (status %#x)\n" : "\n", status);
        failed |= status;
    }
    printf("signal-test: %s\n", failed ? "FAIL" : "all PASS");
    return !!failed;
}
