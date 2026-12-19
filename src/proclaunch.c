#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include "proclaunch.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32

#include <windows.h>

static int needs_quotes(const char *s) {
    if (*s == '\0') return 1;
    for (; *s; s++) {
        if (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\v' || *s == '"')
            return 1;
    }
    return 0;
}
static char *build_cmdline(const char *const argv[]) {
    size_t cap = 1;
    size_t i;
    char *buf, *p;

    for (i = 0; argv[i] != NULL; i++)
        cap += 2 * strlen(argv[i]) + 3;

    buf = (char *)malloc(cap);
    if (buf == NULL) return NULL;
    p = buf;

    for (i = 0; argv[i] != NULL; i++) {
        const char *s = argv[i];

        if (i > 0) *p++ = ' ';

        if (!needs_quotes(s)) {
            size_t n = strlen(s);
            memcpy(p, s, n);
            p += n;
            continue;
        }

        *p++ = '"';
        for (;;) {
            size_t backslashes = 0;

            while (*s == '\\') {
                backslashes++;
                s++;
            }

            if (*s == '\0') {
                memset(p, '\\', backslashes * 2);
                p += backslashes * 2;
                break;
            } else if (*s == '"') {
                memset(p, '\\', backslashes * 2 + 1);
                p += backslashes * 2 + 1;
                *p++ = '"';
            } else {
                memset(p, '\\', backslashes);
                p += backslashes;
                *p++ = *s;
            }
            s++;
        }
        *p++ = '"';
    }
    *p = '\0';
    return buf;
}

int pl_start(const char *const argv[], pl_process *proc) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    char *cmd;
    BOOL ok;

    if (argv == NULL || argv[0] == NULL || proc == NULL) return -1;

    cmd = build_cmdline(argv);
    if (cmd == NULL) return -1;

    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    ZeroMemory(&pi, sizeof pi);

    ok = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    free(cmd);
    if (!ok) return -1;
    CloseHandle(pi.hThread);
    proc->handle = (intptr_t)pi.hProcess;
    proc->pid = (long)pi.dwProcessId;
    return 0;
}

static int finish(pl_process *proc, int *exit_code) {
    HANDLE h = (HANDLE)proc->handle;
    DWORD code = 0;
    BOOL ok = GetExitCodeProcess(h, &code);

    CloseHandle(h);
    proc->handle = 0;
    if (!ok) return -1;
    if (exit_code != NULL) *exit_code = (int)code;
    return 0;
}

int pl_wait(pl_process *proc, int *exit_code) {
    HANDLE h;

    if (proc == NULL || proc->handle == 0) return -1;
    h = (HANDLE)proc->handle;

    if (WaitForSingleObject(h, INFINITE) != WAIT_OBJECT_0) return -1;
    return finish(proc, exit_code);
}

int pl_poll(pl_process *proc, int *exit_code) {
    HANDLE h;
    DWORD r;

    if (proc == NULL || proc->handle == 0) return -1;
    h = (HANDLE)proc->handle;

    r = WaitForSingleObject(h, 0);
    if (r == WAIT_TIMEOUT) return 0;
    if (r != WAIT_OBJECT_0) return -1;
    return finish(proc, exit_code) == 0 ? 1 : -1;
}

#else

#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int pl_start(const char *const argv[], pl_process *proc) {
    int errpipe[2];
    pid_t pid;
    int child_errno = 0;
    ssize_t n;

    if (argv == NULL || argv[0] == NULL || proc == NULL) return -1;
    if (pipe(errpipe) != 0) return -1;
    fcntl(errpipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);

    pid = fork();
    if (pid < 0) {
        close(errpipe[0]);
        close(errpipe[1]);
        return -1;
    }

    if (pid == 0) {
        int e;
        ssize_t w;

        execvp(argv[0], (char *const *)argv);
        e = errno;
        w = write(errpipe[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }

    close(errpipe[1]);

    do {
        n = read(errpipe[0], &child_errno, sizeof child_errno);
    } while (n < 0 && errno == EINTR);
    close(errpipe[0]);

    if (n > 0) {
        int st;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
        return -1;
    }

    proc->pid = (long)pid;
    proc->handle = 0;
    return 0;
}

static int decode_status(int status) {
    if (WIFEXITED(status))   return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return status;
}

int pl_wait(pl_process *proc, int *exit_code) {
    int status;
    pid_t r;

    if (proc == NULL || proc->pid <= 0) return -1;

    do {
        r = waitpid((pid_t)proc->pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    if (r < 0) return -1;

    proc->pid = 0;
    if (exit_code != NULL) *exit_code = decode_status(status);
    return 0;
}

int pl_poll(pl_process *proc, int *exit_code) {
    int status;
    pid_t r;

    if (proc == NULL || proc->pid <= 0) return -1;

    do {
        r = waitpid((pid_t)proc->pid, &status, WNOHANG);
    } while (r < 0 && errno == EINTR);

    if (r < 0) return -1;
    if (r == 0) return 0;

    proc->pid = 0;
    if (exit_code != NULL) *exit_code = decode_status(status);
    return 1;
}

#endif