// SPDX-License-Identifier: GPL-3.0-only
#ifndef PEAR_SYS_H
#define PEAR_SYS_H
#include <sys/syscall.h>
#include <unistd.h>
#include <errno.h>

// The raw Linux ABI returns -errno and never touches a thread's libc errno.
static inline long pear_syscall6(long nr, long a, long b, long c, long d, long e, long f)
{
#if defined(__x86_64__) && !defined(__ILP32__)
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    long rc;
    __asm__ volatile("syscall"
                     : "=a"(rc)
                     : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory", "cc");
    return rc;
#elif defined(__aarch64__)
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile("svc 0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                     : "memory", "cc");
    return x0;
#else
    int saved = errno;
    long rc = syscall(nr, a, b, c, d, e, f);
    if (rc == -1) rc = -errno;
    errno = saved;
    return rc;
#endif
}

#endif
