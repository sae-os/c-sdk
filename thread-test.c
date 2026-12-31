/* Mutex ownership and detached threads. */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("thread-test: line %d: %s\n", __LINE__, #condition);        \
            exit(1);                                                           \
        }                                                                      \
    } while (0)

static pthread_mutex_t plain = PTHREAD_MUTEX_INITIALIZER, recursive, checked;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static long counter;
static int turn;
static _Atomic int finished, destroyed, freed;

static void *use_as_other(void *mutex)
{
    int locked = pthread_mutex_trylock(mutex);
    return (void *)(long)(locked * 100 + pthread_mutex_unlock(mutex));
}

/* What another thread gets from trylock and unlock: 0 if the mutex is free. */
static long other(pthread_mutex_t *mutex)
{
    pthread_t thread;
    void *result;
    CHECK(!pthread_create(&thread, NULL, use_as_other, mutex));
    CHECK(!pthread_join(thread, &result));
    return (long)result;
}

static void ownership(void)
{
    const long held = EBUSY * 100 + EPERM;
    pthread_mutexattr_t attr;
    CHECK(!pthread_mutexattr_init(&attr));
    CHECK(!pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE));
    CHECK(!pthread_mutex_init(&recursive, &attr));
    CHECK(!pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK));
    CHECK(!pthread_mutex_init(&checked, &attr));

    CHECK(!pthread_mutex_lock(&plain));
    CHECK(pthread_mutex_trylock(&plain) == EBUSY && other(&plain) == held);
    CHECK(pthread_mutex_destroy(&plain) == EBUSY);
    CHECK(!pthread_mutex_unlock(&plain) && pthread_mutex_unlock(&plain) == EPERM);
    CHECK(!other(&plain));

    for (int i = 0; i < 3; i++)
        CHECK(!pthread_mutex_lock(&recursive) && !pthread_mutex_trylock(&recursive));
    for (int i = 0; i < 6; i++)
        CHECK(other(&recursive) == held && !pthread_mutex_unlock(&recursive));
    CHECK(pthread_mutex_unlock(&recursive) == EPERM && !other(&recursive));

    CHECK(!pthread_mutex_lock(&checked) && pthread_mutex_lock(&checked) == EDEADLK);
    CHECK(pthread_mutex_trylock(&checked) == EBUSY && !pthread_mutex_unlock(&checked));

    /* A forked child can release what its parent's thread held. */
    int status;
    CHECK(!pthread_mutex_lock(&plain));
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0)
        _exit(pthread_mutex_unlock(&plain) || pthread_mutex_lock(&plain) ||
              pthread_mutex_unlock(&plain));
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    CHECK(!pthread_mutex_unlock(&plain));
}

static void *count(void *unused)
{
    for (int i = 0; i < 20000; i++) {
        pthread_mutex_lock(&recursive);
        pthread_mutex_lock(&recursive);
        long seen = counter;
        if (i % 512 == 0)
            sched_yield();
        counter = seen + 1;
        pthread_mutex_unlock(&recursive);
        pthread_mutex_unlock(&recursive);
    }
    return unused;
}

static void *alternate(void *argument)
{
    int self = (int)(long)argument;
    for (int i = 0; i < 5000; i++) {
        pthread_mutex_lock(&plain);
        while (turn != self)
            pthread_cond_wait(&changed, &plain);
        turn = !self;
        pthread_cond_signal(&changed);
        pthread_mutex_unlock(&plain);
    }
    return NULL;
}

struct shared {
    pthread_mutex_t mutex;
    int references;
};

/* The last user frees the mutex while the previous one may still be leaving. */
static void *release(void *argument)
{
    struct shared *shared = argument;
    pthread_mutex_lock(&shared->mutex);
    int last = --shared->references == 0;
    pthread_mutex_unlock(&shared->mutex);
    if (last) {
        CHECK(!pthread_mutex_destroy(&shared->mutex));
        free(shared);
        freed++;
    }
    return NULL;
}

static void run(int threads, void *(*start)(void *), void *argument, int numbered)
{
    pthread_t thread[4];
    for (long i = 0; i < threads; i++)
        CHECK(!pthread_create(&thread[i], NULL, start, numbered ? (void *)i : argument));
    for (int i = 0; i < threads; i++)
        CHECK(!pthread_join(thread[i], NULL));
}

static void contention(void)
{
    run(4, count, NULL, 0);
    CHECK(counter == 80000);
    run(2, alternate, NULL, 1);
    for (int i = 0; i < 200; i++) {
        struct shared *shared = malloc(sizeof *shared);
        CHECK(shared && !pthread_mutex_init(&shared->mutex, NULL));
        shared->references = 4;
        run(4, release, shared, 0);
    }
    CHECK(freed == 200);
}

static void sleep_ms(long ms)
{
    const struct timespec wait = { .tv_sec = ms / 1000, .tv_nsec = ms % 1000 * 1000000 };
    nanosleep(&wait, NULL);
}

static void wait_for(_Atomic int *value, int wanted)
{
    for (int i = 0; *value != wanted; i++) {
        CHECK(i < 10000);
        sleep_ms(1);
    }
}

static pthread_key_t key;
static void destroy(void *value)
{
    destroyed += (int)(long)value;
}

static void *work(void *argument)
{
    volatile char stack[32 * 1024];
    for (unsigned i = 0; i < sizeof stack; i += 512)
        stack[i] = 1;
    CHECK(!pthread_setspecific(key, (void *)1));
    if (argument == (void *)1)
        CHECK(!pthread_detach(pthread_self()) && pthread_detach(pthread_self()) == EINVAL);
    if (argument == (void *)2)
        sleep_ms(20);
    finished++;
    if (argument == (void *)3)
        pthread_exit(NULL);
    return NULL;
}

static int mappings(void)
{
    static char text[65536];
    int lines = 0;
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps)
        return -1;
    while (fgets(text, sizeof text, maps))
        lines++;
    fclose(maps);
    return lines;
}

static volatile sig_atomic_t signals;
static void on_signal(int signum)
{
    (void)signum;
    signals++;
}

static void detaching(int rounds)
{
    pthread_t thread;
    pthread_attr_t attr;
    void *result;
    CHECK(!pthread_key_create(&key, destroy));
    CHECK(!pthread_attr_init(&attr));
    CHECK(pthread_attr_setdetachstate(&attr, 7) == EINVAL);
    CHECK(!pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED));

    /* Detached while running, and after it has exited. */
    CHECK(!pthread_create(&thread, NULL, work, (void *)2));
    CHECK(!pthread_detach(thread));
    CHECK(pthread_join(thread, &result) == EINVAL);
    wait_for(&finished, 1);
    CHECK(!pthread_create(&thread, NULL, work, NULL));
    wait_for(&destroyed, 2);
    CHECK(!pthread_detach(thread));
    CHECK(pthread_detach(999999) == ESRCH && pthread_join(999999, NULL) == ESRCH);

    signal(SIGUSR1, on_signal);
    int before = 0;
    for (int i = 0; i < rounds; i++) {
        long mode = i % 4;
        int base = destroyed;
        for (int k = 0; k < 4; k++) {
            CHECK(!pthread_create(&thread, mode == 0 ? &attr : NULL, work, (void *)mode));
            if (mode >= 2)
                CHECK(!pthread_detach(thread));
            if (i % 8 == 0)
                kill(getpid(), SIGUSR1);
        }
        wait_for(&destroyed, base + 4);
        if (i == rounds / 2)
            before = mappings();
    }
    /* Exited threads must not pile up. A few may still wait for the reaper. */
    int after = mappings();
    CHECK(before > 0 && after <= before + 12);
    CHECK(finished == 2 + rounds * 4 && destroyed == finished && signals > 0);

    /* Joining still works, and returns the value. */
    CHECK(!pthread_create(&thread, NULL, use_as_other, &checked));
    CHECK(!pthread_join(thread, &result) && result == NULL);
}

/* Touches the given amount of its own stack, from the top down. */
static void *use_stack(void *size)
{
    size_t length = (size_t)size;
    volatile char *stack = __builtin_alloca(length);
    for (size_t i = length; i >= 4096; i -= 4096)
        stack[i - 1] = 1;
    stack[0] = 1;
    finished++;
    return (void *)(long)stack[0];
}

static void stacks(void)
{
    const size_t large = 4 << 20;
    pthread_t thread;
    pthread_attr_t attr;
    struct sched_param param = { .sched_priority = 1 };
    size_t size;
    int state, policy;
    void *result;

    CHECK(!pthread_attr_init(&attr) && !pthread_attr_getstacksize(&attr, &size) && size == 2 << 20);
    CHECK(pthread_attr_setstacksize(&attr, PTHREAD_STACK_MIN - 1) == EINVAL);
    CHECK(pthread_attr_setstacksize(&attr, SIZE_MAX) == EINVAL);
    CHECK(!pthread_create(&thread, NULL, use_stack, (void *)(1 << 20)));
    CHECK(!pthread_join(thread, &result) && result == (void *)1);

    /* The size and the detach state keep each other, in both orders. */
    CHECK(!pthread_attr_setstacksize(&attr, large));
    CHECK(!pthread_create(&thread, &attr, use_stack, (void *)(large - 65536)));
    CHECK(!pthread_join(thread, &result) && result == (void *)1);
    CHECK(!pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED));
    CHECK(!pthread_attr_getstacksize(&attr, &size) && size == large);
    CHECK(!pthread_attr_init(&attr) &&
          !pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED));
    CHECK(!pthread_attr_setstacksize(&attr, large - 1));
    CHECK(!pthread_attr_getstacksize(&attr, &size) && size == large);
    CHECK(!pthread_attr_getdetachstate(&attr, &state) && state == PTHREAD_CREATE_DETACHED);
    int before = finished;
    CHECK(!pthread_create(&thread, &attr, use_stack, (void *)(large - 65536)));
    CHECK(pthread_join(thread, &result) == EINVAL);
    wait_for(&finished, before + 1);

    CHECK(!pthread_getschedparam(pthread_self(), &policy, &param));
    CHECK(policy == SCHED_OTHER && param.sched_priority == 0);
    CHECK(!pthread_setschedparam(pthread_self(), SCHED_OTHER, &param));
    param.sched_priority = sched_get_priority_max(SCHED_FIFO);
    CHECK(param.sched_priority > sched_get_priority_min(SCHED_FIFO));
    CHECK(pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) == EPERM);
    CHECK(sched_get_priority_max(9) == -1 && errno == EINVAL);
}

int main(void)
{
    ownership();
    contention();
    detaching(200);
    stacks();
    puts("saeos C threads: PASS");
    return 0;
}
