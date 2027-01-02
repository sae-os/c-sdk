#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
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
    for (int kind = 0; kind < 3; ++kind) {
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
                                   : pselect(0, NULL, NULL, NULL, &wait, &empty);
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
    puts("saeos C process: PASS");
    return 0;
}
