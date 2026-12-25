/* Functions that programs for Linux expect, such as ps of procps-ng. It
 * passes with glibc as well, which the expected values come from. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <search.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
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
    if (getpagesize() != 4096 || SYS_getpid != 39)
        return 40;
    /* The test gives the number of CPUs. */
    if (argc > 1 && sysconf(_SC_NPROCESSORS_ONLN) != atoi(argv[1]))
        return 41;
    puts("saeos C linux: PASS");
    return 0;
}
