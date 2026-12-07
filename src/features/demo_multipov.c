/*
Copyright (C) 2026 alexeytihomirov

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

/*
 * The multi-POV recording: see demo_multipov.h. Per server frame it writes one message,
 *
 *   long reliableAcknowledge (the last server command sequence written)
 *   { svc_serverCommand, long seq, string text }   the commands since the last frame
 *   svc_snapshot, long serverTime, byte deltaNum, byte snapFlags, areamask,
 *   playerState delta, packet entities, svc_EOF
 *
 * and a gamestate at the start of every segment. The engine's entityState_t and playerState_t
 * are laid out differently from the codec's, so everything is converted field by field before
 * it reaches DemoMsg_WriteDelta*. The only engine state read is what SV_BuildClientSnapshot
 * reads itself: sv.gentities, sv.gameClients, sv.configstrings and sv.svEntities[].baseline, and
 * the game module's session team to tell players from spectators.
 */

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "demo_multipov.h"
#include "demos.h"
#include "engine/protocol.h"
#include "profile.h"
#ifndef NOPY
#include "scoreboard.h"
#endif
#include "server/dllmain.h"
#include "stream.h"

#define MP_SLOT DEMO_MULTIPOV_SLOT

// The client keeps at most this many entities of one snapshot (MAX_ENTITIES_IN_SNAPSHOT), and a
// server never sends more (SV_AddEntToSnapshot stops at MAX_SNAPSHOT_ENTITIES).
#define MP_MAX_SNAPSHOT_ENTITIES 256

// The player data channel; see demo_multipov.h.
#define MP_CHANNEL_TAG 0xFB02 // in frame
#define MP_CHANNEL_BITS 586
static cvar_t* sv_demoMultiPovChannel;
static int mp_logged_channel;

// What a real follow spectator carries.
#define MP_SPECTATOR_VIEWHEIGHT 26
#define MP_PERS_TEAM 3 // the persistant[] index of the team

// The recording's own CS_PLAYERS row: a spectator called "multipov".
static const char mp_player_row[] =
    "n\\multipov\\t\\3\\model\\sarge\\hmodel\\sarge\\c1\\1\\c2\\1\\hc\\100\\w\\0\\l\\0\\tt\\0\\tl\\0";

/*
 * A player who joins mid-recording. In FFA and duel cgame defers loading a new client's models
 * and lends it those of a client below cgs.maxclients that has them (CG_SetDeferredClientInfo). In
 * a recording whose only other client is its own spectator, in slot sv_maxclients, it finds none,
 * leaves the models empty, and playback stops on "Invalid models for player entity". So the
 * recording's serverinfo counts one client more, which takes the spectator in.
 */
static char mp_bcs[BIG_INFO_STRING]; // a serverinfo split over bcs0/bcs1/bcs2, being put together
static size_t mp_bcs_len;
static int mp_bcs_open;

// in, an info string, into out with sv_maxclients one higher. Unchanged if it has no such key or
// the result would not fit.
static void mp_fix_serverinfo(char* out, size_t n, const char* in) {
    snprintf(out, n, "%s", in);
    const char* key = strstr(in, "\\sv_maxclients\\");
    // A key starts right after a separator at an even position; check it is not a value.
    while (key) {
        int seps = 0;
        for (const char* c = in; c < key; c++) {
            seps += *c == '\\';
        }
        if (seps % 2 == 0) {
            break;
        }
        key = strstr(key + 1, "\\sv_maxclients\\");
    }
    if (!key) {
        return;
    }
    const char* value = key + strlen("\\sv_maxclients\\");
    const char* end   = strchr(value, '\\');
    size_t vlen       = end ? (size_t)(end - value) : strlen(value);
    int written       = snprintf(out, n, "%.*s%d%s", (int)(value - in), in, atoi(value) + 1, value + vlen);
    if (written < 0 || (size_t)written >= n) {
        snprintf(out, n, "%s", in);
    }
}

// One message, gamestate or frame. The client refuses a message over MAX_MSGLEN.
static byte mp_msg_buf[MAX_MSGLEN];

// Server commands between two frames. The engine refuses a command longer than 1022 characters
// (SV_SendServerCommand), so nothing longer is kept either.
#define MP_CMD_RING 512
#define MP_CMD_MAX_LEN 1022
// Per message: the client keeps 64 server commands (MAX_RELIABLE_COMMANDS) and cgame fails on a
// command cycled out of that ring, and a message has to stay under MAX_MSGLEN with a full
// snapshot in it. Anything past either bound waits for the next frame.
#define MP_CMDS_PER_MSG 48
#define MP_CMD_BYTES_PER_MSG 12288
static char mp_cmd_text[MP_CMD_RING][MP_CMD_MAX_LEN + 1];
static unsigned mp_cmd_head, mp_cmd_tail;

static int32_t mp_seq = 1;     // block sequence the next message gets
static int32_t mp_cmd_seq;     // last server command sequence written
static int mp_recording;       // a segment or POV was open at the end of the last frame
static int mp_cmd_source = -1; // the client whose own commands are recorded, -1 for none

static int mp_last_time;
static int mp_have_time;
static int mp_serverid;
static int mp_serverid_valid;
static int mp_followed = -1;
static int mp_areabytes;

// The free spectator's place while nobody plays: the first info_player_intermission.
static int mp_anchor_looked;
static int mp_anchor_found;
static vec3_t mp_anchor_origin;
static vec3_t mp_anchor_angles;

// The last frame written, what the next one deltas against.
static int mp_prev_valid;
static demo_playerState_t mp_prev_ps;
static demo_entityState_t mp_prev_ents[MAX_GENTITIES];
static int mp_prev_count;

// Baselines as the reader has them: what the last gamestate sent, zero for the rest.
static demo_entityState_t mp_baselines[MAX_GENTITIES];

// This frame.
static demo_entityState_t mp_cur_ents[MAX_GENTITIES];
static int mp_cur_count;

typedef struct {
    demo_entityState_t es;
    int drop_class; // 0 never dropped, 1 ET_ITEM, 2 any other non-player entity
    float dist2;
    int dropped;
} mp_cand_t;
static mp_cand_t mp_cand[MAX_GENTITIES];

// Once-per-map log lines.
static int mp_logged_cap;
static int mp_logged_size;
static int mp_logged_cmds;

/*
 * Engine structs to the codec's.
 */

static void mp_conv_trajectory(demo_trajectory_t* o, const trajectory_t* t) {
    o->trType     = (int)t->trType;
    o->trTime     = t->trTime;
    o->trDuration = t->trDuration;
    memcpy(o->trBase, t->trBase, sizeof(o->trBase));
    memcpy(o->trDelta, t->trDelta, sizeof(o->trDelta));
    // The engine keeps gravity as a float. Protocol 91 sends those 32 bits as an integer field.
    memcpy(&o->gravity, &t->gravity, sizeof(o->gravity));
}

static void mp_conv_entity(demo_entityState_t* o, const entityState_t* s, int number) {
    memset(o, 0, sizeof(*o));
    o->number = number;
    o->eType  = s->eType;
    o->eFlags = s->eFlags;
    mp_conv_trajectory(&o->pos, &s->pos);
    mp_conv_trajectory(&o->apos, &s->apos);
    o->time  = s->time;
    o->time2 = s->time2;
    memcpy(o->origin, s->origin, sizeof(o->origin));
    memcpy(o->origin2, s->origin2, sizeof(o->origin2));
    memcpy(o->angles, s->angles, sizeof(o->angles));
    memcpy(o->angles2, s->angles2, sizeof(o->angles2));
    o->otherEntityNum  = s->otherEntityNum;
    o->otherEntityNum2 = s->otherEntityNum2;
    o->groundEntityNum = s->groundEntityNum;
    o->constantLight   = s->constantLight;
    o->loopSound       = s->loopSound;
    o->modelindex      = s->modelindex;
    o->modelindex2     = s->modelindex2;
    o->clientNum       = s->clientNum;
    o->frame           = s->frame;
    o->solid           = s->solid;
    o->event           = s->event;
    o->eventParm       = s->eventParm;
    o->powerups        = s->powerups;
    o->weapon          = s->weapon;
    o->legsAnim        = s->legsAnim;
    o->torsoAnim       = s->torsoAnim;
    o->generic1        = s->generic1;
    o->jumpTime        = s->jumpTime;
    o->doubleJumped    = s->doubleJumped;
    o->health          = s->health;
    o->armor           = s->armor;
    o->location        = s->location;
}

static void mp_conv_ps(demo_playerState_t* o, const playerState_t* p) {
    memset(o, 0, sizeof(*o));
    o->commandTime = p->commandTime;
    o->pm_type     = p->pm_type;
    o->bobCycle    = p->bobCycle;
    o->pm_flags    = p->pm_flags;
    o->pm_time     = p->pm_time;
    memcpy(o->origin, p->origin, sizeof(o->origin));
    memcpy(o->velocity, p->velocity, sizeof(o->velocity));
    o->weaponTime = p->weaponTime;
    o->gravity    = p->gravity;
    o->speed      = p->speed;
    for (int i = 0; i < 3; i++) {
        o->delta_angles[i] = p->delta_angles[i];
    }
    o->groundEntityNum = p->groundEntityNum;
    o->legsTimer       = p->legsTimer;
    o->legsAnim        = p->legsAnim;
    o->torsoTimer      = p->torsoTimer;
    o->torsoAnim       = p->torsoAnim;
    o->movementDir     = p->movementDir;
    memcpy(o->grapplePoint, p->grapplePoint, sizeof(o->grapplePoint));
    o->eFlags        = p->eFlags;
    o->eventSequence = p->eventSequence;
    for (int i = 0; i < MAX_PS_EVENTS; i++) {
        o->events[i]     = p->events[i];
        o->eventParms[i] = p->eventParms[i];
    }
    o->externalEvent     = p->externalEvent;
    o->externalEventParm = p->externalEventParm;
    o->clientNum         = p->clientNum;
    o->weapon            = p->weapon;
    o->weaponstate       = p->weaponstate;
    memcpy(o->viewangles, p->viewangles, sizeof(o->viewangles));
    o->viewheight  = p->viewheight;
    o->damageEvent = p->damageEvent;
    o->damageYaw   = p->damageYaw;
    o->damagePitch = p->damagePitch;
    o->damageCount = p->damageCount;
    for (int i = 0; i < MAX_STATS; i++) {
        o->stats[i] = p->stats[i];
    }
    for (int i = 0; i < MAX_PERSISTANT; i++) {
        o->persistant[i] = p->persistant[i];
    }
    for (int i = 0; i < MAX_POWERUPS; i++) {
        o->powerups[i] = p->powerups[i];
    }
    for (int i = 0; i < MAX_WEAPONS; i++) {
        o->ammo[i] = p->ammo[i];
    }
    o->generic1        = p->generic1;
    o->loopSound       = p->loopSound;
    o->jumppad_ent     = p->jumppad_ent;
    o->doubleJumped    = p->doubleJumped;
    o->jumpTime        = p->jumpTime;
    o->crouchTime      = p->crouchTime;
    o->crouchSlideTime = p->crouchSlideTime;
    o->location        = p->location;
    o->fov             = p->fov;
    o->forwardmove     = p->forwardmove;
    o->rightmove       = p->rightmove;
    o->upmove          = p->upmove;
    o->weaponPrimary   = p->weaponPrimary;
}

/*
 * World access.
 */

static int mp_maxclients(void) {
    int n = sv_maxclients ? sv_maxclients->integer : 0;
    if (n > MAX_CLIENTS) {
        n = MAX_CLIENTS;
    }
    if (level && level->maxclients < n) {
        n = level->maxclients;
    }
    return n < 0 ? 0 : n;
}

static const playerState_t* mp_ps(int c) {
    return (const playerState_t*)((const byte*)sv->gameClients + (size_t)c * (size_t)sv->gameClientSize);
}

static const sharedEntity_t* mp_gent(int n) {
    return (const sharedEntity_t*)((const byte*)sv->gentities + (size_t)n * (size_t)sv->gentitySize);
}

// Connected and in the game, i.e. not a spectator, by the game module's own session team.
static int mp_in_game(int c) {
    if (c < 0 || c >= mp_maxclients() || !level || !level->clients) {
        return 0;
    }
    if (!svs->clients || svs->clients[c].state < CS_CONNECTED) {
        return 0;
    }
    const gclient_t* cl = &level->clients[c];
    return cl->pers.connected == CON_CONNECTED && cl->sess.sessionTeam != TEAM_SPECTATOR;
}

// The lowest slot in the game, kept until that player leaves the game.
static void mp_update_followed(void) {
    if (mp_followed >= 0 && mp_in_game(mp_followed)) {
        return;
    }
    mp_followed = -1;
    int n       = mp_maxclients();
    for (int c = 0; c < n; c++) {
        if (mp_in_game(c)) {
            mp_followed = c;
            return;
        }
    }
}

// Whose own commands go in the file: the followed player's, and while nobody plays the lowest
// active client's. A configstring change goes to each client on its own, so without one source
// the recording would miss it.
static void mp_update_cmd_source(void) {
    if (mp_followed >= 0) {
        mp_cmd_source = mp_followed;
        return;
    }
    mp_cmd_source = -1;
    int n         = mp_maxclients();
    for (int c = 0; c < n; c++) {
        if (svs->clients[c].state == CS_ACTIVE) {
            mp_cmd_source = c;
            return;
        }
    }
}

// The map's area byte count, as SV_BuildClientSnapshot last wrote it for any active client: a
// real client's last built frame is behind outgoingSequence, a bot's (never transmitted) at it.
static void mp_update_areabytes(void) {
    int n = mp_maxclients();
    for (int c = 0; c < n; c++) {
        const client_t* cl = &svs->clients[c];
        if (cl->state != CS_ACTIVE) {
            continue;
        }
        int bot = cl->gentity && (cl->gentity->r.svFlags & SVF_BOT);
        int idx = bot ? cl->netchan.outgoingSequence : cl->netchan.outgoingSequence - 1;
        int ab  = cl->frames[idx & PACKET_MASK].areabytes;
        if (ab >= 1 && ab <= MAX_MAP_AREA_BYTES) {
            mp_areabytes = ab;
            return;
        }
    }
}

static void mp_find_anchor(void) {
    if (mp_anchor_looked || !g_entities || !level) {
        return;
    }
    mp_anchor_looked = 1;
    mp_anchor_found  = 0;
    int n            = level->num_entities;
    if (n > MAX_GENTITIES) {
        n = MAX_GENTITIES;
    }
    for (int i = 0; i < n; i++) {
        const gentity_t* e = &g_entities[i];
        if (e->inuse && e->classname && !strcmp(e->classname, "info_player_intermission")) {
            memcpy(mp_anchor_origin, e->s.origin, sizeof(mp_anchor_origin));
            memcpy(mp_anchor_angles, e->s.angles, sizeof(mp_anchor_angles));
            mp_anchor_found = 1;
            return;
        }
    }
}

static void mp_reset_logs(void) {
    mp_logged_channel = 0;
    mp_logged_cap     = 0;
    mp_logged_size    = 0;
    mp_logged_cmds    = 0;
}

/*
 * Frame contents.
 */

// The followed player's playerState as a follow spectator gets it, or the free spectator while
// nobody plays.
static void mp_build_ps(demo_playerState_t* ps, int recorder, int server_time) {
    if (mp_followed >= 0) {
        mp_conv_ps(ps, mp_ps(mp_followed));
        ps->pm_flags |= PMF_FOLLOW;
        ps->pm_type = PM_SPECTATOR;
        return;
    }
    memset(ps, 0, sizeof(*ps));
    ps->clientNum                = recorder;
    ps->pm_type                  = PM_SPECTATOR;
    ps->commandTime              = server_time;
    ps->viewheight               = MP_SPECTATOR_VIEWHEIGHT;
    ps->persistant[MP_PERS_TEAM] = TEAM_SPECTATOR;
    mp_find_anchor();
    if (mp_anchor_found) {
        memcpy(ps->origin, mp_anchor_origin, sizeof(ps->origin));
        memcpy(ps->viewangles, mp_anchor_angles, sizeof(ps->viewangles));
    }
}

typedef struct {
    uint8_t bits[(MP_CHANNEL_BITS + 7) / 8];
    int pos;
    int overflow;
} mp_bits_t;

static void mp_put(mp_bits_t* b, uint32_t value, int count) {
    if (b->pos + count > MP_CHANNEL_BITS) {
        b->overflow = 1;
        return;
    }
    for (int i = 0; i < count; i++, b->pos++) {
        if (value >> i & 1) {
            b->bits[b->pos >> 3] |= (uint8_t)(1u << (b->pos & 7));
        }
    }
}

static uint32_t mp_get(const mp_bits_t* b, int at, int count) {
    uint32_t v = 0;
    for (int i = 0; i < count; i++) {
        if (b->bits[(at + i) >> 3] >> ((at + i) & 7) & 1) {
            v |= 1u << i;
        }
    }
    return v;
}

// One value of the slot whose mask bit is mask_bit, whole or not at all: one that does not fit
// leaves the mask, so the reader never meets a slot without its value. kind 0: 0..255 in 9 bits,
// anything else as its low 16 bits in 17. kind 1: 21 bits as they are.
static void mp_put_value(mp_bits_t* b, int mask_bit, int kind, int v) {
    int small = v >= 0 && v <= 255;
    int need  = kind ? 21 : (small ? 9 : 17);
    if (b->pos + need > MP_CHANNEL_BITS) {
        b->bits[mask_bit >> 3] &= (uint8_t)~(1u << (mask_bit & 7));
        b->overflow = 1;
        return;
    }
    if (kind) {
        mp_put(b, (uint32_t)v & 0x1fffff, 21);
    } else if (small) {
        mp_put(b, 0, 1);
        mp_put(b, (uint32_t)v, 8);
    } else {
        mp_put(b, 1, 1);
        mp_put(b, (uint32_t)v & 0xffff, 16);
    }
}

// Player c's playerState into the spare fields of his own entity; see demo_multipov.h.
static void mp_pack_channel(demo_entityState_t* o, const playerState_t* p, int server_time) {
    mp_bits_t b;
    memset(&b, 0, sizeof(b));

    uint64_t mask = 0;
    for (int i = 1; i < 16; i++) {
        mask |= (uint64_t)(p->ammo[i] != 0) << (i - 1);
        mask |= (uint64_t)(p->powerups[i] != 0) << (15 + i - 1);
    }
    for (int i = 0; i < 16; i++) {
        mask |= (uint64_t)(p->stats[i] != 0) << (30 + i);
        mask |= (uint64_t)(p->persistant[i] != 0) << (46 + i);
    }
    mp_put(&b, (uint32_t)mask, 32);
    mp_put(&b, (uint32_t)(mask >> 32), 30);
    mp_put(&b, (uint32_t)p->pm_flags & 0xffffff, 24);
    mp_put(&b, (uint32_t)p->pm_type & 15, 4);
    mp_put(&b, (uint32_t)p->weaponstate & 15, 4);
    // The entity's eFlags are the playerState's but for EF_DEAD, which the game sets on the entity.
    uint32_t eflags = ((uint32_t)p->eFlags ^ (uint32_t)o->eFlags) & 0x7ffff;
    mp_put(&b, eflags != 0, 1);
    if (eflags) {
        mp_put(&b, eflags, 19);
    }
    int overflow_at = b.pos;
    mp_put(&b, 0, 1);

    for (int i = 1; i < 16; i++) {
        if (p->ammo[i]) {
            mp_put_value(&b, i - 1, 0, p->ammo[i]);
        }
    }
    for (int i = 1; i < 16; i++) {
        if (!p->powerups[i]) {
            continue;
        }
        // Signed: a slot can still hold a time that has just passed.
        int64_t left = (int64_t)p->powerups[i] - server_time;
        if (p->powerups[i] == 0x7fffffff || left >= 0xfffff) {
            left = 0xfffff;
        } else if (left < -0x100000) {
            left = -0x100000;
        }
        mp_put_value(&b, 15 + i - 1, 1, (int)left);
    }
    for (int i = 0; i < 16; i++) {
        if (p->stats[i]) {
            mp_put_value(&b, 30 + i, 0, p->stats[i]);
        }
    }
    for (int i = 0; i < 16; i++) {
        if (p->persistant[i]) {
            mp_put_value(&b, 46 + i, 0, p->persistant[i]);
        }
    }
    if (b.overflow) {
        b.bits[overflow_at >> 3] |= (uint8_t)(1u << (overflow_at & 7));
        if (!mp_logged_channel) {
            mp_logged_channel = 1;
            DebugPrint("demo: a player's state did not fit the multi-POV data channel; some slots are left out\n");
        }
    }

    int32_t* words[8] = {&o->pos.trTime, &o->pos.trDuration, &o->pos.gravity, &o->apos.trTime,
                         &o->apos.trDuration, &o->apos.gravity, &o->time2, &o->jumpTime};
    for (int i = 0; i < 8; i++) {
        *words[i] = (int32_t)mp_get(&b, i * 32, 32);
    }
    float* floats[13] = {&o->origin[0], &o->origin[1], &o->origin[2], &o->origin2[0], &o->origin2[1],
                         &o->origin2[2], &o->angles[0], &o->angles[2], &o->angles2[0], &o->angles2[2],
                         &o->apos.trDelta[0], &o->apos.trDelta[1], &o->apos.trDelta[2]};
    for (int i = 0; i < 13; i++) {
        *floats[i] = (float)mp_get(&b, 256 + i * 24, 24); // below 2^24, so exact
    }
    o->otherEntityNum = (int)mp_get(&b, 568, 10);
    o->modelindex     = (int)mp_get(&b, 578, 8);
    o->frame          = MP_CHANNEL_TAG;
}

// Every entity a client could be sent, without the PVS: SV_AddEntitiesVisibleFromPoint's
// per-entity tests as they come out for a follow spectator of the followed player. In entity
// number order.
static int mp_collect_entities(const float* eye) {
    int count = 0;
    int n     = sv->num_entities;
    if (n > MAX_GENTITIES) {
        n = MAX_GENTITIES;
    }
    for (int e = 0; e < n; e++) {
        const sharedEntity_t* ent = mp_gent(e);
        if (!ent->r.linked) {
            continue;
        }
        if (ent->s.eType < 0 || ent->s.eType > 0xFF) { // eType is 8 bits on the wire
            continue;
        }
        int flags = ent->r.svFlags;
        if (flags & SVF_NOCLIENT) {
            continue;
        }
        if ((flags & SVF_SINGLECLIENT) && (mp_followed < 0 || ent->r.singleClient != mp_followed)) {
            continue;
        }
        if ((flags & SVF_NOTSINGLECLIENT) && mp_followed >= 0 && ent->r.singleClient == mp_followed) {
            continue;
        }
        if ((flags & SVF_CLIENTMASK) &&
            (mp_followed < 0 || mp_followed >= 32 || !((unsigned)ent->r.singleClient & (1u << mp_followed)))) {
            continue;
        }
        if (e == mp_followed) {
            continue; // a follow spectator never gets the followed player's own entity
        }

        mp_cand_t* c = &mp_cand[count++];
        mp_conv_entity(&c->es, &ent->s, e);
        if (ent->s.eType == ET_PLAYER && e < MAX_CLIENTS && sv_demoMultiPovChannel &&
            sv_demoMultiPovChannel->integer && mp_in_game(e)) {
            mp_pack_channel(&c->es, mp_ps(e), svs->time);
        }
        int type = ent->s.eType;
        if (type == ET_PLAYER || type == ET_MISSILE || type >= ET_EVENTS) {
            c->drop_class = 0;
        } else if (type == ET_ITEM) {
            c->drop_class = 1;
        } else {
            c->drop_class = 2;
        }
        float d[3];
        for (int k = 0; k < 3; k++) {
            d[k] = ent->r.currentOrigin[k] - eye[k];
        }
        c->dist2   = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        c->dropped = 0;
    }
    return count;
}

// Keeps the snapshot within MP_MAX_SNAPSHOT_ENTITIES: items farthest from the camera go first,
// then any other non-player entity. Players, missiles and events always stay. reserved is room
// kept for entities that are not candidates.
static void mp_apply_cap(int real, int reserved) {
    int over = real + reserved - MP_MAX_SNAPSHOT_ENTITIES;
    if (over <= 0) {
        return;
    }
    int want = over;
    for (int cls = 1; cls <= 2 && over > 0; cls++) {
        while (over > 0) {
            int best = -1;
            for (int i = 0; i < real; i++) {
                if (!mp_cand[i].dropped && mp_cand[i].drop_class == cls &&
                    (best < 0 || mp_cand[i].dist2 > mp_cand[best].dist2)) {
                    best = i;
                }
            }
            if (best < 0) {
                break;
            }
            mp_cand[best].dropped = 1;
            over--;
        }
    }
    // Nothing droppable is left. The server's own cap stops adding, so stop at the limit too.
    for (int i = real - 1; i >= 0 && over > 0; i--) {
        if (!mp_cand[i].dropped) {
            mp_cand[i].dropped = 1;
            over--;
        }
    }
    if (!mp_logged_cap) {
        mp_logged_cap = 1;
        DebugPrint("demo: multi-POV frame had %d entities, %d over the client's %d; dropped %d\n",
                   real + reserved, want, MP_MAX_SNAPSHOT_ENTITIES, want);
    }
}

static void mp_take_entities(int real) {
    mp_cur_count = 0;
    for (int i = 0; i < real; i++) {
        if (!mp_cand[i].dropped) {
            mp_cur_ents[mp_cur_count++] = mp_cand[i].es;
        }
    }
}

/*
 * Writing.
 */

static int mp_finish(demo_msg_t* m) {
    if (m->overflowed || m->cursize <= 0 || m->cursize > MAX_MSGLEN) {
        return 0;
    }
    return m->cursize;
}

// The gamestate, as SV_SendClientGameState writes it, from the server's own tables.
static int mp_write_gamestate(int recorder) {
    static const demo_entityState_t null_state;
    demo_msg_t m;
    DemoMsg_Init(&m, mp_msg_buf, (int)sizeof(mp_msg_buf));

    DemoMsg_WriteLong(&m, mp_cmd_seq);
    DemoMsg_WriteByte(&m, svc_gamestate);
    DemoMsg_WriteLong(&m, mp_cmd_seq);

    for (int i = 0; i < MAX_CONFIGSTRINGS; i++) {
        const char* cs = (i == CS_PLAYERS + recorder) ? mp_player_row : sv->configstrings[i];
        if (!cs || !cs[0]) {
            continue;
        }
        static char serverinfo[BIG_INFO_STRING];
        if (i == CS_SERVERINFO) {
            mp_fix_serverinfo(serverinfo, sizeof(serverinfo), cs);
            cs = serverinfo;
        }
        DemoMsg_WriteByte(&m, svc_configstring);
        DemoMsg_WriteShort(&m, i);
        DemoMsg_WriteBigString(&m, cs);
    }

    // SV_SendClientGameState sends a baseline only when its number is set, so never entity 0's.
    // The reader deltas everything else against zero.
    for (int n = 0; n < MAX_GENTITIES; n++) {
        const entityState_t* base = &sv->svEntities[n].baseline;
        if (!base->number) {
            memset(&mp_baselines[n], 0, sizeof(mp_baselines[n]));
            continue;
        }
        mp_conv_entity(&mp_baselines[n], base, n);
        DemoMsg_WriteByte(&m, svc_baseline);
        DemoMsg_WriteDeltaEntity(&m, &null_state, &mp_baselines[n], 1);
    }

    DemoMsg_WriteByte(&m, svc_EOF);
    DemoMsg_WriteLong(&m, recorder);
    DemoMsg_WriteLong(&m, sv->checksumFeed);
    DemoMsg_WriteByte(&m, svc_EOF);
    return mp_finish(&m);
}

// SV_EmitPacketEntities over the recording's own arrays.
static void mp_write_packet_entities(demo_msg_t* m, int full) {
    const demo_entityState_t* old = full ? NULL : mp_prev_ents;
    const int old_count           = full ? 0 : mp_prev_count;
    int oi = 0, ni = 0;

    while (ni < mp_cur_count || oi < old_count) {
        int newnum = ni < mp_cur_count ? mp_cur_ents[ni].number : 9999;
        int oldnum = oi < old_count ? old[oi].number : 9999;
        if (newnum == oldnum) {
            DemoMsg_WriteDeltaEntity(m, &old[oi], &mp_cur_ents[ni], 0);
            oi++;
            ni++;
        } else if (newnum < oldnum) {
            DemoMsg_WriteDeltaEntity(m, &mp_baselines[newnum], &mp_cur_ents[ni], 1);
            ni++;
        } else {
            DemoMsg_WriteDeltaEntity(m, &old[oi], NULL, 1);
            oi++;
        }
    }
    DemoMsg_WriteBits(m, MAX_GENTITIES - 1, GENTITYNUM_BITS);
}

// One frame. Takes up to the per-message bound of queued commands; *taken says how many.
static int mp_write_frame(const demo_playerState_t* ps, int full, int server_time, unsigned* taken) {
    // A full snapshot writes clientNum even when it is 0, so a reader that starts its playerState
    // from the gamestate's clientNum (the recording's slot) still sees a follow of client 0.
    static demo_playerState_t keyframe_base;
    keyframe_base.clientNum = -1;

    unsigned n = 0, bytes = 0;
    while (mp_cmd_tail + n != mp_cmd_head && n < MP_CMDS_PER_MSG) {
        size_t len = strlen(mp_cmd_text[(mp_cmd_tail + n) % MP_CMD_RING]);
        if (n > 0 && bytes + len > MP_CMD_BYTES_PER_MSG) {
            break;
        }
        bytes += (unsigned)len;
        n++;
    }
    *taken = n;

    demo_msg_t m;
    DemoMsg_Init(&m, mp_msg_buf, (int)sizeof(mp_msg_buf));
    DemoMsg_WriteLong(&m, mp_cmd_seq + (int32_t)n);
    for (unsigned i = 0; i < n; i++) {
        DemoMsg_WriteByte(&m, svc_serverCommand);
        DemoMsg_WriteLong(&m, mp_cmd_seq + 1 + (int32_t)i);
        DemoMsg_WriteString(&m, mp_cmd_text[(mp_cmd_tail + i) % MP_CMD_RING]);
    }

    DemoMsg_WriteByte(&m, svc_snapshot);
    DemoMsg_WriteLong(&m, server_time);
    DemoMsg_WriteByte(&m, full ? 0 : 1);
    DemoMsg_WriteByte(&m, svs->snapFlagServerBit);
    // Every area visible. The engine sends its areabits inverted, so zero bits are open areas.
    DemoMsg_WriteByte(&m, mp_areabytes);
    for (int i = 0; i < mp_areabytes; i++) {
        DemoMsg_WriteByte(&m, 0);
    }
    DemoMsg_WriteDeltaPlayerstate(&m, full ? &keyframe_base : &mp_prev_ps, ps);
    mp_write_packet_entities(&m, full);
    DemoMsg_WriteByte(&m, svc_EOF);
    return mp_finish(&m);
}

/*
 * Public.
 */

int32_t MultiPov_NextSeq(void) {
    return mp_seq;
}

static void mp_queue_command(const char* text) {
    size_t len = strlen(text);
    if (len > MP_CMD_MAX_LEN) {
        return; // the engine drops it as well
    }
    if (mp_cmd_head - mp_cmd_tail >= MP_CMD_RING) {
        if (!mp_logged_cmds) {
            mp_logged_cmds = 1;
            DebugPrint("demo: more than %d server commands in one frame; the multi-POV recording "
                       "leaves the rest out\n",
                       MP_CMD_RING);
        }
        return;
    }
    memcpy(mp_cmd_text[mp_cmd_head % MP_CMD_RING], text, len + 1);
    mp_cmd_head++;
}

// A new serverinfo, as SV_SetConfigstring sends one: a cs, or bcs0, bcs1... bcs2 past 1000 bytes.
static void mp_queue_serverinfo(const char* value) {
    static char fixed[BIG_INFO_STRING];
    char cmd[MP_CMD_MAX_LEN + 1];
    mp_fix_serverinfo(fixed, sizeof(fixed), value);
    size_t len = strlen(fixed);
    if (len < 1000) {
        if (snprintf(cmd, sizeof(cmd), "cs %d \"%s\"\n", CS_SERVERINFO, fixed) < (int)sizeof(cmd)) {
            mp_queue_command(cmd);
        }
        return;
    }
    for (size_t sent = 0; sent < len;) {
        size_t chunk     = len - sent > 999 ? 999 : len - sent;
        const char* word = sent == 0 ? "bcs0" : (sent + chunk == len ? "bcs2" : "bcs1");
        if (snprintf(cmd, sizeof(cmd), "%s %d \"%.*s\"\n", word, CS_SERVERINFO, (int)chunk, fixed + sent) <
            (int)sizeof(cmd)) {
            mp_queue_command(cmd);
        }
        sent += chunk;
    }
}

// The quoted text of a "cs 0 ..." or "bcsN 0 ..." command, without its quotes, into out.
static int mp_quoted(char* out, size_t n, const char* text) {
    const char* open  = strchr(text, '"');
    const char* close = strrchr(text, '"');
    if (!open || close <= open || (size_t)(close - open - 1) >= n) {
        return 0;
    }
    memcpy(out, open + 1, (size_t)(close - open - 1));
    out[close - open - 1] = '\0';
    return 1;
}

void MultiPov_ServerCommand(int slot, const char* text) {
    if (!mp_recording || !text) {
        return;
    }
    if (slot >= 0 && slot != mp_cmd_source) {
        return;
    }
    // The serverinfo goes in with sv_maxclients raised; see mp_fix_serverinfo.
    static char part[MAX_STRING_CHARS];
    if (!strncmp(text, "cs 0 ", 5) && mp_quoted(mp_bcs, sizeof(mp_bcs), text)) {
        mp_bcs_open = 0;
        mp_queue_serverinfo(mp_bcs);
        return;
    }
    if ((!strncmp(text, "bcs0 0 ", 7) || !strncmp(text, "bcs1 0 ", 7) || !strncmp(text, "bcs2 0 ", 7)) &&
        mp_quoted(part, sizeof(part), text)) {
        if (text[3] == '0') {
            mp_bcs_len  = 0;
            mp_bcs_open = 1;
        }
        if (!mp_bcs_open) {
            return; // the start of it went out before the recording did
        }
        size_t plen = strlen(part);
        if (mp_bcs_len + plen >= sizeof(mp_bcs)) {
            mp_bcs_open = 0;
            return;
        }
        memcpy(mp_bcs + mp_bcs_len, part, plen + 1);
        mp_bcs_len += plen;
        if (text[3] == '2') {
            mp_bcs_open = 0;
            mp_queue_serverinfo(mp_bcs);
        }
        return;
    }
    mp_queue_command(text);
}

#ifndef NOPY
// The duel bar and the scoreboard come from the scores command, which a client gets only when it
// asks, and the recording never asks. So every MP_SCORES_EVERY_MS, and whenever it follows someone
// new, it has the game build the followed player's scoreboard for it alone. At intermission the
// game sends everyone one, and the command tap records that.
#define MP_SCORES_EVERY_MS 2000
static int mp_scores_for = -1; // the followed player the last scoreboard was built for
static int mp_scores_time;     // svs->time of that build

static void mp_take_scores(const char* cmd) {
    mp_queue_command(cmd);
}

static void mp_ask_scores(void) {
    if (mp_followed < 0) {
        return;
    }
    if (mp_scores_for == mp_followed && svs->time - mp_scores_time < MP_SCORES_EVERY_MS &&
        svs->time >= mp_scores_time) {
        return;
    }
    if (Scoreboard_BuildFor(&g_entities[mp_followed], mp_take_scores)) {
        mp_scores_for  = mp_followed;
        mp_scores_time = svs->time;
    }
}
#endif

static void mp_stop(void) {
    mp_recording  = 0;
    mp_prev_valid = 0;
    mp_cmd_tail   = mp_cmd_head;
}

static void mp_frame(void) {
    if (!svs || !svs->clients || !sv || !g_entities || !level || !level->clients || !sv_maxclients) {
        return;
    }
    if (atomic_load_explicit(&vm_rehooking, memory_order_acquire) || sv_spawning || sv->state != SS_GAME) {
        return;
    }
    if (!sv->gentities || !sv->gameClients || sv->gentitySize <= 0 || sv->gameClientSize <= 0) {
        return;
    }

    int disk_wanted   = Demo_MultiPovWanted();
    int stream_wanted = Stream_MultiPovWanted();
    if (!disk_wanted && !stream_wanted) {
        mp_stop();
        return;
    }

    // A new serverId is a map change or a map_restart. A map change has closed the segment and
    // the POV already (Demo_CloseAll, Stream_CloseAll), so the next gamestate follows from that. A map_restart sends a
    // client no gamestate, and this doesn't either.
    if (!mp_serverid_valid || sv->serverId != mp_serverid) {
        mp_serverid       = sv->serverId;
        mp_serverid_valid = 1;
        mp_have_time      = 0;
        mp_anchor_looked  = 0;
        mp_reset_logs();
    }

    // One frame per server time, so a catch-up run of G_RunFrame doesn't repeat a frame.
    if (mp_have_time && svs->time == mp_last_time) {
        return;
    }
    mp_last_time = svs->time;
    mp_have_time = 1;

    const int recorder = sv_maxclients->integer;
    mp_update_followed();
    mp_update_cmd_source();
    mp_update_areabytes();
    if (!mp_areabytes) {
        mp_areabytes = 1; // no client has had a snapshot yet; replaced once one has
    }

#ifdef NOPY
    {
        static int logged;
        if (!logged) {
            logged = 1;
            DebugPrint("demo: a nopy build's multi-POV recording carries no server commands\n");
        }
    }
#endif

    int disk_open   = Demo_IsRecording(MP_SLOT);
    int stream_open = Stream_IsStreaming(MP_SLOT);
    int need_disk   = disk_wanted && !disk_open;
    int need_stream = stream_wanted && !stream_open;
    if (need_disk || need_stream) {
        int len = mp_write_gamestate(recorder);
        if (len <= 0) {
            if (!mp_logged_size) {
                mp_logged_size = 1;
                DebugPrint("demo: the multi-POV gamestate doesn't fit %d bytes; not recording\n", MAX_MSGLEN);
            }
        } else {
            int32_t seq = mp_seq++;
            if (need_disk && Demo_MultiPovWant(1)) {
                Demo_MultiPovBlock(seq, mp_msg_buf, (uint32_t)len);
            }
            if (need_stream && Stream_MultiPovWant(1, seq, mp_cmd_seq)) {
                Stream_MultiPovBlock(seq, 1, 0, mp_msg_buf, (uint32_t)len);
            }
            // The configstrings are in the gamestate, so what was queued before it is dropped,
            // unless the other sink carries on without this gamestate and still needs it. That
            // sink gets a full snapshot next as well; a repeated command is harmless.
            if (!(disk_open && !need_disk) && !(stream_open && !need_stream)) {
                mp_cmd_tail = mp_cmd_head;
            }
            mp_prev_valid = 0;
            mp_reset_logs();
        }
        disk_open   = Demo_IsRecording(MP_SLOT);
        stream_open = Stream_IsStreaming(MP_SLOT);
    }
    if (!disk_open && !stream_open) {
        mp_stop();
        return;
    }
    mp_recording = 1;
#ifndef NOPY
    mp_ask_scores();
#endif

    demo_playerState_t ps;
    mp_build_ps(&ps, recorder, svs->time);

    int real = mp_collect_entities(ps.origin);
    mp_apply_cap(real, 0);
    mp_take_entities(real);

    int full       = !mp_prev_valid || (stream_open && Stream_MultiPovWantsFull());
    unsigned taken = 0;
    int len        = mp_write_frame(&ps, full, svs->time, &taken);
    int32_t seq    = mp_seq++;

    mp_cmd_tail += taken; // written or lost with the frame; never resent with a later one
    if (len <= 0) {
        if (!mp_logged_size) {
            mp_logged_size = 1;
            DebugPrint("demo: a multi-POV frame doesn't fit %d bytes; skipped, the next one is full\n", MAX_MSGLEN);
        }
        mp_prev_valid = 0;
        return;
    }
    mp_cmd_seq += (int32_t)taken;

    // A sink that doesn't take the frame has either closed (and reopens at a gamestate) or noted
    // the drop (the stream then asks for a full snapshot), so the next delta is never against a
    // frame it lacks.
    if (disk_open && Demo_MultiPovWant(0)) {
        Demo_MultiPovBlock(seq, mp_msg_buf, (uint32_t)len);
    }
    if (stream_open && Stream_MultiPovWant(0, seq, mp_cmd_seq)) {
        Stream_MultiPovBlock(seq, 0, full, mp_msg_buf, (uint32_t)len);
    }

    mp_prev_ps    = ps;
    mp_prev_count = mp_cur_count;
    memcpy(mp_prev_ents, mp_cur_ents, (size_t)mp_cur_count * sizeof(mp_cur_ents[0]));
    mp_prev_valid = 1;
}

void MultiPov_Init(void) {
    if (!Cvar_Get) {
        return;
    }
    sv_demoMultiPovChannel = Cvar_Get("sv_demoMultiPovChannel", "0", CVAR_ARCHIVE);
}

void MultiPov_Frame(void) {
    PROF_BEGIN(t_frame);
    mp_frame();
    PROF_END(PROF_MULTIPOV, t_frame);
}
