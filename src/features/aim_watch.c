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

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "common.h"
#include "features/aim_watch.h"
#include "server/dllmain.h"
#include "server/hooks.h"

// tools/ucmd_aim.py: WINDOW_MS and HITSCAN. Change one and change the other.
#define WINDOW_MS 100
const int aim_weapons[AIM_WEAPONS]                 = {WP_MACHINEGUN, WP_SHOTGUN, WP_LIGHTNING, WP_RAILGUN, WP_CHAINGUN, WP_HMG};
static const char* const weapon_names[AIM_WEAPONS] = {"MG", "SG", "LG", "RG", "CG", "HMG"};

const int aim_step_edges[AIM_STEP_BUCKETS - 1] = {50, 100, 200, 400, 800, 1600, 3200};

// Enough for the window at 1000 commands a second.
#define VIEWS 128

typedef struct {
    int time;      // ps.commandTime once the command had run
    int16_t pitch; // the view as the shorts the game builds it from
    int16_t yaw;
    int16_t delta_yaw; // ps.delta_angles, which a teleport or a spawn rewrites
} view_t;

typedef struct {
    view_t views[VIEWS];
    unsigned next; // total written; the newest is views[(next - 1) % VIEWS]
    aim_stats_t stats;
} aim_t;

static cvar_t* qlx_aimStats;
static aim_t watched[MAX_CLIENTS];

// The shot FireWeapon is in the middle of. One at a time.
static int shot_slot = -1;
static int shot_weapon;
static int shot_traced;
static int shot_hit;
static double shot_offset; // negative for no target
static uint64_t shot_moved;
static int damage_depth;

void AimWatch_Init(void) {
    qlx_aimStats = Cvar_Get("qlx_aimStats", "1", CVAR_ARCHIVE);
}

static int Enabled(void) {
    return qlx_aimStats && qlx_aimStats->integer && g_entities;
}

// Where the client looks now: the command's angles plus delta_angles, as PM_UpdateViewAngles
// adds them.
static view_t ViewNow(const gclient_t* client) {
    view_t v;
    v.time      = client->ps.commandTime;
    v.pitch     = (int16_t)((client->pers.cmd.angles[0] + client->ps.delta_angles[0]) & 0xFFFF);
    v.yaw       = (int16_t)((client->pers.cmd.angles[1] + client->ps.delta_angles[1]) & 0xFFFF);
    v.delta_yaw = (int16_t)(client->ps.delta_angles[1] & 0xFFFF);
    return v;
}

static void Forward(const view_t* v, double out[3]) {
    double pitch = v->pitch * (2.0 * M_PI / 65536.0);
    double yaw   = v->yaw * (2.0 * M_PI / 65536.0);
    out[0]       = cos(pitch) * cos(yaw);
    out[1]       = cos(pitch) * sin(yaw);
    out[2]       = -sin(pitch);
}

static double AngleBetween(const double a[3], const double b[3]) {
    double la = sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
    double lb = sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
    if (la == 0 || lb == 0) {
        return 0;
    }
    double c = (a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb);
    c        = c > 1 ? 1 : c < -1 ? -1
                                  : c;
    return acos(c) * (180.0 / M_PI);
}

void AimWatch_AfterThink(int client_num) {
    if (!Enabled() || client_num < 0 || client_num >= MAX_CLIENTS) {
        return;
    }
    const gentity_t* ent = &g_entities[client_num];
    if (!ent->inuse || !ent->client) {
        return;
    }

    aim_t* w = &watched[client_num];
    view_t v = ViewNow(ent->client);
    if (w->next && w->views[(w->next - 1) % VIEWS].time == v.time) {
        return; // no command has run since the last look
    }
    w->views[w->next++ % VIEWS] = v;
}

void AimWatch_Frame(void) {
    if (!Enabled() || !sv_maxclients) {
        return;
    }
    for (int i = 0; i < sv_maxclients->integer && i < MAX_CLIENTS; i++) {
        if (g_entities[i].r.svFlags & SVF_BOT) {
            AimWatch_AfterThink(i);
        }
    }
}

void AimWatch_ShotBegin(const gentity_t* ent) {
    if (!Enabled() || shot_slot >= 0 || !ent || !ent->client) {
        return;
    }
    ptrdiff_t slot = ent - g_entities;
    if (slot < 0 || slot >= MAX_CLIENTS) {
        return;
    }

    for (int i = 0; i < AIM_WEAPONS; i++) {
        if (aim_weapons[i] == ent->s.weapon) {
            shot_slot    = (int)slot;
            shot_weapon  = i;
            shot_traced  = 0;
            shot_hit     = 0;
            shot_offset  = -1;
            shot_moved   = 0;
            damage_depth = 0;
            return;
        }
    }
}

void AimWatch_Link(const gentity_t* ent) {
    if (shot_slot < 0 || shot_traced || damage_depth || !ent) {
        return;
    }
    ptrdiff_t n = ent - g_entities;
    if (n >= 0 && n < MAX_CLIENTS && n != shot_slot) {
        shot_moved |= 1ull << n;
    }
}

void AimWatch_Damage(int entering) {
    if (shot_slot >= 0) {
        damage_depth += entering ? 1 : -1;
    }
}

// Somebody the shooter could be aiming at: alive, in play, and on another team where there are teams.
static int IsTarget(const gentity_t* shooter, const gentity_t* e) {
    if (e == shooter || !e->inuse || !e->client || e->health <= 0) {
        return 0;
    }
    team_t team = e->client->sess.sessionTeam;
    return team != TEAM_SPECTATOR && (team == TEAM_FREE || team != shooter->client->sess.sessionTeam);
}

static void MeasureOffset(const float* start) {
    const gentity_t* shooter = &g_entities[shot_slot];
    view_t now               = ViewNow(shooter->client);
    double view[3];
    Forward(&now, view);

    // The players the game moved back for this shot. With none, everyone who is linked.
    uint64_t moved = shot_moved;
    for (int n = 0; n < MAX_CLIENTS; n++) {
        const gentity_t* e = &g_entities[n];
        if (!(moved ? (moved >> n) & 1 : e->r.linked) || !IsTarget(shooter, e)) {
            continue;
        }
        double to[3];
        for (int i = 0; i < 3; i++) {
            to[i] = e->r.currentOrigin[i] + (e->r.mins[i] + e->r.maxs[i]) / 2 - start[i];
        }
        double offset = AngleBetween(view, to);
        if (shot_offset < 0 || offset < shot_offset) {
            shot_offset = offset;
        }
    }
}

void AimWatch_Trace(const trace_t* tr, const float* start) {
    if (shot_slot < 0 || damage_depth || !tr || !start) {
        return;
    }
    if (!shot_traced) {
        shot_traced = 1;
        MeasureOffset(start);
    }
    if (tr->entityNum >= 0 && tr->entityNum < MAX_CLIENTS &&
        IsTarget(&g_entities[shot_slot], &g_entities[tr->entityNum])) {
        shot_hit = 1;
    }
}

void AimWatch_ShotEnd(void) {
    if (shot_slot < 0) {
        return;
    }
    int slot  = shot_slot;
    shot_slot = -1;
    if (!shot_traced || !g_entities || !g_entities[slot].client) {
        return;
    }

    // turn_before() in the tool: every step whose earlier command is inside the window.
    aim_t* w       = &watched[slot];
    view_t later   = ViewNow(g_entities[slot].client);
    int now        = later.time;
    double total   = 0;
    double fastest = 0;
    double a[3];
    double b[3];
    Forward(&later, b);
    for (unsigned back = 1; back <= VIEWS && back <= w->next; back++) {
        const view_t* earlier = &w->views[(w->next - back) % VIEWS];
        if (earlier->time >= later.time) {
            if (earlier->time == later.time) {
                continue; // the shot's own command, already noted
            }
            break;
        }
        if (now - earlier->time > WINDOW_MS) {
            break;
        }
        // A teleport or a spawn turned the view between these two. Yaw alone tells: the game
        // moves the pitch's delta itself to stop the view at straight up or down.
        if (earlier->delta_yaw != later.delta_yaw) {
            break;
        }
        if (earlier->pitch == later.pitch && earlier->yaw == later.yaw) {
            later.time = earlier->time; // no turn, and `b` still stands
            continue;
        }
        Forward(earlier, a);
        double step = AngleBetween(a, b);
        total += step;
        double speed = step * 1000 / (later.time - earlier->time);
        if (speed > fastest) {
            fastest = speed;
        }
        later = *earlier;
        memcpy(b, a, sizeof(b));
    }

    aim_row_t* row = &w->stats.rows[shot_weapon][shot_hit];
    row->shots++;
    row->turn_sum += total;
    if (shot_offset >= 0) {
        row->offset_shots++;
        row->offset_sum += shot_offset;
    }
    if (fastest > row->step_max) {
        row->step_max = fastest;
    }
    int bucket = 0;
    while (bucket < AIM_STEP_BUCKETS - 1 && fastest >= aim_step_edges[bucket]) {
        bucket++;
    }
    row->steps[bucket]++;
}

int AimWatch_Stats(int client_num, aim_stats_t* out) {
    if (client_num < 0 || client_num >= MAX_CLIENTS) {
        return 0;
    }
    *out = watched[client_num].stats;
    return 1;
}

void AimWatch_ClientGone(int client_num) {
    if (client_num >= 0 && client_num < MAX_CLIENTS) {
        memset(&watched[client_num], 0, sizeof(watched[client_num]));
        if (shot_slot == client_num) {
            shot_slot = -1; // dropped by a handler in the middle of their own shot
        }
    }
}

void AimWatch_Reset(void) {
    memset(watched, 0, sizeof(watched));
}

void AimWatch_Report(void) {
    if (!svs || !svs->clients || !sv_maxclients || !qlx_aimStats) {
        return;
    }
    if (!qlx_aimStats->integer) {
        ENGINE_PRINTF("Aim: qlx_aimStats is 0.\n");
        return;
    }

    int header = 0;
    for (int i = 0; i < sv_maxclients->integer && i < MAX_CLIENTS; i++) {
        const client_t* cl = &svs->clients[i];
        if (cl->state < CS_CONNECTED) {
            continue;
        }
        for (int weapon = 0; weapon < AIM_WEAPONS; weapon++) {
            for (int hit = 1; hit >= 0; hit--) {
                const aim_row_t* row = &watched[i].stats.rows[weapon][hit];
                if (!row->shots) {
                    continue;
                }
                if (!header) {
                    header = 1;
                    ENGINE_PRINTF("Aim, per hitscan shot: mean offset from the nearest target, mean turn over the "
                                  "100 ms before, fastest step.\n");
                    ENGINE_PRINTF("slot  wpn        shots  offset   turn  max step  steps under 50/100/200/400/800/"
                                  "1600/3200 deg/s and over  name\n");
                }
                ENGINE_PRINTF("%4d  %-3s  %-4s  %5u  %6.2f  %5.2f  %8.0f  %u/%u/%u/%u/%u/%u/%u/%u  %s\n", i,
                              weapon_names[weapon], hit ? "hit" : "miss", row->shots,
                              row->offset_shots ? row->offset_sum / row->offset_shots : 0.0,
                              row->turn_sum / row->shots, row->step_max, row->steps[0], row->steps[1], row->steps[2],
                              row->steps[3], row->steps[4], row->steps[5], row->steps[6], row->steps[7], cl->name);
            }
        }
    }
    if (!header) {
        ENGINE_PRINTF("Aim: no hitscan shots yet.\n");
    }
}
