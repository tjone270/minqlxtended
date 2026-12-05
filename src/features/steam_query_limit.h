/*
Copyright (C) 2026 mgaertne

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

#ifndef STEAM_QUERY_LIMIT_H
#define STEAM_QUERY_LIMIT_H

#include "engine/protocol.h"

/*
 * Rate limits A2S_INFO, A2S_PLAYER and A2S_RULES before they reach Steam. Steam's reply is
 * several times the size of the query, so with a forged source address the server becomes a
 * reflector. One token bucket per IPv4 source, in a fixed table, and one for everyone. Game
 * thread only. qlx_steamQueryRate, qlx_steamQueryBurst and qlx_steamQueryGlobalRate set the
 * limits; 0 turns one off, and they're read again every five seconds.
 *
 * A2S_RULES has the largest reply, so it has a second set of limits it must also pass:
 * qlx_steamQueryRulesRate, qlx_steamQueryRulesBurst and qlx_steamQueryRulesGlobalRate.
 * qlx_steamQueryDropRules 1 answers none of them.
 */

// Registers the cvars. Values already set by server.cfg or the command line are kept.
void SteamQueryLimit_Init(void);

// Returns 1 if the packet may go on to Steam and 0 if it has to be dropped.
int SteamQueryLimit_Allow(const netadr_t* from, const msg_t* msg);

#endif /* STEAM_QUERY_LIMIT_H */
