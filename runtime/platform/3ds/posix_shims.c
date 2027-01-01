/*
 * PocketXP - Clean-room MIT RGSS1 Runtime for Nintendo 3DS
 * POSIX compatibility shims for linking CRuby 3.1.6 with devkitARM/newlib/libctru.
 *
 * Many POSIX headers exist in newlib 4.6.0 and libsysbase/libctru already
 * provide real pthreads, clock_gettime, nanosleep, poll, select, and SDMC
 * filesystem operations. This file supplies the remaining entropy, process,
 * signal, identity, and stubbed POSIX symbols expected by static CRuby.
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef __3DS__

#include "posix_shims.h"

#include <3ds.h>

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <reent.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static bool g_ps_initialized = false;
static uint64_t g_fallback_rng_state = 0;

static uint64_t splitmix64_next(uint64_t *state)
{
    uint64_t z = (*state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
}

void pxp_posix_shims_init(void)
{
    if (!g_ps_initialized) {
        if (R_SUCCEEDED(psInit())) {
            g_ps_initialized = true;
        }
    }
}

void pxp_posix_shims_exit(void)
{
    if (g_ps_initialized) {
        psExit();
        g_ps_initialized = false;
    }
}

/*
 * Backing hook for newlib's getentropy() and arc4random_buf().
 * POSIX requires rejecting lengths > 256 with EIO.
 */
int _getentropy_r(struct _reent *ptr, void *buf, size_t buflen)
{
    if (buflen > 256) {
        if (ptr) {
            ptr->_errno = EIO;
        } else {
            errno = EIO;
        }
        return -1;
    }
    if (buflen == 0) {
        return 0;
    }
    if (buf == NULL) {
        if (ptr) {
            ptr->_errno = EFAULT;
        } else {
            errno = EFAULT;
        }
        return -1;
    }

    if (g_ps_initialized && R_SUCCEEDED(PS_GenerateRandomBytes(buf, buflen))) {
        return 0;
    }

    /* Fallback when PS service was not initialized or failed (e.g., early boot). */
    if (g_fallback_rng_state == 0) {
        g_fallback_rng_state = svcGetSystemTick() ^ ((uint64_t)(uintptr_t)buf << 16) ^ 0x5058503344530001ULL;
    }
    uint8_t *out = (uint8_t *)buf;
    size_t offset = 0;
    while (offset < buflen) {
        uint64_t r = splitmix64_next(&g_fallback_rng_state);
        size_t chunk = buflen - offset;
        if (chunk > sizeof(r)) {
            chunk = sizeof(r);
        }
        memcpy(out + offset, &r, chunk);
        offset += chunk;
    }
    return 0;
}

/* --- Process stubs (single-process homebrew environment) --- */

pid_t getpid(void)
{
    return (pid_t)1;
}

pid_t getppid(void)
{
    return (pid_t)0;
}

pid_t getpgrp(void)
{
    return (pid_t)1;
}

int setpgrp(void)
{
    return 0;
}

pid_t setsid(void)
{
    errno = ENOSYS;
    return (pid_t)-1;
}

int setpgid(pid_t pid, pid_t pgid)
{
    (void)pid;
    (void)pgid;
    errno = ENOSYS;
    return -1;
}

pid_t getpgid(pid_t pid)
{
    (void)pid;
    return (pid_t)1;
}

pid_t wait(int *status)
{
    (void)status;
    errno = ECHILD;
    return (pid_t)-1;
}

pid_t waitpid(pid_t pid, int *status, int options)
{
    (void)pid;
    (void)status;
    (void)options;
    errno = ECHILD;
    return (pid_t)-1;
}

pid_t _wait(int *status)
{
    return wait(status);
}

int pipe(int pipefd[2])
{
    (void)pipefd;
    errno = ENOSYS;
    return -1;
}

int execv(const char *path, char *const argv[])
{
    (void)path;
    (void)argv;
    errno = ENOSYS;
    return -1;
}

int execve(const char *path, char *const argv[], char *const envp[])
{
    (void)path;
    (void)argv;
    (void)envp;
    errno = ENOSYS;
    return -1;
}

int execvp(const char *file, char *const argv[])
{
    (void)file;
    (void)argv;
    errno = ENOSYS;
    return -1;
}

int execl(const char *path, const char *arg, ...)
{
    (void)path;
    (void)arg;
    errno = ENOSYS;
    return -1;
}

int execle(const char *path, const char *arg, ...)
{
    (void)path;
    (void)arg;
    errno = ENOSYS;
    return -1;
}

FILE *popen(const char *command, const char *type)
{
    (void)command;
    (void)type;
    errno = ENOSYS;
    return NULL;
}

int pclose(FILE *stream)
{
    (void)stream;
    errno = ENOSYS;
    return -1;
}

/* --- Signal stubs (no POSIX signal delivery on 3DS) --- */

int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact)
{
    (void)signum;
    (void)act;
    if (oldact != NULL) {
        memset(oldact, 0, sizeof(*oldact));
    }
    return 0;
}

int sigprocmask(int how, const sigset_t *set, sigset_t *oldset)
{
    (void)how;
    (void)set;
    if (oldset != NULL) {
        *oldset = 0;
    }
    return 0;
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *oldset)
{
    (void)how;
    (void)set;
    if (oldset != NULL) {
        *oldset = 0;
    }
    return 0;
}

int pthread_kill(pthread_t thread, int sig)
{
    (void)thread;
    (void)sig;
    return 0;
}

int killpg(pid_t pgrp, int sig)
{
    (void)pgrp;
    (void)sig;
    errno = ENOSYS;
    return -1;
}

/* --- User/group identity stubs --- */

uid_t getuid(void)
{
    return (uid_t)0;
}

uid_t geteuid(void)
{
    return (uid_t)0;
}

gid_t getgid(void)
{
    return (gid_t)0;
}

gid_t getegid(void)
{
    return (gid_t)0;
}

int setuid(uid_t uid)
{
    (void)uid;
    return 0;
}

int seteuid(uid_t uid)
{
    (void)uid;
    return 0;
}

int setgid(gid_t gid)
{
    (void)gid;
    return 0;
}

int setegid(gid_t gid)
{
    (void)gid;
    return 0;
}

static struct passwd g_default_passwd = {
    .pw_name = (char *)"player",
    .pw_passwd = (char *)"",
    .pw_uid = 0,
    .pw_gid = 0,
    .pw_comment = (char *)"",
    .pw_gecos = (char *)"Nintendo 3DS",
    .pw_dir = (char *)"sdmc:/",
    .pw_shell = (char *)"",
};

struct passwd *getpwuid(uid_t uid)
{
    if (uid == 0) {
        return &g_default_passwd;
    }
    return NULL;
}

struct passwd *getpwnam(const char *name)
{
    if (name != NULL && strcmp(name, "player") == 0) {
        return &g_default_passwd;
    }
    return NULL;
}

void endpwent(void)
{
}

/* --- Filesystem permission / locking / misc stubs --- */

mode_t umask(mode_t mask)
{
    static mode_t current_mask = 0022;
    mode_t prev = current_mask;
    current_mask = mask & 0777;
    return prev;
}

int chown(const char *path, uid_t owner, gid_t group)
{
    (void)path;
    (void)owner;
    (void)group;
    return 0;
}

int lchown(const char *path, uid_t owner, gid_t group)
{
    (void)path;
    (void)owner;
    (void)group;
    return 0;
}

int fchown(int fd, uid_t owner, gid_t group)
{
    (void)fd;
    (void)owner;
    (void)group;
    return 0;
}

int flock(int fd, int operation)
{
    (void)fd;
    (void)operation;
    return 0;
}

int chroot(const char *path)
{
    (void)path;
    errno = ENOSYS;
    return -1;
}

int mkfifo(const char *path, mode_t mode)
{
    (void)path;
    (void)mode;
    errno = ENOSYS;
    return -1;
}

int getrusage(int who, struct rusage *usage)
{
    (void)who;
    if (usage == NULL) {
        errno = EFAULT;
        return -1;
    }
    memset(usage, 0, sizeof(*usage));
    return 0;
}

int ioctl(int fd, unsigned long request, ...)
{
    (void)fd;
    (void)request;
    errno = ENOTTY;
    return -1;
}

#endif /* __3DS__ */
