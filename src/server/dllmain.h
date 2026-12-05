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

#ifndef DLLMAIN_H
#define DLLMAIN_H

#include "common.h"
#include "engine/game.h"

/*
 * The engine and qagame functions and globals dllmain.c finds by pattern. The engine's are found
 * once, as the library loads. qagame's are found again on every game module load, and
 * g_entities, level and bg_itemlist are NULL from G_ShutdownGame until that load finishes.
 */

// Key struct pointers.
extern serverStatic_t* svs;
extern server_t* sv; // NULL if the displacement it is derived from stopped making sense
extern gentity_t* g_entities;
extern level_locals_t* level;
extern gitem_t* bg_itemlist;
extern int bg_numItems;
// Cvars.
extern cvar_t* sv_maxclients;

/*
 * Head of the engine's cvar list, for enumeration. A pointer to the engine's own head
 * pointer, so it tracks cvars registered after we resolved it. NULL if the offset did
 * not look right; see OFFSET_RELP_CVAR_VARS.
 */
extern cvar_t** cvar_vars;

// Internal QL function pointer types.
typedef void(__cdecl* Com_Printf_ptr)(char* fmt, ...);
typedef void(__cdecl* Cmd_AddCommand_ptr)(char* cmd, void* func);
typedef char*(__cdecl* Cmd_Args_ptr)(void);
typedef char*(__cdecl* Cmd_Argv_ptr)(int arg);
typedef int(__cdecl* Cmd_Argc_ptr)(void);
typedef void(__cdecl* Cmd_TokenizeString_ptr)(const char* text_in);
typedef void(__cdecl* Cbuf_ExecuteText_ptr)(int exec_when, const char* text);
typedef cvar_t*(__cdecl* Cvar_FindVar_ptr)(const char* var_name);
typedef cvar_t*(__cdecl* Cvar_Get_ptr)(const char* var_name, const char* var_value, int flags);
typedef cvar_t*(__cdecl* Cvar_GetLimit_ptr)(const char* var_name, const char* var_value, const char* min, const char* max, int flag);
typedef cvar_t*(__cdecl* Cvar_Set2_ptr)(const char* var_name, const char* value, qboolean force);
typedef void(__cdecl* SV_SendServerCommand_ptr)(client_t* cl, const char* fmt, ...);
typedef void(__cdecl* SV_ExecuteClientCommand_ptr)(client_t* cl, const char* s, qboolean clientOK);
typedef void(__cdecl* SV_ClientEnterWorld_ptr)(client_t* client, usercmd_t* cmd);
typedef void(__cdecl* SV_Shutdown_ptr)(char* finalmsg);
typedef void(__cdecl* SV_Map_f_ptr)(void);
typedef void(__cdecl* SV_UpdateUserinfo_f_ptr)(client_t* cl);
typedef void(__cdecl* SV_SetConfigstring_ptr)(int index, const char* value);
typedef void(__cdecl* SV_GetConfigstring_ptr)(int index, char* buffer, int bufferSize);
typedef void(__cdecl* SV_DropClient_ptr)(client_t* drop, const char* reason);
typedef void(__cdecl* SV_SendMessageToClient_ptr)(msg_t* msg, client_t* client);
typedef void(__cdecl* MSG_WriteBits_ptr)(msg_t* msg, int value, int bits);
typedef void(__cdecl* FS_Startup_ptr)(const char* gameName);
typedef void(__cdecl* Sys_SetModuleOffset_ptr)(char* moduleName, void* offset);
typedef void(__cdecl* SV_LinkEntity_ptr)(sharedEntity_t* gEnt);
typedef void(__cdecl* SV_UnlinkEntity_ptr)(sharedEntity_t* gEnt);
typedef void(__cdecl* SV_SpawnServer_ptr)(char* server, qboolean killBots);
typedef void(__cdecl* Cmd_ExecuteString_ptr)(const char* text);
typedef int(__cdecl* idSteamServer_DownloadItem_ptr)(uint64_t workshopId, qboolean defer);
// Hands a connectionless packet to Steam. Returns non-zero if Steam took it, so the server does not go on with it.
typedef int(__cdecl* SV_HandleSteamPacket_ptr)(const netadr_t* from, const msg_t* msg);
// `result` is Steam's DownloadItemResult_t: the app id, the 64-bit item id at +4 and an EResult at +12.
typedef void(__cdecl* OnDownloadItemResult_ptr)(void* self, const void* result);

// VM functions.
typedef void(__cdecl* G_RunFrame_ptr)(int time);
typedef void(__cdecl* G_AddEvent_ptr)(gentity_t* ent, int event, int eventParm);
typedef void(__cdecl* G_InitGame_ptr)(int levelTime, int randomSeed, int restart);
typedef void(__cdecl* G_ShutdownGame_ptr)(int restart);
typedef void(__cdecl* G_ClientThink_ptr)(int clientNum);
typedef int(__cdecl* CheckPrivileges_ptr)(gentity_t* ent, char* cmd, int isServer); // MP_Command
typedef char*(__cdecl* ClientConnect_ptr)(int clientNum, qboolean firstTime, qboolean isBot);
typedef void(__cdecl* ClientSpawn_ptr)(gentity_t* ent);
typedef void(__cdecl* Cmd_CallVote_f_ptr)(gentity_t* ent);
// mode is SAY_ALL / SAY_TEAM / SAY_TELL; target is only used by SAY_TELL.
typedef void(__cdecl* G_Say_ptr)(gentity_t* ent, gentity_t* target, int mode, const char* chatText);
typedef void(__cdecl* SetTeam_ptr)(gentity_t* ent, char* s);
typedef void(__cdecl* FireWeapon_ptr)(gentity_t* ent);
typedef qboolean(__cdecl* CheckGauntletAttack_ptr)(gentity_t* ent);
// Entries of the engine's game syscall table, which qagame calls through for every trace and link.
typedef void(__cdecl* trap_Trace_ptr)(trace_t* results, const vec3_t start, const vec3_t mins,
                                      const vec3_t maxs, const vec3_t end, int passEntityNum, int contentmask);
typedef void(__cdecl* trap_LinkEntity_ptr)(gentity_t* ent);
typedef void(__cdecl* G_Damage_ptr)(gentity_t* targ, gentity_t* inflictor, gentity_t* attacker, vec3_t dir, vec3_t point, int damage, int dflags, int mod);
// No __cdecl, so this stays assignment-compatible with gentity_t.die, which is declared
// without it.
typedef void (*player_die_ptr)(gentity_t* self, gentity_t* inflictor, gentity_t* attacker, int damage, int mod);
typedef void(__cdecl* Touch_Item_ptr)(gentity_t* ent, gentity_t* other, trace_t* trace);
typedef gentity_t*(__cdecl* LaunchItem_ptr)(gitem_t* item, vec3_t origin, vec3_t velocity);
typedef gentity_t*(__cdecl* Drop_Item_ptr)(gentity_t* ent, gitem_t* item, float angle);
typedef void(__cdecl* TossClientItems_ptr)(gentity_t* self);
typedef void(__cdecl* Pmove_ptr)(pmove_t* pmove);
typedef void(__cdecl* rp_touch_ptr)(gentity_t* self, gentity_t* other, trace_t* trace);
// Every missile but the nail takes these three. `dir` is normalised in place.
typedef gentity_t*(__cdecl* fire_missile_ptr)(gentity_t* self, vec3_t start, vec3_t dir);
typedef gentity_t*(__cdecl* fire_nail_ptr)(gentity_t* self, vec3_t start, vec3_t forward, vec3_t right, vec3_t up);
typedef gentity_t*(__cdecl* G_TempEntity_ptr)(vec3_t origin, int event);
typedef void(__cdecl* TeleportPlayer_ptr)(gentity_t* player, vec3_t origin, vec3_t angles);
// qagame's STAT_AddPlayerMedalStat and STAT_AddCTFFlagStat. qagame imports both by name, and a
// preloaded library is searched first, so a global here with either name takes their calls.
// `ent` is NULL in AddCTFFlagStat when no one caused the change, a flag timing out.
typedef void(__cdecl* STAT_AddPlayerMedalStat_ptr)(gentity_t* ent, const char* medal, int total);
typedef void(__cdecl* STAT_AddCTFFlagStat_ptr)(int team, int status, gentity_t* ent);
// No __cdecl, so this stays assignment-compatible with gentity_t.think, which is declared
// without it.
typedef void (*RespawnItem_ptr)(gentity_t* ent);
typedef void(__cdecl* G_StartKamikaze_ptr)(gentity_t* ent);
typedef void(__cdecl* G_FreeEntity_ptr)(gentity_t* ed);
// Declared void although the engine's returns a gentity_t*: several paths through it
// leave RAX as garbage, so the caller has to find the new entity another way.
typedef void(__cdecl* G_SpawnGEntityFromSpawnVars_ptr)(void);
typedef void(__cdecl* SelectScoreboardMessage_ptr)(gentity_t* ent);
typedef qboolean(__cdecl* MP_AllowJoin_ptr)(gentity_t* ent, int team);
typedef void(__cdecl* MP_LockOrUnlockTeam_ptr)(int team, int locked);
typedef void(__cdecl* MP_PauseThink_ptr)(void);
typedef void(__cdecl* MP_StopDemo_ptr)(void);
typedef qboolean(__cdecl* Sys_IsLANAddress_ptr)(netadr_t adr);
typedef void(__cdecl* hurt_touch_ptr)(gentity_t* self, gentity_t* other, trace_t* trace);
typedef void(__cdecl* target_laser_think_ptr)(gentity_t* self);

// Set by SearchFunctions as the library loads.
extern Com_Printf_ptr Com_Printf;
extern Cmd_AddCommand_ptr Cmd_AddCommand;
extern Cmd_Args_ptr Cmd_Args;
extern Cmd_Argv_ptr Cmd_Argv;
extern Cmd_Argc_ptr Cmd_Argc;
extern Cmd_TokenizeString_ptr Cmd_TokenizeString;
extern Cbuf_ExecuteText_ptr Cbuf_ExecuteText;
extern Cvar_FindVar_ptr Cvar_FindVar;
extern Cvar_Get_ptr Cvar_Get;
extern Cvar_GetLimit_ptr Cvar_GetLimit;
extern Cvar_Set2_ptr Cvar_Set2;
extern SV_SendServerCommand_ptr SV_SendServerCommand;
extern SV_ExecuteClientCommand_ptr SV_ExecuteClientCommand;
extern SV_ClientEnterWorld_ptr SV_ClientEnterWorld;
extern SV_Shutdown_ptr SV_Shutdown; // Used to get the svs pointer, then hooked to finalise demos.
extern SV_Map_f_ptr SV_Map_f;       // Used to get Cmd_Argc
extern SV_UpdateUserinfo_f_ptr SV_UpdateUserinfo_f;
extern SV_SetConfigstring_ptr SV_SetConfigstring;
extern SV_GetConfigstring_ptr SV_GetConfigstring;
extern SV_DropClient_ptr SV_DropClient;
extern SV_SendMessageToClient_ptr SV_SendMessageToClient; // server-side demo tap
extern MSG_WriteBits_ptr MSG_WriteBits;                   // used to append the Huffman svc_EOF
extern Sys_SetModuleOffset_ptr Sys_SetModuleOffset;
extern SV_SpawnServer_ptr SV_SpawnServer;
extern Cmd_ExecuteString_ptr Cmd_ExecuteString;
extern Sys_IsLANAddress_ptr Sys_IsLANAddress;
extern hurt_touch_ptr hurt_touch;                 // NULL if the pattern did not match
extern target_laser_think_ptr target_laser_think; // NULL if the pattern did not match
extern idSteamServer_DownloadItem_ptr idSteamServer_DownloadItem;
extern SV_HandleSteamPacket_ptr SV_HandleSteamPacket; // NULL if the pattern did not match
extern OnDownloadItemResult_ptr OnDownloadItemResult; // NULL if the pattern did not match
extern SV_LinkEntity_ptr SV_LinkEntity;               // NULL if the pattern did not match
extern SV_UnlinkEntity_ptr SV_UnlinkEntity;           // NULL if the pattern did not match

// VM functions.
extern G_RunFrame_ptr G_RunFrame;
extern G_AddEvent_ptr G_AddEvent;
extern G_InitGame_ptr G_InitGame;
extern G_ShutdownGame_ptr G_ShutdownGame;
extern G_ClientThink_ptr G_ClientThink;
extern CheckPrivileges_ptr CheckPrivileges;
extern ClientConnect_ptr ClientConnect;
extern ClientSpawn_ptr ClientSpawn;
extern Cmd_CallVote_f_ptr Cmd_CallVote_f;
/*
 * Where Cmd_CallVote_f was found, captured before it is hooked. Hook() overwrites the
 * pointer above with the trampoline, and the callvote-clientkick patch is an offset into
 * the real function body, so it has to be based on this instead.
 */
extern pint Cmd_CallVote_f_addr;
extern G_Say_ptr G_Say;
extern SetTeam_ptr SetTeam;
extern FireWeapon_ptr FireWeapon;
extern CheckGauntletAttack_ptr CheckGauntletAttack; // NULL if the pattern did not match
extern G_Damage_ptr G_Damage;
extern player_die_ptr player_die;
extern Touch_Item_ptr Touch_Item;
extern LaunchItem_ptr LaunchItem;
extern Drop_Item_ptr Drop_Item;
extern TossClientItems_ptr TossClientItems;
extern Pmove_ptr Pmove;
extern rp_touch_ptr rp_touch;
// Each NULL if its pattern did not match. Only the natives of the same name need them.
extern fire_missile_ptr fire_rocket;
extern fire_missile_ptr fire_grenade;
extern fire_missile_ptr fire_plasma;
extern fire_missile_ptr fire_bfg;
extern fire_missile_ptr fire_prox;
extern fire_nail_ptr fire_nail;
extern G_TempEntity_ptr G_TempEntity;
extern TeleportPlayer_ptr TeleportPlayer;
extern STAT_AddPlayerMedalStat_ptr AddPlayerMedalStat;
extern STAT_AddCTFFlagStat_ptr AddCTFFlagStat;
extern RespawnItem_ptr RespawnItem; // NULL if the pattern did not match
extern G_StartKamikaze_ptr G_StartKamikaze;
extern G_FreeEntity_ptr G_FreeEntity;
extern G_SpawnGEntityFromSpawnVars_ptr G_SpawnGEntityFromSpawnVars; // NULL if the pattern did not match
extern SelectScoreboardMessage_ptr SelectScoreboardMessage;         // NULL if the pattern did not match
extern MP_LockOrUnlockTeam_ptr MP_LockOrUnlockTeam;                 // the only writer of mp_teamLocked; NULL if unresolved
// Anchors only. Each is pattern-matched for the address in its opening instruction and never
// called; see the match-play globals below.
extern MP_AllowJoin_ptr MP_AllowJoin;
extern MP_PauseThink_ptr MP_PauseThink;
extern MP_StopDemo_ptr MP_StopDemo;

/*
 * The game module's match-play globals, at qagame+0x6e3480..0x6e34ac in build 1069. These are
 * *not* a struct: they are separate file-scope globals the compiler laid out consecutively, so
 * MP_AllowJoin reaches the locks as base+0x1C and Cmd_TimeOut the timeouts as base+0xC. Each gets
 * its own pointer and its own provenance:
 *
 *   mp_unpauseTime      MP_PauseThink's opening instruction, direct. Also the base the other
 *                       five are measured from, so SearchVmFunctions cross-checks they agree.
 *   mp_pauseCaller      base+0x04. MP_Pause writes it directly, but see patterns.h for why
 *                       that is not usable as an anchor.
 *   mp_pausedByServer   base+0x08, as above.
 *   mp_timeoutsUsed     base+0x0C, the displacement Cmd_TimeOut indexes it by.
 *   mp_teamLocked       base+0x1C. The soundest of the six: that displacement is a must-match
 *                       byte in both PTRN_MP_ALLOWJOIN and PTRN_MP_LOCKORUNLOCKTEAM, so moving
 *                       the locks breaks the pattern match rather than shifting a read.
 *   mp_autoActionState  MP_StopDemo's opening instruction, direct. Cross-checked against
 *                       base+0x2C, which pins the far end of the span.
 *
 * All six are NULL together, so one test covers them. G_InitGame clears none of it: MP_Init only
 * re-publishes configstrings 669-672 from whatever is already there, so a lock and a running
 * timeout both outlive a map change.
 */
extern int* mp_unpauseTime; // level.time the timeout ends; 0 for an indefinite pause
extern int* mp_pauseCaller; // client num that called it, 0 when the server did
extern qboolean* mp_pausedByServer;
extern int* mp_timeoutsUsed;    // TEAM_NUM_TEAMS wide; only RED and BLUE are ever written
extern int* mp_teamLocked;      // TEAM_NUM_TEAMS wide; only RED and BLUE gate joining
extern int* mp_autoActionState; // demo/screenshot auto-action state

#endif /* DLLMAIN_H */
