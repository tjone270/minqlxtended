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

// First, ahead of any system header: Python.h sets _POSIX_C_SOURCE and _XOPEN_SOURCE.
#include "python/pyminqlxtended.h"

#include "engine/game.h"
#include "player_events.h"
#include "server/dllmain.h"

#define PERS_TEAM 3

// What each slot was last reported as watching, -1 for no one. tracked[] is the baseline flag,
// as in game_events.c: the first sighting of a slot is not a change.
static int watching_known[MAX_CLIENTS];
static int watching_tracked[MAX_CLIENTS];

// The player each slot is held on, -1 for none, and how many slots are held.
static int watching_lock[MAX_CLIENTS];
static int watching_locks;

// Movement speed multipliers, and how many of them are something other than 1.
static float speed_factor[MAX_CLIENTS];
static int speed_factors;

// A speed or gravity to give a player before every move. MOVE_FREE leaves it to the game.
#define MOVE_FREE INT_MIN
static int held_move[2][MAX_CLIENTS];
static int held_moves;

// PMF_AIR_CONTROL is decided in ClientSpawn and nowhere else, so a value to keep is put back
// after each one. -1 keeps nothing.
static int air_control_keep[MAX_CLIENTS];

static cvar_t* pe_inactivity;
static cvar_t* pe_inactivity_warning;
static cvar_t* pe_gametype;

static gclient_t* ConnectedClient(int client_num) {
    if (!level || !level->clients || !g_entities || client_num < 0 || client_num >= MAX_CLIENTS ||
        client_num >= level->maxclients) {
        return NULL;
    }

    gclient_t* client = &level->clients[client_num];
    return client->pers.connected == CON_CONNECTED ? client : NULL;
}

/*
 * The inactivity timer. ClientThink_real has it inline, so there is no function to hook, and
 * stopping the kick any later leaves the game half-way through moving the player. This walks
 * the same conditions (qagame 0x159df0) with the command that is about to run, and asks first.
 * A handler that cancels restarts the player's timer.
 */
static void CheckInactivity(int client_num) {
    gclient_t* client = ConnectedClient(client_num);
    if (!client || !svs || !svs->clients) {
        return;
    }

    const gentity_t* ent = &g_entities[client_num];
    const usercmd_t* cmd = &svs->clients[client_num].lastUsercmd;

    int server_time = cmd->serverTime;
    if (server_time > level->time + 200) {
        server_time = level->time + 200;
    }
    if (server_time < level->time - 1000) {
        server_time = level->time - 1000;
    }
    int msec = server_time - client->ps.commandTime;
    if (msec < 1) {
        return;
    }
    if (msec > 200) {
        msec = 200;
    }

    if (level->intermissionTime || level->timePauseBegin || (ent->r.svFlags & SVF_BOT) ||
        (client->deferredSpawnTime && client->deferredSpawnTime < level->time)) {
        return;
    }

    if (!pe_inactivity) {
        pe_inactivity         = Cvar_FindVar("g_inactivity");
        pe_inactivity_warning = Cvar_FindVar("g_inactivityWarning");
        pe_gametype           = Cvar_FindVar("g_gametype");
    }
    if (!pe_inactivity || !pe_inactivity_warning || !pe_gametype) {
        return;
    }

    // Anything here and the game zeroes the timer.
    if (!pe_inactivity->integer || (cmd->buttons & BUTTON_ATTACK) || cmd->forwardmove || cmd->rightmove ||
        cmd->upmove || client->sess.sessionTeam == TEAM_SPECTATOR || client->sess.privileges > PRIV_MOD) {
        return;
    }

    // BG_IsPlayersLeftGameType: Clan Arena, Freeze Tag, Attack & Defend and Red Rover. A player
    // sitting out a round there is not counted.
    int gametype    = pe_gametype->integer;
    int round_based = gametype == 4 || gametype == 9 || gametype == 11 || gametype == 12;
    int sitting_out = round_based && client->ps.pm_type != PM_NORMAL;
    if (sitting_out || client->pers.localClient) {
        return;
    }

    int idle    = client->pers.inactivityTime + msec;
    int allowed = 1;
    if (idle > pe_inactivity->integer * 1000) {
        allowed = !inactivity_kick_handler || InactivityKickDispatcher(client_num);
    } else if (idle > (pe_inactivity->integer - pe_inactivity_warning->integer) * 1000 &&
               !client->pers.inactivityWarning) {
        allowed = !inactivity_warning_handler ||
                  InactivityWarningDispatcher(client_num, pe_inactivity_warning->integer);
    }

    // The handler may have dropped them.
    if (!allowed && (client = ConnectedClient(client_num)) != NULL) {
        client->pers.inactivityTime    = 0;
        client->pers.inactivityWarning = 0;
    }
}

// Someone a spectator can be pointed at. The same test FollowCycle makes.
static int CanBeFollowed(int client_num) {
    gclient_t* client = ConnectedClient(client_num);
    return client && client->ps.pm_type != PM_SPECTATOR && !(client->ps.pm_flags & PMF_FOLLOW);
}

// Spectators, and players sitting out a round, who watch as spectators do.
static int IsWatching(const gclient_t* client) {
    return client->sess.sessionTeam == TEAM_SPECTATOR || client->ps.pm_type == PM_SPECTATOR;
}

static int WatchedBy(const gclient_t* client) {
    if (client->sess.spectatorState != SPECTATOR_FOLLOW) {
        return -1;
    }

    int target = client->sess.spectatorClient;
    if (target < 0 && (client->ps.pm_flags & PMF_FOLLOW)) {
        // follow1 and follow2 keep a negative number here; the copied playerState_t says who
        // that came to.
        target = client->ps.clientNum;
    }
    return target >= 0 && target < MAX_CLIENTS ? target : -1;
}

static void Follow(gclient_t* client, int client_num, int target) {
    client->queuedSpectatorFollow = qfalse;
    if (target >= 0) {
        client->sess.spectatorClient = target;
        client->sess.spectatorState  = SPECTATOR_FOLLOW;
        return;
    }

    // What StopFollowing writes.
    client->ps.persistant[PERS_TEAM] = client->sess.sessionTeam;
    client->ps.pm_type               = PM_SPECTATOR;
    client->ps.pm_flags &= ~PMF_FOLLOW;
    client->sess.spectatorState = SPECTATOR_FREE;
    client->ps.clientNum        = client_num;
}

static int Wanted(void) {
    return spectate_change_handler != NULL || watching_locks > 0;
}

static void Unlock(int client_num) {
    if (watching_lock[client_num] >= 0) {
        watching_lock[client_num] = -1;
        watching_locks--;
    }
}

// Compares who the slot is watching with what was last reported. `before` is the state to put
// back if a handler cancels, or NULL when the change is already past undoing.
static void CheckWatching(int client_num, const spectate_snapshot_t* before) {
    gclient_t* client = ConnectedClient(client_num);
    if (!client) {
        return;
    }

    int now = WatchedBy(client);
    if (!watching_tracked[client_num]) {
        watching_known[client_num]   = now;
        watching_tracked[client_num] = 1;
        return;
    }

    int held = watching_lock[client_num];
    if (held >= 0) {
        if (!IsWatching(client) || !CanBeFollowed(held)) {
            Unlock(client_num);
        } else {
            if (now != held) {
                Follow(client, client_num, held);
            }
            watching_known[client_num] = held;
            return;
        }
    }

    int previous = watching_known[client_num];
    if (now == previous) {
        return;
    }
    watching_known[client_num] = now;

    if (!spectate_change_handler || SpectateChangeDispatcher(client_num, previous, now)) {
        // A handler may have pointed them somewhere else again.
        if ((client = ConnectedClient(client_num)) != NULL) {
            watching_known[client_num] = WatchedBy(client);
        }
        return;
    }

    // Cancelled. Only their own input can be undone, and only while they are still where they
    // were: a spectator who has joined a team is no longer watching anyone.
    client = ConnectedClient(client_num);
    if (!client || !before || !before->taken || (int)client->sess.sessionTeam != before->team ||
        !IsWatching(client) || (previous >= 0 && !CanBeFollowed(previous))) {
        return;
    }

    if (before->state == SPECTATOR_FOLLOW) {
        client->sess.spectatorClient = before->client;
        client->sess.spectatorState  = SPECTATOR_FOLLOW;
    } else {
        Follow(client, client_num, -1);
    }
    client->queuedSpectatorFollow = before->queued;
    client->queuedSpectatorClient = before->queued_client;
    watching_known[client_num]    = previous;
}

void PlayerEvents_SpectateBefore(int client_num, spectate_snapshot_t* watching) {
    watching->taken = 0;
    if (!Wanted()) {
        return;
    }

    gclient_t* client = ConnectedClient(client_num);
    if (!client) {
        return;
    }

    // Anything the frame poll has not seen yet is reported now, so it is not mistaken for part
    // of what this call does.
    CheckWatching(client_num, NULL);
    if ((client = ConnectedClient(client_num)) == NULL) {
        return;
    }

    watching->taken         = 1;
    watching->state         = client->sess.spectatorState;
    watching->client        = client->sess.spectatorClient;
    watching->queued        = client->queuedSpectatorFollow;
    watching->queued_client = client->queuedSpectatorClient;
    watching->team          = client->sess.sessionTeam;
}

void PlayerEvents_SpectateAfter(int client_num, const spectate_snapshot_t* watching) {
    if (watching->taken) {
        CheckWatching(client_num, watching);
    }
}

void PlayerEvents_BeforeThink(int client_num, spectate_snapshot_t* watching) {
    if (inactivity_kick_handler || inactivity_warning_handler) {
        CheckInactivity(client_num);
    }
    PlayerEvents_SpectateBefore(client_num, watching);
}

void PlayerEvents_AfterThink(int client_num, const spectate_snapshot_t* watching) {
    PlayerEvents_SpectateAfter(client_num, watching);

    if (player_think_handler && svs && svs->clients && ConnectedClient(client_num)) {
        const usercmd_t* cmd = &svs->clients[client_num].lastUsercmd;
        PlayerThinkDispatcher(client_num, cmd->serverTime, cmd->angles, cmd->buttons, cmd->weapon,
                              cmd->forwardmove, cmd->rightmove, cmd->upmove);
    }
}

void PlayerEvents_Frame(void) {
    if (!level || !level->clients) {
        return;
    }

    if (!Wanted()) {
        // Nothing is listening, so nothing is tracked: the next hook starts from a fresh baseline.
        for (int i = 0; i < MAX_CLIENTS; i++) {
            watching_tracked[i] = 0;
        }
        return;
    }

    for (int i = 0; i < MAX_CLIENTS && i < level->maxclients; i++) {
        if (level->clients[i].pers.connected != CON_CONNECTED) {
            watching_tracked[i] = 0;
            Unlock(i);
            continue;
        }
        CheckWatching(i, NULL);
    }
}

const char* PlayerEvents_SetSpectating(int client_num, int target) {
    gclient_t* client = ConnectedClient(client_num);
    if (!client) {
        return "That player is not connected.";
    }
    if (!IsWatching(client)) {
        return "That player is not spectating.";
    }
    if (target >= 0 && (target == client_num || !CanBeFollowed(target))) {
        return "The target is not a player who can be followed.";
    }

    Follow(client, client_num, target);
    if (watching_tracked[client_num]) {
        watching_known[client_num] = target;
    }
    return NULL;
}

const char* PlayerEvents_SetSpectateLock(int client_num, int target) {
    if (client_num < 0 || client_num >= MAX_CLIENTS) {
        return "That player is not connected.";
    }
    if (target < 0) {
        Unlock(client_num);
        return NULL;
    }

    const char* refused = PlayerEvents_SetSpectating(client_num, target);
    if (refused) {
        return refused;
    }

    if (watching_lock[client_num] < 0) {
        watching_locks++;
    }
    watching_lock[client_num] = target;
    return NULL;
}

int PlayerEvents_SpectateLock(int client_num) {
    return client_num >= 0 && client_num < MAX_CLIENTS ? watching_lock[client_num] : -1;
}

const char* PlayerEvents_SetSpeedFactor(int client_num, float factor) {
    if (client_num < 0 || client_num >= MAX_CLIENTS) {
        return "That player is not connected.";
    }
    if (!(factor >= 0.0f && factor <= 100.0f)) {
        return "The factor has to be between 0 and 100.";
    }

    speed_factors += (factor != 1.0f) - (speed_factor[client_num] != 1.0f);
    speed_factor[client_num] = factor;
    return NULL;
}

float PlayerEvents_SpeedFactor(int client_num) {
    return client_num >= 0 && client_num < MAX_CLIENTS ? speed_factor[client_num] : 1.0f;
}

const char* PlayerEvents_HoldMove(int client_num, int which, int value) {
    if (client_num < 0 || client_num >= MAX_CLIENTS || (value != MOVE_FREE && !ConnectedClient(client_num))) {
        return "That player is not connected.";
    }
    if (which == MOVE_SPEED && value != MOVE_FREE && (value < 0 || value > 10000)) {
        return "The speed has to be between 0 and 10000.";
    }
    if (which == MOVE_GRAVITY && value != MOVE_FREE && (value < -10000 || value > 10000)) {
        return "The gravity has to be between -10000 and 10000.";
    }

    held_moves += (value != MOVE_FREE) - (held_move[which][client_num] != MOVE_FREE);
    held_move[which][client_num] = value;
    return NULL;
}

int PlayerEvents_HeldMove(int client_num, int which, int* value) {
    if (client_num < 0 || client_num >= MAX_CLIENTS || held_move[which][client_num] == MOVE_FREE) {
        return 0;
    }
    *value = held_move[which][client_num];
    return 1;
}

void PlayerEvents_BeforeMove(playerState_t* ps) {
    if ((!speed_factors && !held_moves) || !ps || ps->pm_type != PM_NORMAL) {
        return;
    }

    int client_num = ps->clientNum;
    if (client_num < 0 || client_num >= MAX_CLIENTS) {
        return;
    }
    // The game has just written its own values. The player's client predicts with what we
    // leave here, since the playerState is what it is sent.
    if (held_move[MOVE_GRAVITY][client_num] != MOVE_FREE) {
        ps->gravity = held_move[MOVE_GRAVITY][client_num];
    }
    if (held_move[MOVE_SPEED][client_num] != MOVE_FREE) {
        ps->speed = held_move[MOVE_SPEED][client_num];
    }
    if (speed_factor[client_num] != 1.0f) {
        ps->speed = (int)((float)ps->speed * speed_factor[client_num]);
    }
}

void PlayerEvents_SetAirControl(int client_num, int keep) {
    if (client_num >= 0 && client_num < MAX_CLIENTS) {
        air_control_keep[client_num] = keep < 0 ? -1 : (keep != 0);
    }
}

int PlayerEvents_AirControl(int client_num) {
    return client_num >= 0 && client_num < MAX_CLIENTS ? air_control_keep[client_num] : -1;
}

void PlayerEvents_Spawned(int client_num) {
    if (client_num < 0 || client_num >= MAX_CLIENTS || air_control_keep[client_num] < 0) {
        return;
    }

    gclient_t* client = ConnectedClient(client_num);
    if (!client) {
        return;
    }
    if (air_control_keep[client_num]) {
        client->ps.pm_flags |= PMF_AIR_CONTROL;
    } else {
        client->ps.pm_flags &= ~PMF_AIR_CONTROL;
    }
}

void PlayerEvents_ClientGone(int client_num) {
    if (client_num < 0 || client_num >= MAX_CLIENTS) {
        return;
    }
    watching_tracked[client_num] = 0;
    Unlock(client_num);
    PlayerEvents_SetSpeedFactor(client_num, 1.0f);
    PlayerEvents_HoldMove(client_num, MOVE_SPEED, MOVE_FREE);
    PlayerEvents_HoldMove(client_num, MOVE_GRAVITY, MOVE_FREE);
    air_control_keep[client_num] = -1;
}

void PlayerEvents_Reset(void) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        watching_tracked[i]        = 0;
        watching_known[i]          = -1;
        watching_lock[i]           = -1;
        speed_factor[i]            = 1.0f;
        air_control_keep[i]        = -1;
        held_move[MOVE_SPEED][i]   = MOVE_FREE;
        held_move[MOVE_GRAVITY][i] = MOVE_FREE;
    }
    watching_locks = 0;
    speed_factors  = 0;
    held_moves     = 0;
}
