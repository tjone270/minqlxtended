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


#include "features/footsteps.h"
#include "common.h"
#include "engine/game.h"
#include "engine/patterns.h"
#include "server/dllmain.h"
#include "server/hooks.h"


// Pmove's step rates per millisecond (PM_Footsteps).
#define BOB_DUCKED 0.5f
#define BOB_RUN 0.4f
#define BOB_SLOW 0.35f // running keys held, under 32 on both axes
#define BOB_WALK 0.3f

// PM_FootstepForSurface's surface flags.
#define SURF_NOSTEPS 0x2000
#define SURF_METALSTEPS 0x1000
#define SURF_SNOWSTEPS 0x80000
#define SURF_WOODSTEPS 0x100000

#define DF_NO_FOOTSTEPS 32

static cvar_t* qlx_footstepFix;

// In the game module, so it is found again on every load.
static G_TempEntity_ptr temp_entity;

static float phase[MAX_CLIENTS];   // step cycle the game's rounding dropped, 0 to 256
static int last_time[MAX_CLIENTS]; // ps.commandTime at the last look

void Footsteps_Init(void) {
    qlx_footstepFix = Cvar_Get("qlx_footstepFix", "1", CVAR_ARCHIVE);
}

void Footsteps_VmLoaded(void) {
    temp_entity = (G_TempEntity_ptr)PatternSearch((void*)((pint)qagame + 0xB000), 0xB0000, PTRN_G_TEMPENTITY,
                                                  MASK_G_TEMPENTITY);
    if (!temp_entity) {
        DebugPrint("WARNING: Unable to find G_TempEntity. qlx_footstepFix will do nothing...\n");
    }
}

void Footsteps_ClientGone(int client_num) {
    if (client_num >= 0 && client_num < MAX_CLIENTS) {
        phase[client_num]     = 0;
        last_time[client_num] = 0;
    }
}

// G_TempEntity ends the map with a G_Error when no slot is free.
static int HaveRoom(void) {
    if (level->num_entities < ENTITYNUM_MAX_NORMAL) {
        return 1;
    }
    for (int i = MAX_CLIENTS; i < ENTITYNUM_MAX_NORMAL; i++) {
        if (!g_entities[i].inuse) {
            return 1;
        }
    }
    return 0;
}

// PM_FootstepForSurface, on the same trace PM_GroundTrace makes.
static int SurfaceStep(const gentity_t* ent, int client_num) {
    trace_t trace = {0};
    vec3_t start  = {ent->client->ps.origin[0], ent->client->ps.origin[1], ent->client->ps.origin[2]};
    vec3_t end    = {start[0], start[1], start[2] - 0.25f};
    if (!Game_Trace(&trace, start, ent->r.mins, ent->r.maxs, end, client_num, MASK_PLAYERSOLID)) {
        return EV_FOOTSTEP;
    }

    int flags = trace.surfaceFlags;
    if (flags & SURF_NOSTEPS) {
        return 0;
    }
    if (flags & SURF_METALSTEPS) {
        return EV_FOOTSTEP_METAL;
    }
    if (flags & SURF_SNOWSTEPS) {
        return EV_FOOTSTEP_SNOW;
    }
    if (flags & SURF_WOODSTEPS) {
        return EV_FOOTSTEP_WOOD;
    }
    return EV_FOOTSTEP;
}

void Footsteps_AfterThink(int client_num) {
    if (!temp_entity || !g_entities || !level || !qlx_footstepFix || !qlx_footstepFix->integer ||
        client_num < 0 || client_num >= MAX_CLIENTS) {
        return;
    }

    gentity_t* ent    = &g_entities[client_num];
    gclient_t* client = ent->client;
    if (!client || !ent->inuse) {
        return;
    }

    const playerState_t* ps = &client->ps;
    const usercmd_t* cmd    = &client->pers.cmd;
    int before_time         = last_time[client_num];
    int msec                = ps->commandTime - before_time;
    last_time[client_num]   = ps->commandTime;
    if (!before_time || msec <= 0 || ps->pm_type != PM_NORMAL || ps->groundEntityNum == ENTITYNUM_NONE ||
        (ps->pm_flags & PMF_PAUSED)) {
        return;
    }
    // A spectator following someone carries that player's state and their own keys.
    if (ps->clientNum != client_num || client->sess.sessionTeam == TEAM_SPECTATOR) {
        return;
    }
    float vx = ps->velocity[0];
    float vy = ps->velocity[1];
    if (!cmd->forwardmove && !cmd->rightmove) {
        if (vx * vx + vy * vy < 25.0f) {
            phase[client_num] = 0; // the game zeroes its cycle for a player standing still
        }
        return;
    }

    // Pmove's own order. Only a run makes a footstep, and never with the Scout rune.
    float bobmove;
    int running = 0;
    if (ps->pm_flags & PMF_DUCKED) {
        bobmove = BOB_DUCKED;
    } else if (cmd->buttons & BUTTON_WALKING) {
        bobmove = BOB_WALK;
    } else if (vx < 32.0f && vx > -32.0f && vy < 32.0f && vy > -32.0f) {
        bobmove = BOB_SLOW;
    } else {
        bobmove = BOB_RUN;
        running = ps->stats[STAT_RUNE] != RUNE_SCOUT;
    }
    if (msec * bobmove >= 1.0f) {
        return; // long enough for the game's own cycle to move
    }

    // The same half-turn test as Pmove, on the game's cycle plus what it dropped.
    float before      = phase[client_num];
    float after       = before + msec * bobmove;
    int old           = (ps->bobCycle + (int)before) & 255;
    int now           = (ps->bobCycle + (int)after) & 255;
    phase[client_num] = after >= 256.0f ? after - 256.0f : after;
    if (!(((old + 64) ^ (now + 64)) & 128)) {
        return;
    }

    int event = 0;
    if (ent->waterlevel == 0) {
        cvar_t* dmflags = Cvar_FindVar("dmflags");
        if (running && !(dmflags && (dmflags->integer & DF_NO_FOOTSTEPS))) {
            event = SurfaceStep(ent, client_num);
        }
    } else if (ent->waterlevel == 1) {
        event = EV_FOOTSPLASH;
    } else if (ent->waterlevel == 2) {
        event = EV_SWIM;
    }
    if (!event || !HaveRoom()) {
        return;
    }

    // A plain event at the player's feet. clientNum tells clients whose step it is.
    vec3_t origin     = {ps->origin[0], ps->origin[1], ps->origin[2]};
    gentity_t* step   = temp_entity(origin, event);
    step->s.clientNum = client_num;
}

// Bots move inside the game's frame, with no command of their own to hook.
void Footsteps_Frame(void) {
    if (!temp_entity || !g_entities || !sv_maxclients || !qlx_footstepFix || !qlx_footstepFix->integer) {
        return;
    }
    for (int i = 0; i < sv_maxclients->integer && i < MAX_CLIENTS; i++) {
        if (g_entities[i].r.svFlags & SVF_BOT) {
            Footsteps_AfterThink(i);
        }
    }
}
