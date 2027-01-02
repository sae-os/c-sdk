#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t exits;
static void child_exit(int signum)
{
    if (signum == SIGCHLD)
        ++exits;
}

/*
 * A stop and a continue neither end a timed wait nor extend it, and leave the
 * caller's signal mask alone.
 */
static int waits_across_stop(void)
{
    const struct timespec tick = { .tv_nsec = 200000000 };
    for (int kind = 0; kind < 4; ++kind) {
        pid_t child = fork();
        if (child < 0)
            return -1;
        if (child == 0) {
            const struct timespec wait = { .tv_nsec = 700000000 };
            struct timespec start, end;
            sigset_t blocked, empty, current;
            sigemptyset(&empty);
            sigemptyset(&blocked);
            sigaddset(&blocked, SIGUSR1);
            if (sigprocmask(SIG_SETMASK, &blocked, NULL) || clock_gettime(CLOCK_MONOTONIC, &start))
                _exit(1);
            int result = kind == 0 ? nanosleep(&wait, NULL)
                : kind == 1        ? poll(NULL, 0, 700)
                : kind == 2        ? pselect(0, NULL, NULL, NULL, &wait, &empty)
                                   : ppoll(NULL, 0, &wait, &empty);
            if (result || clock_gettime(CLOCK_MONOTONIC, &end) ||
                sigprocmask(SIG_SETMASK, NULL, &current) || !sigismember(&current, SIGUSR1))
                _exit(2);
            long elapsed = (end.tv_sec - start.tv_sec) * 1000 +
                (end.tv_nsec - start.tv_nsec) / 1000000;
            /* Starting over would take at least 1100 ms. */
            _exit(elapsed < 700 || elapsed >= 1050 ? 3 : 0);
        }
        int status;
        nanosleep(&tick, NULL);
        if (kill(child, SIGSTOP) || waitpid(child, &status, WUNTRACED) != child ||
            !WIFSTOPPED(status))
            return -1;
        nanosleep(&tick, NULL);
        if (kill(child, SIGCONT) || waitpid(child, &status, 0) != child ||
            !WIFEXITED(status) || WEXITSTATUS(status))
            return -1;
    }
    return 0;
}

static volatile sig_atomic_t broken_pipes;
static void broken_pipe(int signum)
{
    if (signum == SIGPIPE)
        ++broken_pipes;
}

/* Writing without a reader ends a program, unless it handles SIGPIPE. */
static int writes_to_broken_pipe(void)
{
    int fds[2], status;
    if (pipe(fds) || close(fds[0]))
        return -1;
    pid_t child = fork();
    if (child < 0)
        return -1;
    if (child == 0) {
        signal(SIGPIPE, SIG_DFL);
        (void)!write(fds[1], "x", 1);
        _exit(0);
    }
    if (waitpid(child, &status, 0) != child || !WIFSIGNALED(status) || WTERMSIG(status) != SIGPIPE)
        return -1;
    const struct sigaction action = { .sa_handler = broken_pipe };
    if (sigaction(SIGPIPE, &action, NULL))
        return -1;
    errno = 0;
    if (write(fds[1], "x", 1) != -1 || errno != EPIPE || broken_pipes != 1)
        return -1;
    signal(SIGPIPE, SIG_IGN);
    errno = 0;
    if (write(fds[1], "x", 1) != -1 || errno != EPIPE || broken_pipes != 1 || close(fds[1]))
        return -1;

    /* A socket raises it as well, except with MSG_NOSIGNAL. */
    if (sigaction(SIGPIPE, &action, NULL) || socketpair(AF_UNIX, SOCK_STREAM, 0, fds) ||
        close(fds[0]))
        return -1;
    errno = 0;
    if (send(fds[1], "x", 1, MSG_NOSIGNAL) != -1 || errno != EPIPE || broken_pipes != 1)
        return -1;
    errno = 0;
    if (send(fds[1], "x", 1, 0) != -1 || errno != EPIPE || broken_pipes != 2)
        return -1;
    return close(fds[1]);
}

/* Closing one direction ends the peer's input and leaves the other working. */
static int shuts_down_socket(void)
{
    int fds[2];
    char buffer[4];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) || send(fds[0], "ab", 2, 0) != 2 ||
        shutdown(fds[0], SHUT_WR))
        return -1;
    errno = 0;
    if (send(fds[0], "x", 1, MSG_NOSIGNAL) != -1 || errno != EPIPE)
        return -1;
    if (read(fds[1], buffer, 4) != 2 || read(fds[1], buffer, 4) != 0 ||
        write(fds[1], "c", 1) != 1 || read(fds[0], buffer, 4) != 1)
        return -1;
    errno = 0;
    if (shutdown(fds[0], 3) != -1 || errno != EINVAL)
        return -1;
    return close(fds[0]) || close(fds[1]);
}

static void returning_handler(int signum)
{
    if (signum == SIGABRT)
        (void)!write(3, "h", 1);
}

/* abort ends the process whatever it did with SIGABRT, but runs a handler once. */
static int aborts(void)
{
    for (int mode = 0; mode < 4; mode++) {
        int fds[2], status;
        char seen[4];
        if (pipe(fds))
            return -1;
        pid_t child = fork();
        if (child < 0)
            return -1;
        if (child == 0) {
            sigset_t only;
            if (dup2(fds[1], 3) != 3)
                _exit(1);
            if (fds[1] != 3)
                close(fds[1]);
            sigemptyset(&only);
            sigaddset(&only, SIGABRT);
            signal(SIGABRT, mode == 1 ? SIG_IGN : mode >= 2 ? returning_handler : SIG_DFL);
            if (mode == 3 && sigprocmask(SIG_BLOCK, &only, NULL))
                _exit(1);
            abort();
        }
        close(fds[1]);
        ssize_t handled = read(fds[0], seen, sizeof seen);
        if (close(fds[0]) || waitpid(child, &status, 0) != child || !WIFSIGNALED(status) ||
            WTERMSIG(status) != SIGABRT || handled != (mode >= 2))
            return -1;
    }
    return 0;
}

/* With SIG_IGN or SA_NOCLDWAIT, children leave no status. */
static int discards_children(void)
{
    for (int kind = 0; kind < 2; ++kind) {
        struct sigaction action = { .sa_handler = kind ? SIG_DFL : SIG_IGN,
                                    .sa_flags = kind ? SA_NOCLDWAIT : 0 };
        if (sigaction(SIGCHLD, &action, NULL))
            return 1;
        for (int i = 0; i < 20; ++i) {
            pid_t child = fork();
            if (child < 0)
                return 2;
            if (child == 0)
                _exit(i);
        }
        /* Ends when the last child is gone. */
        errno = 0;
        if (waitpid(-1, NULL, 0) != -1 || errno != ECHILD)
            return 3;
    }
    return signal(SIGCHLD, SIG_DFL) == SIG_ERR ? 4 : 0;
}

static int pty_round_trip(void)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0)
        return -1;

    int slave = -1, result = -1;
    char path[64], name[64];
    struct termios original, changed, observed;
    if (grantpt(master) || unlockpt(master) || ptsname_r(master, path, sizeof path))
        goto out;
    slave = open(path, O_RDWR | O_NOCTTY);
    if (slave < 0 || !isatty(slave) || ttyname_r(slave, name, sizeof name) ||
        strcmp(path, name) || tcgetattr(slave, &original))
        goto out;

    changed = original;
    changed.c_lflag ^= ECHO;
    if (tcsetattr(slave, TCSANOW, &changed) || tcgetattr(slave, &observed) ||
        observed.c_lflag != changed.c_lflag)
        goto out;
    if (tcsetattr(slave, TCSANOW, &original) || tcgetattr(slave, &observed) ||
        observed.c_lflag != original.c_lflag)
        goto out;
    result = 0;
out:
    if (slave >= 0)
        close(slave);
    close(master);
    return result;
}

static int ptr_in_range(const void *ptr, const void *base, size_t size)
{
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t b = (uintptr_t)base;
    return p >= b && p < b + size;
}

static int write_text_file(const char *path, const char *content)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    size_t len = strlen(content);
    ssize_t wrote = write(fd, content, len);
    return close(fd) || wrote != (ssize_t)len ? -1 : 0;
}

static int reentrant_accounts(void)
{
    int result = -1;
    int created_etc = mkdir("/etc", 0755) == 0;
    if (!created_etc && errno != EEXIST)
        return -1;
    if (write_text_file("/etc/passwd",
                        "root:!:0:0:root:/:/bin/sh\n"
                        "sae:!:1000:1000:SaeOS:/home/sae:/bin/sh\n"
                        "alice:!:1001:1001:Alice:/home/alice:/bin/sh\n") ||
        write_text_file("/etc/group",
                        "root:!:0:\n"
                        "wheel:!:10:sae,alice\n"
                        "users:!:1000:sae\n"))
        goto cleanup;

    /* Missing entries return 0 with *result = NULL and leave errno intact. */
    struct passwd pw1, pw2;
    struct passwd *res1 = &pw1, *res2 = &pw2;
    char buf1[128], buf2[128];
    errno = ENOSYS;
    if (getpwnam_r("missing", &pw1, buf1, sizeof buf1, &res1) != 0 || res1 != NULL ||
        errno != ENOSYS)
        goto cleanup;
    res1 = &pw1;
    if (getpwuid_r(9999, &pw1, buf1, sizeof buf1, &res1) != 0 || res1 != NULL || errno != ENOSYS)
        goto cleanup;

    /* Exact buffer sizing and short-buffer ERANGE checks. */
    const size_t sae_len = strlen("sae") + 1 + strlen("x") + 1 + 1 + strlen("/home/sae") + 1 +
        strlen("/bin/sh") + 1;
    res1 = &pw1;
    if (getpwnam_r("sae", &pw1, NULL, 0, &res1) != ERANGE || res1 != NULL || errno != ENOSYS)
        goto cleanup;
    res1 = &pw1;
    if (getpwnam_r("sae", &pw1, buf1, sae_len - 1, &res1) != ERANGE || res1 != NULL ||
        errno != ENOSYS)
        goto cleanup;
    if (getpwnam_r("sae", &pw1, buf1, sae_len, &res1) != 0 || res1 != &pw1 || errno != ENOSYS)
        goto cleanup;
    if (strcmp(pw1.pw_name, "sae") || pw1.pw_uid != 1000 || pw1.pw_gid != 1000 ||
        strcmp(pw1.pw_dir, "/home/sae") || strcmp(pw1.pw_shell, "/bin/sh") ||
        !ptr_in_range(pw1.pw_name, buf1, sae_len) || !ptr_in_range(pw1.pw_passwd, buf1, sae_len) ||
        !ptr_in_range(pw1.pw_gecos, buf1, sae_len) || !ptr_in_range(pw1.pw_dir, buf1, sae_len) ||
        !ptr_in_range(pw1.pw_shell, buf1, sae_len))
        goto cleanup;

    /* Reentrant calls keep independent lifetimes and do not clobber getpwnam(). */
    struct passwd *pw_static = getpwnam("root");
    if (!pw_static || strcmp(pw_static->pw_name, "root") || pw_static->pw_uid != 0)
        goto cleanup;
    if (getpwuid_r(1001, &pw2, buf2, sizeof buf2, &res2) != 0 || res2 != &pw2 ||
        strcmp(pw2.pw_name, "alice") || strcmp(pw2.pw_dir, "/home/alice") ||
        !ptr_in_range(pw2.pw_name, buf2, sizeof buf2))
        goto cleanup;
    if (strcmp(pw_static->pw_name, "root") || strcmp(pw1.pw_name, "sae") ||
        strcmp(pw1.pw_dir, "/home/sae"))
        goto cleanup;
    struct passwd *pw_other = getpwnam("alice");
    if (!pw_other || strcmp(pw_other->pw_name, "alice") || strcmp(pw1.pw_name, "sae") ||
        strcmp(pw2.pw_name, "alice"))
        goto cleanup;

    /* Group lookups: missing, ERANGE, unaligned buffer alignment, and lifetime. */
    struct group gr1, gr2;
    struct group *gres1 = &gr1, *gres2 = &gr2;
    char gbuf1[256], gbuf2[256];
    errno = ENOSYS;
    if (getgrnam_r("missing", &gr1, gbuf1, sizeof gbuf1, &gres1) != 0 || gres1 != NULL ||
        errno != ENOSYS)
        goto cleanup;
    gres1 = &gr1;
    if (getgrnam_r("wheel", &gr1, NULL, 0, &gres1) != ERANGE || gres1 != NULL || errno != ENOSYS)
        goto cleanup;
    gres1 = &gr1;
    if (getgrnam_r("wheel", &gr1, gbuf1 + 1, 16, &gres1) != ERANGE || gres1 != NULL ||
        errno != ENOSYS)
        goto cleanup;
    struct group *gr_static = getgrnam("root");
    if (!gr_static || strcmp(gr_static->gr_name, "root") || gr_static->gr_mem[0] != NULL)
        goto cleanup;
    if (getgrnam_r("wheel", &gr1, gbuf1 + 1, sizeof gbuf1 - 1, &gres1) != 0 || gres1 != &gr1 ||
        errno != ENOSYS)
        goto cleanup;
    if (strcmp(gr1.gr_name, "wheel") || gr1.gr_gid != 10 ||
        ((uintptr_t)gr1.gr_mem % sizeof(char *)) != 0 ||
        !ptr_in_range(gr1.gr_name, gbuf1 + 1, sizeof gbuf1 - 1) ||
        !ptr_in_range(gr1.gr_mem, gbuf1 + 1, sizeof gbuf1 - 1) || !gr1.gr_mem[0] ||
        !gr1.gr_mem[1] || gr1.gr_mem[2] != NULL || strcmp(gr1.gr_mem[0], "sae") ||
        strcmp(gr1.gr_mem[1], "alice"))
        goto cleanup;
    if (getgrgid_r(1000, &gr2, gbuf2, sizeof gbuf2, &gres2) != 0 || gres2 != &gr2 ||
        strcmp(gr2.gr_name, "users") || !gr2.gr_mem[0] || strcmp(gr2.gr_mem[0], "sae") ||
        gr2.gr_mem[1] != NULL)
        goto cleanup;
    if (strcmp(gr_static->gr_name, "root") || strcmp(gr1.gr_name, "wheel") ||
        strcmp(gr1.gr_mem[1], "alice"))
        goto cleanup;
    if (!getgrnam("users") || strcmp(gr1.gr_name, "wheel") || strcmp(gr1.gr_mem[0], "sae") ||
        strcmp(gr2.gr_name, "users"))
        goto cleanup;

    result = 0;
cleanup:
    unlink("/etc/passwd");
    unlink("/etc/group");
    if (created_etc)
        rmdir("/etc");
    return result;
}

int main(void)
{
    struct sigaction action = { .sa_handler = child_exit, .sa_flags = SA_RESTART };
    sigset_t blocked, empty, current;
    sigemptyset(&blocked);
    sigemptyset(&empty);
    sigaddset(&blocked, SIGCHLD);
    if (sigaction(SIGCHLD, &action, NULL) || sigprocmask(SIG_BLOCK, &blocked, NULL))
        return 1;

    int fds[2];
    if (pipe(fds) || fcntl(fds[0], F_SETFD, FD_CLOEXEC) ||
        fcntl(fds[0], F_GETFD) != FD_CLOEXEC)
        return 2;
    pid_t child = fork();
    if (child < 0)
        return 3;
    if (child == 0) {
        close(fds[0]);
        _exit(42);
    }
    close(fds[1]);
    char buffer;
    if (read(fds[0], &buffer, 1) != 0 || exits != 0)
        return 4;
    const struct timespec timeout = { .tv_sec = 2 };
    errno = 0;
    if (pselect(0, NULL, NULL, NULL, &timeout, &empty) != -1 || errno != EINTR || exits != 1)
        return 5;
    if (sigprocmask(SIG_SETMASK, NULL, &current) || !sigismember(&current, SIGCHLD))
        return 6;
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(fds[0], &readable);
    if (pselect(fds[0] + 1, &readable, NULL, NULL, &timeout, &empty) != 1 ||
        !FD_ISSET(fds[0], &readable))
        return 7;
    int status;
    if (waitpid(child, &status, WNOHANG) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 42)
        return 8;
    errno = 0;
    if (waitpid(-1, &status, WNOHANG) != -1 || errno != ECHILD || close(fds[0]))
        return 9;

    if (sigprocmask(SIG_SETMASK, &empty, NULL) || pipe(fds))
        return 10;
    child = fork();
    if (child < 0)
        return 11;
    if (child == 0) {
        close(fds[0]);
        const struct timespec short_wait = { .tv_nsec = 100000000 };
        nanosleep(&short_wait, NULL);
        _exit(0);
    }
    pid_t writer = fork();
    if (writer < 0)
        return 12;
    if (writer == 0) {
        close(fds[0]);
        const struct timespec later = { .tv_nsec = 300000000 };
        nanosleep(&later, NULL);
        if (write(fds[1], "x", 1) != 1)
            _exit(1);
        _exit(0);
    }
    close(fds[1]);
    if (read(fds[0], &buffer, 1) != 1 || buffer != 'x' || exits < 2 ||
        waitpid(child, &status, 0) != child || waitpid(writer, &status, 0) != writer ||
        !WIFEXITED(status) || WEXITSTATUS(status))
        return 13;
    child = fork();
    if (child < 0)
        return 14;
    if (child == 0) {
        nanosleep(&timeout, NULL);
        _exit(1);
    }
    if (kill(child, SIGTERM) || waitpid(child, &status, 0) != child ||
        !WIFSIGNALED(status) || WTERMSIG(status) != SIGTERM)
        return 15;

    /* Stop, continue, and end a process group, as a shell does. */
    child = fork();
    if (child < 0)
        return 16;
    if (child == 0) {
        setpgid(0, 0);
        for (;;)
            nanosleep(&timeout, NULL);
    }
    if (setpgid(child, child) || killpg(child, SIGSTOP) ||
        waitpid(child, &status, WUNTRACED) != child || !WIFSTOPPED(status) ||
        WSTOPSIG(status) != SIGSTOP)
        return 17;
    if (killpg(child, SIGCONT) || waitpid(child, &status, WCONTINUED) != child ||
        !WIFCONTINUED(status))
        return 18;
    if (killpg(child, SIGKILL) || waitpid(child, &status, 0) != child ||
        !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL)
        return 19;
    errno = 0;
    if (killpg(-1, 0) != -1 || errno != EINVAL)
        return 20;
    if (waits_across_stop())
        return 21;
    if (strcmp(strsignal(SIGSTOP), "Stopped (signal)") || strcmp(strsignal(SIGTSTP), "Stopped"))
        return 22;
    if (writes_to_broken_pipe())
        return 23;
    if (aborts())
        return 24;
    if (shuts_down_socket())
        return 25;
    if (discards_children())
        return 26;
    if (pty_round_trip())
        return 27;
    if (reentrant_accounts())
        return 28;
    puts("saeos C process: PASS");
    return 0;
}
