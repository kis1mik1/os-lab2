#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "proclaunch.h"

#ifdef _WIN32

#include <stdlib.h>
#include <string.h>
#include <windows.h>

static char *append_argument(char *out, const char *argument)
{
    *out++ = '"';
    for (;;) {
        const char *slashes = argument;
        while (*argument == '\\') {
            *out++ = *argument++;
        }

        if (*argument == '"' || *argument == '\0') {
            while (slashes < argument) {
                *out++ = *slashes++;
            }
        }

        if (*argument == '\0') {
            break;
        }
        if (*argument == '"') {
            *out++ = '\\';
        }
        *out++ = *argument++;
    }
    *out++ = '"';
    return out;
}

static char *make_command_line(const char *const argv[])
{
    size_t program_length = strlen(argv[0]);
    size_t capacity = program_length + 3;
    for (size_t i = 1; argv[i] != NULL; ++i) {
        size_t length = strlen(argv[i]);
        if (capacity > SIZE_MAX - 3 || length > (SIZE_MAX - capacity - 3) / 2) {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            return NULL;
        }
        capacity += 2 * length + 3;
    }

    char *command = malloc(capacity);
    if (command == NULL) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }

    char *out = command;
    *out++ = '"';
    memcpy(out, argv[0], program_length);
    out += program_length;
    *out++ = '"';
    for (size_t i = 1; argv[i] != NULL; ++i) {
        *out++ = ' ';
        out = append_argument(out, argv[i]);
    }
    *out = '\0';
    return command;
}

int pl_start(const char *const argv[], pl_process *proc)
{
    if (proc == NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    *proc = (pl_process){0, 0};
    if (argv == NULL || argv[0] == NULL || argv[0][0] == '\0'
        || strchr(argv[0], '"') != NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }

    char *command = make_command_line(argv);
    if (command == NULL) {
        return -1;
    }

    STARTUPINFOA startup = {0};
    PROCESS_INFORMATION process;
    startup.cb = sizeof startup;
    BOOL started = CreateProcessA(NULL, command, NULL, NULL, FALSE, 0,
                                  NULL, NULL, &startup, &process);
    if (!started) {
        DWORD error = GetLastError();
        free(command);
        SetLastError(error);
        return -1;
    }

    free(command);
    CloseHandle(process.hThread);
    proc->handle = (intptr_t)process.hProcess;
    proc->pid = (long)process.dwProcessId;
    return 0;
}

static int process_status(pl_process *proc, int *exit_code, DWORD timeout)
{
    if (proc == NULL || proc->handle == 0 || exit_code == NULL) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }

    HANDLE handle = (HANDLE)proc->handle;
    DWORD result = WaitForSingleObject(handle, timeout);
    if (result == WAIT_TIMEOUT) {
        return 0;
    }
    if (result != WAIT_OBJECT_0) {
        return -1;
    }

    DWORD code;
    BOOL got_code = GetExitCodeProcess(handle, &code);
    DWORD error = got_code ? ERROR_SUCCESS : GetLastError();
    if (!CloseHandle(handle)) {
        return -1;
    }
    *proc = (pl_process){0, 0};
    if (!got_code) {
        SetLastError(error);
        return -1;
    }

    *exit_code = (int)code;
    return 1;
}

int pl_wait(pl_process *proc, int *exit_code)
{
    return process_status(proc, exit_code, INFINITE) == 1 ? 0 : -1;
}

int pl_poll(pl_process *proc, int *exit_code)
{
    return process_status(proc, exit_code, 0);
}

#else

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

static pid_t wait_for_pid(pid_t pid, int *status, int options)
{
    pid_t result;
    do {
        result = waitpid(pid, status, options);
    } while (result == -1 && errno == EINTR);
    return result;
}

int pl_start(const char *const argv[], pl_process *proc)
{
    if (proc == NULL) {
        errno = EINVAL;
        return -1;
    }
    *proc = (pl_process){0, 0};
    if (argv == NULL || argv[0] == NULL || argv[0][0] == '\0') {
        errno = EINVAL;
        return -1;
    }

    int channel[2];
    if (pipe(channel) == -1) {
        return -1;
    }

    int result;
    do {
        result = fcntl(channel[1], F_SETFD, FD_CLOEXEC);
    } while (result == -1 && errno == EINTR);
    if (result == -1) {
        int error = errno;
        close(channel[0]);
        close(channel[1]);
        errno = error;
        return -1;
    }

    pid_t pid = fork();
    if (pid == -1) {
        int error = errno;
        close(channel[0]);
        close(channel[1]);
        errno = error;
        return -1;
    }
    if (pid == 0) {
        close(channel[0]);
        execvp(argv[0], (char *const *)argv);
        int error = errno;
        ssize_t written;
        do {
            written = write(channel[1], &error, sizeof error);
        } while (written == -1 && errno == EINTR);
        _exit(127);
    }

    close(channel[1]);
    int error;
    ssize_t received;
    do {
        received = read(channel[0], &error, sizeof error);
    } while (received == -1 && errno == EINTR);
    int read_error = errno;
    close(channel[0]);

    if (received == 0) {
        proc->pid = (long)pid;
        return 0;
    }
    if (received != (ssize_t)sizeof error) {
        error = received == -1 ? read_error : EIO;
        kill(pid, SIGKILL);
    }
    wait_for_pid(pid, NULL, 0);
    errno = error;
    return -1;
}

static int process_status(pl_process *proc, int *exit_code, int options)
{
    if (proc == NULL || proc->pid <= 0 || exit_code == NULL) {
        errno = EINVAL;
        return -1;
    }

    for (;;) {
        int status;
        pid_t result = wait_for_pid((pid_t)proc->pid, &status, options);
        if (result == -1 && errno == ECHILD) {
            *proc = (pl_process){0, 0};
        }
        if (result <= 0) {
            return (int)result;
        }

        if (WIFEXITED(status)) {
            *exit_code = WEXITSTATUS(status);
            break;
        }
        if (WIFSIGNALED(status)) {
            *exit_code = 128 + WTERMSIG(status);
            break;
        }
    }

    *proc = (pl_process){0, 0};
    return 1;
}

int pl_wait(pl_process *proc, int *exit_code)
{
    return process_status(proc, exit_code, 0) == 1 ? 0 : -1;
}

int pl_poll(pl_process *proc, int *exit_code)
{
    return process_status(proc, exit_code, WNOHANG);
}

#endif
