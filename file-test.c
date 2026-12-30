#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int stop_at_error(const char *path, int error)
{
    (void)path;
    return error;
}

/* glob: patterns in directories, order, flags and errors. */
static int finds(void)
{
    static const char *const files[] = {
        "/data/g/b.conf", "/data/g/a.conf", "/data/g/.hidden.conf", "/data/g/a*.txt", "/data/g/sub/c.conf",
    };
    glob_t result = { .gl_offs = 2 };
    if (mkdir("/data/g", 0755) || mkdir("/data/g/sub", 0755))
        return 1;
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        FILE *file = fopen(files[i], "w");
        if (!file || fclose(file))
            return 2;
    }
    if (glob("/data/g/*.conf", GLOB_DOOFFS, NULL, &result) || result.gl_pathc != 2 ||
        result.gl_pathv[0] || result.gl_pathv[1] || strcmp(result.gl_pathv[2], files[1]) ||
        strcmp(result.gl_pathv[3], files[0]) || result.gl_pathv[4])
        return 3;
    if (glob("/data/*/s*/[!x].conf", GLOB_DOOFFS | GLOB_APPEND, NULL, &result) ||
        result.gl_pathc != 3 || strcmp(result.gl_pathv[4], files[4]) || result.gl_pathv[5])
        return 4;
    globfree(&result);
    if (glob("/data/g/s*", GLOB_MARK, NULL, &result) || result.gl_pathc != 1 ||
        strcmp(result.gl_pathv[0], "/data/g/sub/"))
        return 5;
    globfree(&result);
    if (glob("/data/g/a\\*.txt", 0, NULL, &result) || strcmp(result.gl_pathv[0], files[3]))
        return 6;
    globfree(&result);
    if (glob("/data/g/none*", 0, stop_at_error, &result) != GLOB_NOMATCH || result.gl_pathc)
        return 7;
    globfree(&result);
    if (glob("none*", GLOB_NOCHECK, NULL, &result) || strcmp(result.gl_pathv[0], "none*"))
        return 8;
    globfree(&result);
    if (setenv("HOME", "/data/g", 1) || glob("~/sub/*", GLOB_TILDE, NULL, &result) ||
        result.gl_pathc != 1 || strcmp(result.gl_pathv[0], files[4]))
        return 9;
    globfree(&result);
    return 0;
}

int main(void)
{
    unsigned char source[17891];
    unsigned char block[721];
    unsigned char check[sizeof source];
    for (size_t i = 0; i < sizeof source; ++i)
        source[i] = (unsigned char)(i * 91 + (i >> 3));

    if (mkdir("/data", 0755))
        return 1;
    FILE *input = fopen("/data/source", "w+b");
    if (!input || fwrite(source, 1, sizeof source, input) != sizeof source ||
        ftell(input) != sizeof source || fseek(input, 0, SEEK_SET))
        return 2;
    FILE *copy = fopen("/data/output", "w+");
    if (!copy)
        return 3;
    size_t count, total = 0;
    while ((count = fread(block, 1, sizeof block, input)) != 0) {
        if (fwrite(block, 1, count, copy) != count)
            return 4;
        total += count;
    }
    if (!feof(input) || ferror(input) || total != sizeof source ||
        fseek(copy, 0, SEEK_SET) || fread(check, 1, sizeof check, copy) != sizeof check ||
        memcmp(source, check, sizeof source))
        return 5;
    struct stat information;
    if (fstat(fileno(copy), &information) || information.st_size != sizeof source ||
        !S_ISREG(information.st_mode) || information.st_mtim.tv_sec <= 0 ||
        information.st_mtim.tv_nsec < 0 || information.st_mtim.tv_nsec >= 1000000000)
        return 6;
    if (ftruncate(fileno(copy), 100) || fstat(fileno(copy), &information) ||
        information.st_size != 100 || fclose(copy) || fclose(input))
        return 7;
    DIR *dir = opendir("/data");
    if (!dir)
        return 8;
    int found = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        found |= !strcmp(entry->d_name, "source") ? 1 : 0;
        found |= !strcmp(entry->d_name, "output") ? 2 : 0;
    }
    if (closedir(dir) || found != 3)
        return 9;
    FILE *output_only = fopen("/data/output", "w");
    errno = 0;
    if (!output_only || fread(block, 1, sizeof block, output_only) != 0 ||
        !ferror(output_only) || feof(output_only) || errno != EBADF ||
        fclose(output_only))
        return 10;
    char formatting[7];
    char *end;
    int (*volatile format)(char *, size_t, const char *, ...) = snprintf;
    if (format(formatting, sizeof formatting, "%#08x:%.*s", 0x1234U, 2, "test") != 11 ||
        strcmp(formatting, "0x0012") || strtol(" -0x10!", &end, 0) != -16 || *end != '!')
        return 11;
    time_t epoch = 0;
    char stamp[24];
    if (!gmtime(&epoch) || strftime(stamp, sizeof stamp, "%F %T", gmtime(&epoch)) != 19 ||
        strcmp(stamp, "1970-01-01 00:00:00"))
        return 12;
    int fd = open("/data/output", O_WRONLY);
    if (fd < 0 || write(fd, "ab", 2) != 2 || lseek(fd, 0, SEEK_SET) < 0)
        return 13;
    FILE *appended = fdopen(fd, "a");
    if (!appended || fputc('c', appended) == EOF || fclose(appended))
        return 14;
    fd = open("/data/output", O_RDONLY);
    if (fd < 0 || read(fd, block, 3) != 3 || memcmp(block, "abc", 3) || close(fd))
        return 15;
    int failed = finds();
    if (failed) {
        printf("saeos C files: glob step %d failed\n", failed);
        return 16;
    }
    printf("saeos C files: %s (%zu bytes)\n", "PASS", total);
    return 0;
}
