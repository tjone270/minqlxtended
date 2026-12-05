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

#ifndef HOOKS_H
#define HOOKS_H

#include "common.h"
#include "dllmain.h"

/*
 * The replacements hooks.c installs over engine and qagame functions. Most only exist in a
 * Python build.
 */

// A pointer to the qagame module in memory and its entry point.
extern void* qagame;
extern void* qagame_dllentry;

// Server replacement functions for hooks.
void __cdecl My_Cmd_AddCommand(char* cmd, void* func);
void __cdecl My_Sys_SetModuleOffset(char* moduleName, void* offset);
void __cdecl My_SV_SendMessageToClient(msg_t* msg, client_t* client); // server-side demo tap
void __cdecl My_G_RunFrame(int time);
void __cdecl My_G_ClientThink(int clientNum); // server-side input recording tap
#ifndef NOPY
void __cdecl My_SV_ExecuteClientCommand(client_t* cl, char* s, qboolean clientOK);
void __cdecl My_SV_SendServerCommand(client_t* cl, char* fmt, ...);
void __cdecl My_SV_ClientEnterWorld(client_t* client, usercmd_t* cmd);
void __cdecl My_SV_SetConfigstring(int index, char* value);
void __cdecl My_SV_DropClient(client_t* drop, const char* reason);
void __cdecl My_Com_Printf(char* fmt, ...);
cvar_t* __cdecl My_Cvar_Set2(const char* var_name, const char* value, qboolean force);
void __cdecl My_SV_SpawnServer(char* server, qboolean killBots);
// VM replacement functions for hooks.
void __cdecl My_G_InitGame(int levelTime, int randomSeed, int restart);
char* __cdecl My_ClientConnect(int clientNum, qboolean firstTime, qboolean isBot);
void __cdecl My_ClientSpawn(gentity_t* ent);
void __cdecl My_SelectScoreboardMessage(gentity_t* ent);

void __cdecl My_G_StartKamikaze(gentity_t* ent);
void __cdecl My_Touch_Item(gentity_t* ent, gentity_t* other, trace_t* trace);
void __cdecl My_TossClientItems(gentity_t* self);
void __cdecl My_Pmove(pmove_t* pmove);
void __cdecl My_rp_touch(gentity_t* self, gentity_t* other, trace_t* trace);
void __cdecl My_AddPlayerMedalStat(gentity_t* ent, const char* medal, int total);
void __cdecl My_G_Damage(gentity_t* targ, gentity_t* inflictor, gentity_t* attacker, vec3_t dir, vec3_t point,
                         int damage, int dflags, int mod);
void __cdecl My_OnDownloadItemResult(void* self, const void* result);
void __cdecl My_AddCTFFlagStat(int team, int status, gentity_t* ent);
#endif

// The engine's trace for our own code. 0 when the syscall table was not found.
int Game_Trace(trace_t* results, const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end,
               int passEntityNum, int contentmask);

// Print through the console-print hook so it dispatches "console_print" (and with it,
// !rcon-style redirect_print capture) instead of going straight to the engine via the
// trampoline. Falls back to the plain engine print in a NOPY build, where the hook
// doesn't exist at all.
#ifndef NOPY
#define ENGINE_PRINTF My_Com_Printf
#else
#define ENGINE_PRINTF Com_Printf
#endif

#ifndef NOPY
#define ENGINE_CVAR_SET2 My_Cvar_Set2
#else
#define ENGINE_CVAR_SET2 Cvar_Set2
#endif

#endif /* HOOKS_H */
