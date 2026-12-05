/*
Copyright (C) 2015 Mino <mino@minomino.org>
Copyright (C) 2022-2026 Thomas Jones <me@thomasjones.id.au>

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

#ifndef COMMANDS_H
#define COMMANDS_H

#include "common.h"

// Custom commands added using Cmd_AddCommand during initialization.
void __cdecl SendServerCommand(void);    // "cmd"
void __cdecl CenterPrint(void);          // "cp"
void __cdecl RegularPrint(void);         // "print"
void __cdecl DownloadWorkshopItem(void); // "steam_downloadugcdefer"
void __cdecl StopFollowing(void);        // "stopfollowing"
void __cdecl ProfileCommand(void);       // "qlx_prof"
void __cdecl StreamCommand(void);        // "qlx_stream"
void __cdecl FpsCommand(void);           // "qlx_fps"
void __cdecl InputCommand(void);         // "qlx_input"
#ifndef NOPY
void __cdecl ReliableCommand(void);   // "qlx_reliable"
void __cdecl ScoreboardCommand(void); // "qlx_scoreboard"
void __cdecl PyPerfCommand(void);     // "qlx_pyperf"
// PyRcon gives the owner the ability to execute pyminqlxtended commands as if the
// owner executed them.
void __cdecl PyRcon(void);
// One handler per shape of console command. See the notes on their definitions.
void __cdecl PyCommand(void);
void __cdecl PyPrefixCommand(void); // "pycmd"
#endif

#endif /* COMMANDS_H */
