/*
Copyright (C) 2026 Thomas Jones <me@thomasjones.id.au>

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

// With zmq on, CZMQ's handler (0x4c0230) takes SIGTERM and only sets a flag the engine never
// reads, so the server ignores SIGTERM and a supervisor has to escalate. We take SIGTERM back and
// run `quit`, which finalises demos on the way out.
//
// Sys_SigHandler (0x452540) prints a backtrace for HUP, QUIT, ILL, TRAP, ABRT, BUS and SEGV but
// drops si_pid. We sit in front of it and name the sender when another process sent the signal.
//
// Both sets of handlers are in place before the first map loads. Sys_Main calls Sys_InitSignals
// before its first Com_Frame, and the first zmq socket is made in SV_SpawnServer.

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "common.h"
#include "engine/shared.h"
#include "server/dllmain.h"
#include "signals.h"

#define NUM_FORWARDED (sizeof(forwarded) / sizeof(forwarded[0]))

static const int forwarded[] = {SIGHUP, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGSEGV};

// What each forwarded signal had before us. Written before our handler goes in, and never again
// while it is in.
static struct sigaction prev[NUM_FORWARDED];

static atomic_int term_pending;

/*
 * Everything from here down to Signals_Term runs in a signal handler, on whichever thread the
 * kernel picked. Only async-signal-safe calls: no stdio, no snprintf, no engine functions.
 */

static const char* SignalName(int sig) {
    switch (sig) {
    case SIGHUP:
        return "SIGHUP";
    case SIGQUIT:
        return "SIGQUIT";
    case SIGILL:
        return "SIGILL";
    case SIGTRAP:
        return "SIGTRAP";
    case SIGABRT:
        return "SIGABRT";
    case SIGBUS:
        return "SIGBUS";
    case SIGSEGV:
        return "SIGSEGV";
    case SIGTERM:
        return "SIGTERM";
    }
    return "signal";
}

// end is plain char* because at -O0 gcc warns that a const pointer into the unwritten line buffer
// "may be used uninitialized".
static char* AppendStr(char* p, char* end, const char* s) {
    while (*s && p < end) {
        *p++ = *s++;
    }
    return p;
}

// Up to 20 digits. The callers leave room for them.
static char* AppendUint(char* p, unsigned long n) {
    char digits[20];
    int i = 0;
    do {
        digits[i++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (i) {
        *p++ = digits[--i];
    }
    return p;
}

// The sender's name from /proc, or "?" if it has already exited.
static char* AppendComm(char* p, char* end, pid_t pid) {
    char path[48] = "/proc/";
    char* q       = AppendUint(path + 6, (unsigned long)pid);
    memcpy(q, "/comm", sizeof("/comm"));

    char comm[32];
    ssize_t n = -1;
    int fd    = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
    }
    if (n <= 0) {
        return AppendStr(p, end, "?");
    }
    if (comm[n - 1] == '\n') {
        n--;
    }
    comm[n] = '\0';
    return AppendStr(p, end, comm);
}

// One line naming the sender of a signal another process sent (si_code <= 0). A fault, or a
// signal the kernel raised itself, prints nothing. Straight to fd 1, past the stdio buffer, so it
// can come out ahead of console text still sitting in there.
static void LogSender(int sig, const siginfo_t* info) {
    if (!info || info->si_code > 0) {
        return;
    }

    int saved_errno = errno;

    // At most 97 bytes: the prefix, a name, two 20-digit numbers and a 15-byte comm.
    char line[160];
    char* end = line + sizeof(line) - 1;
    char* p   = AppendStr(line, end, DEBUG_PRINT_PREFIX);
    p         = AppendStr(p, end, SignalName(sig));
    p         = AppendStr(p, end, " from pid ");
    p         = AppendUint(p, (unsigned long)info->si_pid);
    p         = AppendStr(p, end, " (");
    p         = AppendComm(p, end, info->si_pid);
    p         = AppendStr(p, end, "), uid ");
    p         = AppendUint(p, (unsigned long)info->si_uid);
    *p++      = '\n';

    // Nothing to do if this fails, and the handler after us still has to run.
    ssize_t written = write(STDOUT_FILENO, line, (size_t)(p - line));
    (void)written;

    errno = saved_errno;
}

static void Signals_Forward(int sig, siginfo_t* info, void* ctx) {
    LogSender(sig, info);

    const struct sigaction* next = NULL;
    for (size_t i = 0; i < NUM_FORWARDED; i++) {
        if (forwarded[i] == sig) {
            next = &prev[i];
            break;
        }
    }
    if (!next || next->sa_handler == SIG_IGN) {
        return;
    }

    if (next->sa_flags & SA_SIGINFO) {
        next->sa_sigaction(sig, info, ctx);
    } else if (next->sa_handler == SIG_DFL) {
        // unix_IgnoreSigActions 1 leaves the engine's handlers out. Put the default back and let
        // it run, which ends the process.
        struct sigaction dfl;
        memset(&dfl, 0, sizeof(dfl));
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        sigaction(sig, &dfl, NULL);
        raise(sig);
    } else {
        next->sa_handler(sig);
    }
}

// SA_RESETHAND puts the default back once this has run, so a second SIGTERM kills a server that
// never gets to its next frame.
static void Signals_Term(int sig, siginfo_t* info, void* ctx) {
    (void)ctx;
    LogSender(sig, info);
    atomic_store_explicit(&term_pending, 1, memory_order_relaxed);
}

static int IsOurs(const struct sigaction* act, void (*handler)(int, siginfo_t*, void*)) {
    return (act->sa_flags & SA_SIGINFO) && act->sa_sigaction == handler;
}

void Signals_Init(void) {
    struct sigaction cur, mine;

    for (size_t i = 0; i < NUM_FORWARDED; i++) {
        if (sigaction(forwarded[i], NULL, &cur) || IsOurs(&cur, Signals_Forward)) {
            continue;
        }

        // Keep the engine's mask and flags (SA_NODEFER among them) so its handler runs as it
        // always has.
        prev[i]           = cur;
        mine              = cur;
        mine.sa_sigaction = Signals_Forward;
        mine.sa_flags |= SA_SIGINFO;
        sigaction(forwarded[i], &mine, NULL);
    }

    if (sigaction(SIGTERM, NULL, &cur) || IsOurs(&cur, Signals_Term)) {
        return;
    }

    // CZMQ's handler goes for good. All it did was set a flag.
    memset(&mine, 0, sizeof(mine));
    mine.sa_sigaction = Signals_Term;
    mine.sa_flags     = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&mine.sa_mask);
    sigaction(SIGTERM, &mine, NULL);
}

void Signals_Frame(void) {
    if (!atomic_load_explicit(&term_pending, memory_order_relaxed)) {
        return;
    }
    atomic_store_explicit(&term_pending, 0, memory_order_relaxed);

    // Through the command buffer, so it runs from Cbuf_Execute in the next Com_Frame. We are on
    // qagame's stack here, and quit unloads it.
    if (Cbuf_ExecuteText) {
        Cbuf_ExecuteText(EXEC_APPEND, "quit\n");
    }
}
