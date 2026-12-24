#include <sys/types.h>
#include <errno.h>
#include <archive.h>

int __archive_create_child(
    const char *cmd,
    int *child_stdin,
    int *child_stdout,
    pid_t *out_child)
{
    (void)cmd;

    if (child_stdin)
        *child_stdin = -1;

    if (child_stdout)
        *child_stdout = -1;

    if (out_child)
        *out_child = -1;

    errno = ENOSYS;
    return ARCHIVE_FAILED;
}

void __archive_check_child(int in, int out)
{
    (void)in;
    (void)out;
}

pid_t waitpid(pid_t pid, int *status, int options)
{
    (void)pid;
    (void)status;
    (void)options;

    errno = ENOSYS;
    return -1;
}
