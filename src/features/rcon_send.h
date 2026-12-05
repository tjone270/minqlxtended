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

// rcon_send.h - a send timeout on the engine's zmq rcon socket. See rcon_send.c.

#ifndef RCON_SEND_H
#define RCON_SEND_H

#include "server/maps_parser.h"

// Finds the rcon socket global and libzmq's zmq_setsockopt inside qzeroded. Called once
// from SearchFunctions. A miss only warns, and the server keeps the engine's unbounded send.
void RconSend_Resolve(module_info_t* module);

// Registers sv_rconSendTimeout. Called from InitializeCvars.
void RconSend_Init(void);

// Game thread only, once a frame. Sets sv_rconSendTimeout on the rcon socket when the socket
// or the cvar has changed. Otherwise it's a couple of compares.
void RconSend_Frame(void);

#endif /* RCON_SEND_H */
