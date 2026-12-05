/*
Copyright (C) 2026 alexeytihomirov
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

// Com_Printf sends each console line to every rcon client through idZMQ_Printf (0x44c270). The
// socket has no send timeout, so when a client's pipe fills the game thread waits on it. If that
// client has gone away it never drains, and the server hangs with the process still running.
// With ZMQ_SNDTIMEO set the send fails, and idZMQ_Printf drops the client and prints "zmq RCON
// client disconnected".
//
// The engine has a use-after-free on that path. idZMQ_Printf holds a pointer to the next client
// while its own Com_Printf calls back into it, and if that client fails too, the inner call frees
// it. So two dead clients next to each other in the engine's map can crash the server. Without
// the timeout they hang it instead.
//
// czmq and libzmq have no symbols in qzeroded, so we find both by pattern. The socket is the
// global idZMQ_Printf reads first, and zmq_setsockopt is the call in zsock_set_router_mandatory.
// pyzmq loads its own libzmq, so our pointer is static and can't shadow the one it exports.
//
// zmq sockets aren't thread-safe. RconSend_Frame sets the option on the game thread, where most
// rcon output comes from, but console_print from a Python worker reaches idZMQ_Printf too, and
// its send can race the game thread's setsockopt or sends.

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "common.h"
#include "engine/patterns.h"
#include "engine/shared.h"
#include "rcon_send.h"
#include "server/dllmain.h"

// libzmq's option number, from zmq.h (unchanged since libzmq 3).
#define RCON_ZMQ_SNDTIMEO 28
// czmq's tag at the top of every zsock_t, followed by the libzmq socket handle.
#define RCON_ZSOCK_TAG 0x0004cafe

typedef struct {
    uint32_t tag;
    void* handle;
} rcon_zsock_head_t;

typedef int (*rcon_zmq_setsockopt_ptr)(void* socket, int option, const void* value, size_t len);

static rcon_zsock_head_t** rcon_zsock; // the engine's global; NULL while unresolved
static rcon_zmq_setsockopt_ptr rcon_zmq_setsockopt;

static cvar_t* sv_rconSendTimeout;
static void* applied_handle;
static int applied_count = -1;

void RconSend_Resolve(module_info_t* module) {
    rcon_zsock          = NULL;
    rcon_zmq_setsockopt = NULL;

    pint broadcast = (pint)PatternSearchModule(module, PTRN_RCON_BROADCAST, MASK_RCON_BROADCAST);
    pint setter    = (pint)PatternSearchModule(module, PTRN_ZSOCK_SET_ROUTER_MANDATORY, MASK_ZSOCK_SET_ROUTER_MANDATORY);
    if (!broadcast || !setter) {
        DebugPrint("WARNING: Unable to find the zmq rcon socket. sv_rconSendTimeout will have no effect.\n");
        return;
    }

    pint relp_zsock = broadcast + RELOFFSET_RELP_RCON_ZSOCK;
    pint zsock      = *(int32_t*)relp_zsock + relp_zsock + 4;
    pint relp_set   = setter + RELOFFSET_RELP_ZMQ_SETSOCKOPT;
    pint set        = *(int32_t*)relp_set + relp_set + 4;
    if (!InImage(zsock) || !InImage(set)) {
        DebugPrint("WARNING: The zmq rcon socket resolved outside the image. sv_rconSendTimeout will have no effect.\n");
        return;
    }

    rcon_zsock          = (rcon_zsock_head_t**)zsock;
    rcon_zmq_setsockopt = (rcon_zmq_setsockopt_ptr)set;
    DebugPrint("rcon zsock: %p, zmq_setsockopt: %p\n", (void*)rcon_zsock, (void*)rcon_zmq_setsockopt);
}

void RconSend_Init(void) {
    if (!Cvar_Get) {
        return;
    }
    // Milliseconds the game thread may wait on one rcon client before the engine drops it. -1
    // waits for ever, as the engine does on its own, and 0 drops a client as soon as its pipe is
    // full. Keep it well above a slow client's round trip: idZMQ_Frame takes the next message
    // from a dropped client as a new connection and throws its command away.
    sv_rconSendTimeout = Cvar_Get("sv_rconSendTimeout", "1000", CVAR_ARCHIVE);
}

void RconSend_Frame(void) {
    if (!rcon_zsock || !sv_rconSendTimeout) {
        return;
    }

    // NULL with zmq_rcon_enable 0, or between the engine closing the socket and opening the next.
    rcon_zsock_head_t* zsock = *rcon_zsock;
    void* handle             = (zsock && zsock->tag == RCON_ZSOCK_TAG) ? zsock->handle : NULL;
    if (!handle) {
        applied_handle = NULL;
        return;
    }
    if (handle == applied_handle && sv_rconSendTimeout->modificationCount == applied_count) {
        return;
    }

    int timeout = sv_rconSendTimeout->integer < -1 ? -1 : sv_rconSendTimeout->integer;
    if (rcon_zmq_setsockopt(handle, RCON_ZMQ_SNDTIMEO, &timeout, sizeof(timeout)) == 0) {
        DebugPrint("rcon: send timeout %d ms\n", timeout);
    } else {
        DebugPrint("WARNING: rcon: setting the send timeout failed: %s\n", strerror(errno));
    }
    // Recorded either way, so a failure is reported once.
    applied_handle = handle;
    applied_count  = sv_rconSendTimeout->modificationCount;
}
