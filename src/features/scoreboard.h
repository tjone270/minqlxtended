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

#ifndef SCOREBOARD_H
#define SCOREBOARD_H

#include "engine/game.h"

/*
 * Scoreboards kept under the size the engine will actually send.
 *
 * There are two size limits and they do not line up. SelectScoreboardMessage sends the
 * "smscores" stub once a scoreboard passes 1023 bytes. SV_SendServerCommand throws away anything
 * 1023 bytes or longer without printing anything. So a scoreboard of exactly 1023 bytes reaches
 * no one, and the stub is built with no limit of its own and is lost the same way on a full
 * server.
 *
 * We keep header plus rows under qlx_scoreboardBudget. Row width is worked out from the same
 * fields each builder prints, and rows are cut back only until it fits:
 *
 *     1. spectator stats blanked
 *     2. team ranks past qlx_scoreboardFullPerTeam blanked
 *     3. team ranks past qlx_scoreboardLightPerTeam dropped
 *     4. spectator rows dropped
 *     5. team rows dropped from the bottom, both teams evenly, to qlx_scoreboardMinPerTeam
 *
 * The row belonging to whoever asked for the scoreboard is always kept, so a player never gets
 * one they are missing from.
 *
 * Free For All, Red Rover and the default scoreboard are one list, so they stop at step 2. If
 * blanking is not enough we let the stub go out, which lists more players than a cut-down
 * scoreboard would, and only drop rows from the stub itself.
 *
 * The TDM, CTF and Freeze Tag headers are thirty-odd counters that depend on who is asking and
 * whether the match is over. We have the game module build the scoreboard once with one row,
 * keep the length and throw the command away, then plan against the real figure.
 *
 * A scoreboard that still comes out too long has rows cut from the command itself. Nothing is
 * ever built twice for sending: at intermission the game module follows each scoreboard with a
 * statistics command per row, and a second pass would send all of those again.
 *
 * Game thread only.
 */

void Scoreboard_Init(void); // register cvars; safe to call more than once

// Stands in for SelectScoreboardMessage. Trims, sends, and puts everything back. At
// intermission it may hold the scoreboard for Scoreboard_Frame to send. See should_wait().
void Scoreboard_Select(gentity_t* ent);

// Sees every server command as the game module wrote it, before Python does, and may shorten a
// scoreboard in place. qtrue has the caller throw the command away.
qboolean Scoreboard_FilterCommand(char* cmd);

// Has the game module build ent's scoreboard, trimmed as one being sent would be, and hands
// every command the build makes to take instead of the client, which gets nothing. For a
// recording that follows ent. Not at intermission, where the game sends everyone one anyway.
// qfalse if nothing was built.
qboolean Scoreboard_BuildFor(gentity_t* ent, void (*take)(const char* cmd));

void Scoreboard_Frame(void);          // send what was held back; call once per game frame
void Scoreboard_ClientGone(int slot); // a client was dropped
void Scoreboard_Reset(void);          // map change: counters and anything in progress are stale
void Scoreboard_Report(void);         // "qlx_scoreboard" console output
void Scoreboard_Verify(void);         // "qlx_scoreboard verify": the widths we expect for the current roster

#endif /* SCOREBOARD_H */
