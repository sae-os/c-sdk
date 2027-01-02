// The C library beside fork, threads, symbolic links and TCP. This runs as
// the first process, so each test gets a process of its own.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            printf("libc-test: line %d, errno %d: %s\n", __LINE__, errno, #condition); \
            _exit(1); \
        } \
    } while (0)

/* Wait for `child`, but not forever: a hang is one of the failures. */
static int finish(pid_t child)
{
    int status;
    CHECK(child > 0);
    for (int i = 0; i < 10000; i++) {
        pid_t done = waitpid(child, &status, WNOHANG);
        CHECK(done >= 0);
        if (done)
            return status;
        nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
    }
    kill(child, SIGKILL);
    waitpid(child, &status, 0);
    printf("libc-test: process %d hangs\n", (int)child);
    return -1;
}

/* Three threads that use the heap all the time. */
static atomic_int stop;

static void *churn(void *number)
{
    unsigned char mark = (unsigned char)(uintptr_t)number;
    while (!stop) {
        unsigned char *block = malloc(64);
        CHECK(block && !((uintptr_t)block & 15));
        memset(block, mark, 64);
        for (int i = 0; i < 64; i++)
            CHECK(block[i] == mark);
        free(block);
    }
    return NULL;
}

static void with_threads(void (*body)(void))
{
    pthread_t threads[3];
    for (uintptr_t i = 0; i < 3; i++)
        CHECK(!pthread_create(&threads[i], NULL, churn, (void *)(i + 1)));
    body();
    stop = 1;
    for (int i = 0; i < 3; i++)
        CHECK(!pthread_join(threads[i], NULL));
}

/* Every fork makes all pages copy-on-write again under the threads. */
static void fork_often(void)
{
    for (int i = 0; i < 600; i++) {
        pid_t child = fork();
        if (!child)
            _exit(0);
        int status;
        CHECK(waitpid(child, &status, 0) == child && !status);
    }
}

static void test_fork_memory(void) { with_threads(fork_often); }

static void heap_in_child(void)
{
    for (int i = 0; i < 300; i++) {
        pid_t child = fork();
        if (!child) {
            void *block = malloc(100);
            free(block);
            _exit(!block);
        }
        CHECK(!finish(child));
    }
}

static void test_fork_heap(void) { with_threads(heap_in_child); }

static void exec_by_name(void)
{
    char *argv[] = { "libc", "exit", NULL };
    for (int i = 0; i < 300; i++) {
        pid_t child = fork();
        if (!child) {
            if (i & 1)
                execlp("libc", "libc", "exit", (char *)NULL);
            else
                execvp("libc", argv);
            _exit(99);
        }
        CHECK(!finish(child));
    }
}

static void test_exec(void)
{
    static char name[PATH_MAX + 10];
    char *argv[] = { "x", NULL };
    CHECK(!setenv("PATH", "/nowhere:/test", 1));
    with_threads(exec_by_name);
    errno = 0;
    CHECK(execvp("missing", argv) == -1 && errno == ENOENT);
    memset(name, 'a', sizeof(name) - 1);
    errno = 0;
    CHECK(execvp(name, argv) == -1 && errno == ENAMETOOLONG);
}

static void test_alignment(void)
{
    static const size_t cases[][2] = {
        { 100, 4096 }, { 100, 8192 }, { 65536, 8192 },
        { 100, 65536 }, { 1 << 20, 1 << 21 }, { 300000, 1 << 17 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        size_t size = cases[i][0], align = cases[i][1];
        for (int round = 0; round < 20; round++) {
            void *block = NULL;
            CHECK(!posix_memalign(&block, align, size));
            CHECK(block && !((uintptr_t)block & (align - 1)));
            memset(block, 0x5a, size);
            free(block);
        }
    }
    void *block;
    CHECK(posix_memalign(&block, (size_t)1 << 62, 1) == ENOMEM);
    CHECK(posix_memalign(&block, 24, 1) == EINVAL);
}

static void resolves(const char *path, const char *expected)
{
    char output[PATH_MAX];
    errno = 0;
    char *result = realpath(path, output);
    if (!result || strcmp(result, expected))
        printf("libc-test: %s gives %s, not %s\n", path, result ? result : "nothing", expected);
    CHECK(result && !strcmp(result, expected));
}

static void fails(const char *path, int error)
{
    errno = 0;
    CHECK(!realpath(path, NULL) && errno == error);
}

static void test_realpath(void)
{
    CHECK(!mkdir("/tmp", 0755) || errno == EEXIST);
    CHECK(!mkdir("/tmp/real", 0755) && !mkdir("/tmp/real/deep", 0755));
    CHECK(!symlink("/tmp/real", "/tmp/absolute"));
    CHECK(!symlink("real/deep", "/tmp/relative"));
    CHECK(!symlink("../..", "/tmp/real/deep/up"));
    CHECK(!symlink("relative/.", "/tmp/chain"));
    CHECK(!symlink("loop", "/tmp/loop"));
    CHECK(!symlink("gone", "/tmp/dangling"));
    FILE *file = fopen("/tmp/real/file", "w");
    CHECK(file && !fclose(file));

    resolves("/", "/");
    resolves("//tmp/./real/../real/", "/tmp/real");
    resolves("/tmp/absolute", "/tmp/real");
    resolves("/tmp/absolute/deep", "/tmp/real/deep");
    resolves("/tmp/relative", "/tmp/real/deep");
    /* ".." belongs to where the link leads, not to where it lies. */
    resolves("/tmp/relative/..", "/tmp/real");
    resolves("/tmp/relative/up/absolute/file", "/tmp/real/file");
    resolves("/tmp/chain", "/tmp/real/deep");
    resolves("/../..", "/");
    CHECK(!chdir("/tmp/real/deep"));
    resolves(".", "/tmp/real/deep");
    resolves("../file", "/tmp/real/file");
    CHECK(!chdir("/"));
    resolves("tmp/relative", "/tmp/real/deep");

    fails("", ENOENT);
    fails("/tmp/missing", ENOENT);
    fails("/tmp/dangling", ENOENT);
    fails("/tmp/loop", ELOOP);
    fails("/tmp/real/file/", ENOTDIR);
    fails("/tmp/real/file/..", ENOTDIR);
}

static void raise_nothing(int number)
{
    (void)number;
    CHECK(!"no SIGPIPE was wanted");
}

/* QEMU answers on this address with `cat`. */
static void test_tcp(void)
{
    struct sockaddr_in peer = { .sin_family = AF_INET, .sin_port = htons(7) };
    static char sent[20000], got[20000];
    size_t out = 0, in = 0;

    CHECK(inet_pton(AF_INET, "10.0.2.100", &peer.sin_addr) == 1);
    signal(SIGPIPE, raise_nothing);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    CHECK(!connect(fd, (struct sockaddr *)&peer, sizeof(peer)));
    CHECK(recv(fd, got, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    for (size_t i = 0; i < sizeof(sent); i++)
        sent[i] = (char)(i * 7 + i / 256);
    while (in < sizeof(sent)) {
        if (out < sizeof(sent)) {
            ssize_t count = send(fd, sent + out, sizeof(sent) - out, MSG_NOSIGNAL);
            CHECK(count > 0);
            out += (size_t)count;
        }
        /* Two buffers: the data has to go on in the second. */
        size_t left = sizeof(got) - in, first = left > 10 ? 10 : left;
        struct iovec parts[] = { { got + in, first }, { got + in + first, left - first } };
        struct msghdr message = { .msg_iov = parts, .msg_iovlen = 2 };
        ssize_t count = in & 1 ? recv(fd, got + in, left, 0) : recvmsg(fd, &message, 0);
        CHECK(count > 0);
        in += (size_t)count;
    }
    CHECK(!memcmp(sent, got, sizeof(sent)));
    CHECK(send(fd, sent, 0, 0) == 0 && recv(fd, got, 0, 0) == 0);
    CHECK(!shutdown(fd, SHUT_WR));
    CHECK(send(fd, sent, 1, MSG_NOSIGNAL) == -1 && errno == EPIPE);
    CHECK(recv(fd, got, sizeof(got), 0) == 0);
    CHECK(!close(fd));
    CHECK(send(0, sent, 1, 0) == -1 && errno == ENOTSOCK);
    CHECK(recv(0, got, 1, 0) == -1 && errno == ENOTSOCK);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*body)(void);
    } tests[] = {
        { "memory of threads beside fork", test_fork_memory },
        { "heap after fork", test_fork_heap },
        { "exec by name", test_exec },
        { "alignment", test_alignment },
        { "realpath", test_realpath },
        { "send and recv on TCP", test_tcp },
    };
    int failed = 0;

    if (argc > 1 && !strcmp(argv[1], "exit"))
        return 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (size_t i = 0; i < sizeof(tests) / sizeof(*tests); i++) {
        pid_t child = fork();
        if (!child) {
            tests[i].body();
            _exit(0);
        }
        int status;
        CHECK(waitpid(child, &status, 0) == child);
        printf("libc-test: %s: %s\n", tests[i].name, status ? "FAIL" : "ok");
        failed += !!status;
    }
    printf("libc-test: %s\n", failed ? "FAIL" : "all PASS");
    return !!failed;
}
