/* Functions that programs for Linux expect, such as ps of procps-ng. It
 * passes with glibc as well, which the expected values come from. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <search.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wchar.h>

/* All texts of up to four of these characters. */
static const char letters[] = "019a.";
enum { TEXTS = 1 + 5 + 25 + 125 + 625 };
static char texts[TEXTS][5];

static uint32_t version_order(void)
{
    int count = 1;
    for (int from = 0, length = 1; length <= 4; ++length) {
        int end = count;
        for (; from < end; ++from)
            for (int i = 0; i < 5; ++i, ++count) {
                strcpy(texts[count], texts[from]);
                texts[count][length - 1] = letters[i];
            }
    }
    uint32_t hash = 2166136261u;
    for (int i = 0; i < TEXTS; ++i)
        for (int j = 0; j < TEXTS; ++j) {
            int order = strverscmp(texts[i], texts[j]);
            hash = (hash ^ (uint32_t)((order > 0) - (order < 0) + 1)) * 16777619u;
        }
    return hash;
}

static int tables(void)
{
    static char keys[100][8];
    struct hsearch_data table = { 0 };
    ENTRY *found;
    if (!hcreate_r(100, &table))
        return 1;
    for (int i = 0; i < 100; ++i) {
        snprintf(keys[i], sizeof keys[i], "key%d", i);
        ENTRY entry = { .key = keys[i], .data = keys[i] + 3 };
        if (!hsearch_r(entry, ENTER, &found, &table) || found->data != entry.data)
            return 2;
    }
    char key[] = "key42";
    /* Entering a key again gives the old entry. */
    if (!hsearch_r((ENTRY){ .key = key, .data = key }, ENTER, &found, &table) ||
        found->data != keys[42] + 3)
        return 3;
    for (int i = 0; i < 100; ++i)
        if (!hsearch_r((ENTRY){ .key = keys[i] }, FIND, &found, &table) ||
            found->data != keys[i] + 3)
            return 4;
    char missing[] = "missing";
    errno = 0;
    if (hsearch_r((ENTRY){ .key = missing }, FIND, &found, &table) || found || errno != ESRCH)
        return 5;
    hdestroy_r(&table);
    return 0;
}

static int locales(void)
{
    static const char text[] = "\xc3\xa9";
    wchar_t wide[4];
    locale_t utf8 = newlocale(LC_ALL_MASK, "C.UTF-8", (locale_t)0);
    if (!utf8 || uselocale((locale_t)0) != LC_GLOBAL_LOCALE)
        return 1;
    if (uselocale(utf8) != LC_GLOBAL_LOCALE || uselocale((locale_t)0) != utf8)
        return 2;
    if (mbstowcs(wide, text, 4) != 1 || wide[0] != 0xe9 || wide[1])
        return 3;
    if (uselocale(LC_GLOBAL_LOCALE) != utf8 || mbstowcs(wide, "plain", 3) != 3 || wide[2] != 'a')
        return 4;
    freelocale(utf8);
    errno = 0;
    if (newlocale(LC_ALL_MASK, "xx_YY", (locale_t)0) || errno != ENOENT)
        return 5;
    return 0;
}

static int path_descriptors(void)
{
    struct stat information;
    char byte;
    int fd = open("/proc/self", O_PATH | O_DIRECTORY);
    if (fd < 0 || fstat(fd, &information) || !S_ISDIR(information.st_mode))
        return 1;
    int file = openat(fd, "stat", O_RDONLY);
    if (file < 0 || read(file, &byte, 1) != 1 || close(file) || close(fd))
        return 2;
    fd = open("/proc/self/stat", O_PATH);
    errno = 0;
    if (fd < 0 || read(fd, &byte, 1) != -1 || errno != EBADF || close(fd))
        return 3;
    return 0;
}

static int wide_strings(void)
{
    if (!setlocale(LC_ALL, "C.UTF-8"))
        return 1;
    if (mblen("\xc3\xa9x", 3) != 2 || mblen("x", 1) != 1 || mblen("", 1) != 0 ||
        mblen(NULL, 0) != 0 || mblen("\xc3", 1) != -1)
        return 2;
    const wchar_t *wide = L"a\u00e9\u20ac";
    char bytes[8];
    memset(bytes, '#', sizeof bytes);
    mbstate_t state = {0};
    if (wcsrtombs(NULL, &wide, 0, &state) != 6 || !wide)
        return 3;
    /* A character that does not fit is left for the next call. */
    if (wcsrtombs(bytes, &wide, 4, &state) != 3 || *wide != 0x20ac || bytes[3] != '#')
        return 4;
    if (wcsrtombs(bytes, &wide, sizeof bytes, &state) != 3 || wide ||
        strcmp(bytes, "\xe2\x82\xac") != 0)
        return 5;
    if (wcsncmp(L"abc", L"abd", 2) != 0 || wcsncmp(L"abc", L"abd", 3) >= 0 ||
        wcsncmp(L"b", L"a", 1) <= 0 || wcsncmp(L"a", L"a", 9) != 0 ||
        wcsncmp(L"a", L"b", 0) != 0)
        return 6;
    return setlocale(LC_ALL, "C") ? 0 : 7;
}

static int stage9_extensions(void)
{
    int dupfd = dup(STDIN_FILENO);
    if (dupfd < 0 || fcntl(STDIN_FILENO, F_DUPFD_QUERY, dupfd) != 1)
        return 1;
    if (fcntl(STDIN_FILENO, F_DUPFD_QUERY, STDOUT_FILENO) != 0)
        return 2;
    if (close(dupfd) != 0)
        return 3;

    const char *text = "polaris";
    if (strchrnul(text, 'r') != text + 4 || *strchrnul(text, 'z') != '\0')
        return 4;

    if (rint(2.5) != 2.0 || rintf(3.5f) != 4.0f)
        return 5;
    if (lrint(3.5) != 4L || lrintf(2.5f) != 2L)
        return 6;
    if (llrint(-2.5) != -2LL || llrintf(-3.5f) != -4LL)
        return 7;
    if (llround(2.5) != 3LL || llroundf(-2.5f) != -3LL)
        return 8;
    if (fma(2.0, 3.0, 4.0) != 10.0 || fmaf(2.0f, 3.0f, 4.0f) != 10.0f)
        return 9;
    double s = -1.0, c = -1.0;
    sincos(0.0, &s, &c);
    if (s != 0.0 || c != 1.0)
        return 10;

    char *buf = NULL;
    size_t len = 0;
    FILE *mem = open_memstream(&buf, &len);
    if (!mem || fprintf(mem, "gpu=%x", 0x67df) != 8)
        return 11;
    if (fflush(mem) != 0 || len != 8 || strcmp(buf, "gpu=67df") != 0)
        return 12;
    if (fseek(mem, 10, SEEK_SET) != 0 || fputc('!', mem) != '!')
        return 13;
    if (fclose(mem) != 0 || len != 11 || memcmp(buf, "gpu=67df\0\0!", 12) != 0)
        return 14;
    free(buf);

    /* Stage 10 ppoll() check: timeout, readiness, EINVAL, and sigmask restore. */
    int pfd[2];
    if (pipe(pfd) != 0)
        return 15;
    struct pollfd pe = {.fd = pfd[0], .events = POLLIN};
    struct timespec zero = {.tv_sec = 0, .tv_nsec = 0};
    struct timespec bad = {.tv_sec = 0, .tv_nsec = 1000000000L};
    if (ppoll(&pe, 1, &zero, NULL) != 0)
        return 16;
    errno = 0;
    if (ppoll(&pe, 1, &bad, NULL) != -1 || errno != EINVAL)
        return 17;
    if (write(pfd[1], "x", 1) != 1)
        return 18;
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGUSR1);
    if (ppoll(&pe, 1, &zero, &mask) != 1 || !(pe.revents & POLLIN))
        return 19;
    close(pfd[0]);
    close(pfd[1]);
    return 0;
}

/* The functions of SAEOS_1.19. */
static int math_functions(void)
{
    volatile double two = 2, half = 0.5;
    volatile float twof = 2, halff = 0.5F;
    int quotient;
#define NEAR(value, expected) (fabs((double)(value) - (expected)) < 1e-6)
    if (!NEAR(cbrt(two * 4), 2) || !NEAR(cbrtf(twof * 4), 2) ||
        !NEAR(acosh(two), 1.3169578969) || !NEAR(acoshf(twof), 1.3169578969) ||
        !NEAR(asinh(half), 0.4812118251) || !NEAR(asinhf(halff), 0.4812118251) ||
        !NEAR(atanh(half), 0.5493061443) || !NEAR(atanhf(halff), 0.5493061443))
        return 1;
    if (!NEAR(erf(half), 0.5204998778) || !NEAR(erff(halff), 0.5204998778) ||
        !NEAR(erfc(half), 0.4795001222) || !NEAR(erfcf(halff), 0.4795001222) ||
        !NEAR(lgamma(half), 0.5723649429) || !NEAR(lgammaf(halff), 0.5723649429) ||
        !NEAR(tgamma(two * 2), 6) || !NEAR(tgammaf(twof * 2), 6))
        return 2;
    if (nearbyint(two + half) != 2 || nearbyintf(twof * 3 + halff * 3) != 8 ||
        ilogb(two * 4) != 3 || ilogbf(halff) != -1)
        return 3;
    if (!NEAR(remquo(two * 4, 3, &quotient), -1) || quotient != 3 ||
        !NEAR(remquof(twof * 4, 3, &quotient), -1) || quotient != 3)
        return 4;
    return 0;
}

/* Two descriptors of one object, as compositors use for keymaps, and a
 * second process that finds it by name. */
static int shared_memory(void)
{
    static const char name[] = "/linux-test";
    struct stat status;
    int writer = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (writer < 0 || shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600) != -1 || errno != EEXIST)
        return 1;
    int reader = shm_open(name, O_RDONLY, 0);
    if (reader < 0 || ftruncate(writer, 8192) || fstat(reader, &status) || status.st_size != 8192 ||
        !(fcntl(reader, F_GETFD) & FD_CLOEXEC))
        return 2;
    char *shared = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, writer, 0);
    if (shared == MAP_FAILED)
        return 3;
    strcpy(shared + 4096, "parent");
    pid_t child = fork();
    if (child == 0) {
        int fd = shm_open(name, O_RDWR, 0);
        char *found = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (found == MAP_FAILED || strcmp(found + 4096, "parent"))
            _exit(1);
        strcpy(found, "child");
        _exit(0);
    }
    int result;
    if (child < 0 || waitpid(child, &result, 0) != child || result || strcmp(shared, "child"))
        return 4;
    if (shm_unlink(name) || shm_unlink(name) != -1 || errno != ENOENT ||
        shm_open(name, O_RDWR, 0) != -1 || errno != ENOENT)
        return 5;
    if (fchmod(writer, 0) || fstat(reader, &status) || status.st_mode & 0777)
        return 6;
    const char *view = mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, reader, 0);
    if (view == MAP_FAILED || strcmp(view, "child") || strcmp(view + 4096, "parent") ||
        mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, reader, 0) != MAP_FAILED ||
        errno != EACCES)
        return 7;
    return munmap(shared, 8192) || close(writer) || close(reader) ? 8 : 0;
}

/* Signals taken without a handler, and the time that waiting takes. */
static volatile sig_atomic_t handled;

static void handle(int number)
{
    (void)number;
    ++handled;
}

static int signal_wait(void)
{
    const struct timespec none = { 0 }, brief = { 0, 50000000 };
    sigset_t set, old;
    siginfo_t info;
    int number;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    /* The first process does not get signals that it has no handler for. */
    if (signal(SIGUSR1, handle) == SIG_ERR || signal(SIGPIPE, handle) == SIG_ERR ||
        sigprocmask(SIG_BLOCK, &set, &old))
        return 1;
    if (sigtimedwait(&set, &info, &none) != -1 || errno != EAGAIN ||
        sigtimedwait(&set, &info, &brief) != -1 || errno != EAGAIN)
        return 2;
    const struct timespec bad_sec = { -1, 0 }, bad_nsec = { 0, 1000000000L };
    errno = 0;
    if (sigtimedwait(&set, &info, &bad_sec) != -1 || errno != EINVAL)
        return 7;
    errno = 0;
    if (sigtimedwait(&set, &info, &bad_nsec) != -1 || errno != EINVAL)
        return 8;
    kill(getpid(), SIGUSR1);
    if (sigtimedwait(&set, &info, &none) != SIGUSR1 || info.si_signo != SIGUSR1 ||
        sigtimedwait(&set, NULL, &none) != -1)
        return 3;
    pid_t child = vfork();
    if (child == 0) {
        kill(getppid(), SIGUSR1);
        _exit(0);
    }
    if (child < 0 || sigwait(&set, &number) || number != SIGUSR1 ||
        waitpid(child, &number, 0) != child || number)
        return 4;
    /* SIGPIPE of a write by this thread, which is how SDL avoids it. */
    int ends[2];
    sigaddset(&set, SIGPIPE);
    sigprocmask(SIG_BLOCK, &set, NULL);
    if (pipe(ends) || close(ends[0]) || write(ends[1], "", 1) != -1 || errno != EPIPE ||
        sigtimedwait(&set, NULL, &none) != SIGPIPE || close(ends[1]))
        return 5;
    return sigprocmask(SIG_SETMASK, &old, NULL) || handled ? 6 : 0;
}

static int wide_format(void)
{
    char fields[] = "a,,b;", *rest = fields;
    if (strcmp(strsep(&rest, ",;"), "a") || *strsep(&rest, ",;") ||
        strcmp(strsep(&rest, ",;"), "b") || *strsep(&rest, ",;") || rest || strsep(&rest, ","))
        return 4;
    wchar_t text[16];
    setlocale(LC_ALL, "C.UTF-8");
    if (swprintf(text, 16, L"%ls %s %.2f", L"\u00e4b", "\u00f6", 1.5) != 9 ||
        wcscmp(text, L"\u00e4b \u00f6 1.50"))
        return 1;
    if (swprintf(text, 4, L"%d", 123) != 3 || wcscmp(text, L"123") ||
        swprintf(text, 3, L"%d", 123) != -1 || text[2] != 0)
        return 2;
    char narrow[8];
    return snprintf(narrow, sizeof narrow, "%.3ls|", L"\u00e4\u00f6") != 3 ||
                   strcmp(narrow, "\u00e4|")
               ? 3
               : 0;
}

/* The kernel of the test has no network, so this shows only that both report
 * an error. */
static int datagrams(void)
{
    struct sockaddr_in address = { .sin_family = AF_INET };
    socklen_t length = sizeof address;
    char data[4];
    if (sendto(-1, "abc", 3, 0, (struct sockaddr *)&address, length) != -1)
        return 1;
    return recvfrom(-1, data, sizeof data, 0, (struct sockaddr *)&address, &length) != -1 ? 2 : 0;
}

static volatile sig_atomic_t children;

static void child_ended(int number)
{
    (void)number;
    ++children;
}

/* foot blocks SIGCHLD except in epoll_pwait. The handler has to run before
 * the call returns, and the old mask has to be back after it. */
static int signal_during_epoll(void)
{
    struct epoll_event event;
    struct sigaction action = { .sa_handler = child_ended, .sa_flags = SA_RESTART };
    sigset_t blocked, old, during, after;
    int epoll = epoll_create1(EPOLL_CLOEXEC);
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGCHLD);
    sigemptyset(&during);
    if (epoll < 0 || sigaction(SIGCHLD, &action, NULL) || sigprocmask(SIG_BLOCK, &blocked, &old))
        return 1;
    for (int round = 0; round < 2; ++round) {
        pid_t child = fork();
        if (child == 0) {
            /* First while the parent waits, then most likely before. */
            usleep(round ? 0 : 50000);
            _exit(0);
        }
        if (round)
            usleep(50000);
        if (child < 0 || children != round)
            return 2;
        if (epoll_pwait(epoll, &event, 1, 5000, &during) != -1 || errno != EINTR ||
            children != round + 1)
            return 3;
        if (sigprocmask(SIG_BLOCK, NULL, &after) || !sigismember(&after, SIGCHLD) ||
            waitpid(child, NULL, 0) != child)
            return 4;
    }
    if (epoll_pwait(epoll, &event, 1, 0, &during) || sigprocmask(SIG_SETMASK, &old, &after) ||
        !sigismember(&after, SIGCHLD))
        return 5;
    signal(SIGCHLD, SIG_DFL);
    return close(epoll) ? 6 : 0;
}

static volatile sig_atomic_t ppoll_signals;

static void ppoll_handler(int number)
{
    (void)number;
    ++ppoll_signals;
}

/* ppoll atomically swaps the signal mask so a signal pending before entry or
 * arriving during the wait interrupts with EINTR and restores the old mask. */
static int signal_during_ppoll(void)
{
    int fds[2];
    if (pipe(fds) != 0)
        return 1;
    struct pollfd pe = { .fd = fds[0], .events = POLLIN };
    struct sigaction action = { .sa_handler = ppoll_handler, .sa_flags = SA_RESTART };
    sigset_t blocked, old, during, after;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGCHLD);
    sigaddset(&blocked, SIGUSR1);
    sigemptyset(&during);
    ppoll_signals = 0;
    if (sigaction(SIGCHLD, &action, NULL) || sigaction(SIGUSR1, &action, NULL) ||
        sigprocmask(SIG_BLOCK, &blocked, &old))
        return 2;

    const struct timespec long_wait = { .tv_sec = 5, .tv_nsec = 0 };
    for (int round = 0; round < 2; ++round) {
        pid_t child = fork();
        if (child == 0) {
            /* First while the parent waits, then already pending before ppoll. */
            usleep(round ? 0 : 50000);
            _exit(0);
        }
        if (round)
            usleep(50000);
        if (child < 0 || ppoll_signals != round)
            return 3;
        errno = 0;
        if (ppoll(&pe, 1, &long_wait, &during) != -1 || errno != EINTR ||
            ppoll_signals != round + 1)
            return 4;
        if (sigprocmask(SIG_BLOCK, NULL, &after) || !sigismember(&after, SIGCHLD) ||
            !sigismember(&after, SIGUSR1) || waitpid(child, NULL, 0) != child)
            return 5;
    }

    /* Invalid timeout must fail with EINVAL without unmasking pending signals. */
    if (kill(getpid(), SIGUSR1) != 0)
        return 6;
    const struct timespec invalid[] = {
        { .tv_sec = -1, .tv_nsec = 0 },
        { .tv_sec = 0, .tv_nsec = -1 },
        { .tv_sec = 0, .tv_nsec = 1000000000L },
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        errno = 0;
        if (ppoll(&pe, 1, &invalid[i], &during) != -1 || errno != EINVAL || ppoll_signals != 2)
            return 7;
        if (sigprocmask(SIG_BLOCK, NULL, &after) || !sigismember(&after, SIGUSR1))
            return 8;
    }
    /* Now consume the pending SIGUSR1 atomically via ppoll. */
    errno = 0;
    if (ppoll(&pe, 1, &long_wait, &during) != -1 || errno != EINTR || ppoll_signals != 3 ||
        sigprocmask(SIG_BLOCK, NULL, &after) || !sigismember(&after, SIGUSR1))
        return 9;

    /* Zero timeout restores mask cleanly; huge valid timeout saturates without EINVAL. */
    const struct timespec zero = { 0, 0 };
    const struct timespec huge = { .tv_sec = INT64_MAX, .tv_nsec = 999999999L };
    if (ppoll(&pe, 1, &zero, &during) != 0 || sigprocmask(SIG_BLOCK, NULL, &after) ||
        !sigismember(&after, SIGCHLD))
        return 10;
    if (write(fds[1], "z", 1) != 1 || ppoll(&pe, 1, &huge, &during) != 1 ||
        !(pe.revents & POLLIN))
        return 11;
    if (sigprocmask(SIG_SETMASK, &old, &after) || !sigismember(&after, SIGCHLD))
        return 12;
    signal(SIGCHLD, SIG_DFL);
    signal(SIGUSR1, SIG_DFL);
    return close(fds[0]) || close(fds[1]) ? 13 : 0;
}

static void *thread_ids(void *ids)
{
    ((pid_t *)ids)[0] = getpid();
    ((pid_t *)ids)[1] = gettid();
    return NULL;
}

int main(int argc, char **argv)
{
    int result;
    uint32_t order = version_order();
    if (order != 0x9ca9fd70) {
        printf("strverscmp: %#x\n", order);
        return 1;
    }
    if ((result = tables()))
        return 10 + result;
    if ((result = locales()))
        return 20 + result;
    if ((result = path_descriptors()))
        return 30 + result;
    if ((result = stage9_extensions()))
        return 50 + result;
    if ((result = wide_strings()))
        return 80 + result;
    if ((result = math_functions()))
        return 100 + result;
    if ((result = shared_memory()))
        return 110 + result;
    if ((result = signal_during_epoll()))
        return 120 + result;
    if ((result = signal_during_ppoll()))
        return 160 + result;
    if ((result = signal_wait()))
        return 130 + result;
    if ((result = wide_format()))
        return 140 + result;
    if ((result = datagrams()))
        return 150 + result;
    if (getpagesize() != 4096 || SYS_getpid != 39)
        return 40;
    pthread_t thread;
    pid_t ids[2] = {0, 0};
    if (pthread_create(&thread, NULL, thread_ids, ids) || pthread_join(thread, NULL))
        return 42;
    if (gettid() != getpid() || ids[0] != getpid() || ids[1] <= 0 || ids[1] == getpid())
        return 43;
    /* The test gives the number of CPUs. */
    if (argc > 1 && sysconf(_SC_NPROCESSORS_ONLN) != atoi(argv[1]))
        return 41;
    puts("saeos C linux: PASS");
    return 0;
}
