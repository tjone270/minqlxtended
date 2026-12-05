/*
Copyright (C) 1997-2001 id Software, Inc.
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

#ifndef SHARED_H
#define SHARED_H

#include <stddef.h> // offsetof, for the layout assertions
#include <stdint.h>

/*
 * What the engine, qagame and cgame all share: Q3's q_shared.h and bg_public.h, as Quake Live
 * build 1069 has them. [QL] marks a difference from Q3. The _Static_asserts hold sizes and
 * offsets read out of the build 1069 binaries.
 */

#define MAX_CLIENTS 64
#define MAX_PS_EVENTS 2
#define MAX_MAP_AREA_BYTES 32 // bit vector of area visibility
#define MAX_INFO_STRING 1024
#define BIG_INFO_STRING 8192  // the longest configstring a gamestate can carry
#define MAX_STRING_CHARS 1024 // the longest string MSG_ReadString returns, NUL included
#define MAX_NAME_LENGTH 40    // [QL] max length of a client name (Q3 used 32)
#define MAX_QPATH 64          // max length of a quake game pathname
#define MAX_MODELS 256        // these are sent over the net as 8 bits
#define MAX_SOUNDS 256
#define MAX_LOCATIONS 64
#define MAX_CONFIGSTRINGS 1024
#define GENTITYNUM_BITS 10 // don't need to send any more
#define MAX_GENTITIES (1 << GENTITYNUM_BITS)
#define ENTITYNUM_NONE (MAX_GENTITIES - 1)
#define ENTITYNUM_WORLD (MAX_GENTITIES - 2)
#define ENTITYNUM_MAX_NORMAL (MAX_GENTITIES - 2)

// What a trace stops at. fire_missile gives every missile MASK_SHOT as its clipmask.
#define CONTENTS_SOLID 0x00000001
#define CONTENTS_PLAYERCLIP 0x00010000
#define CONTENTS_BODY 0x02000000
#define CONTENTS_CORPSE 0x04000000
#define MASK_SOLID (CONTENTS_SOLID)
#define MASK_PLAYERSOLID (CONTENTS_SOLID | CONTENTS_PLAYERCLIP | CONTENTS_BODY)
#define MASK_SHOT (CONTENTS_SOLID | CONTENTS_BODY | CONTENTS_CORPSE)
#define MAX_ITEM_MODELS 4

// configstrings
#define CS_SERVERINFO 0 // an info string with all the serverinfo cvars
#define CS_SYSTEMINFO 1 // an info string for server system to client system configuration
#define CS_MUSIC 2
#define CS_MESSAGE 3 // from the map worldspawn's message field
#define CS_MOTD 4    // g_motd string for server message of the day (not used in QL)
#define CS_WARMUP 5  // "\time\N": -1 with no match, the start time in the countdown, 0 once live
#define CS_SCORES1 6 // 1st place score
#define CS_SCORES2 7 // 2nd place score
#define CS_VOTE_TIME 8
#define CS_VOTE_STRING 9
#define CS_VOTE_YES 10
#define CS_VOTE_NO 11
#define CS_GAME_VERSION 12
#define CS_LEVEL_START_TIME 13 // so the timer only shows the current level
#define CS_INTERMISSION 14     // when 1, fraglimit/timelimit has been hit and intermission will start in a second or two
#define CS_ITEMS 15            // string of 0's and 1's that tell the client which items are present/to load.
#define CS_BOTINFO 16          // internal debugging stuff (infostring to render bot_hud values on client screen)
#define CS_MODELS 17
#define CS_SOUNDS (CS_MODELS + MAX_MODELS)             // 273
#define CS_PLAYERS (CS_SOUNDS + MAX_SOUNDS)            // 529
#define CS_LOCATIONS (CS_PLAYERS + MAX_CLIENTS)        // 593
#define CS_LAST_GENERIC (CS_LOCATIONS + MAX_LOCATIONS) // 657
#define CS_FLAGSTATUS 658
#define CS_SCORES1PLAYER 659 // 1st place player's name
#define CS_SCORES2PLAYER 660 // 2nd place player's name
#define CS_ROUND_WARMUP 661
#define CS_ROUND_START_TIME 662
#define CS_TEAMCOUNT_RED 663
#define CS_TEAMCOUNT_BLUE 664
#define CS_SHADERSTATE 665
#define CS_NEXTMAP 666
#define CS_PRACTICE 667
#define CS_FREECAM 668
#define CS_PAUSE_START_TIME 669 // if this is non-zero, the game is paused
#define CS_PAUSE_END_TIME 670   // 0 = pause, !0 = timeout
#define CS_TIMEOUTS_RED 671     // TOs REMAINING
#define CS_TIMEOUTS_BLUE 672
#define CS_MODEL_OVERRIDE 673
#define CS_PLAYER_CYLINDERS 674
#define CS_DEBUGFLAGS 675
#define CS_ENABLEBREATH 676
#define CS_DMGTHROUGHDEPTH 677
#define CS_AUTHOR 678 // from the map worldspawn's author field
#define CS_AUTHOR2 679
#define CS_ADVERT_DELAY 680
#define CS_PMOVEINFO 681
#define CS_ARMORINFO 682
#define CS_WEAPONINFO 683
#define CS_PLAYERINFO 684
#define CS_SCORE1STPLAYER 685     // Score of the duel player on the left
#define CS_SCORE2NDPLAYER 686     // Score of the duel player on the right
#define CS_CLIENTNUM1STPLAYER 687 // ClientNum of the duel player on the left
#define CS_CLIENTNUM2NDPLAYER 688 // ClientNum of the duel player on the right
#define CS_NAME1STPLAYER 689      // Name of the duel player on the left
#define CS_NAME2NDPLAYER 690      // Name of the duel player on the right
#define CS_ATMOSEFFECT 691        // the "atmosphere" weather value
#define CS_MOST_DAMAGEDEALT_PLYR 692
#define CS_MOST_ACCURATE_PLYR 693
#define CS_REDTEAMBASE 694
#define CS_BLUETEAMBASE 695
#define CS_BEST_ITEMCONTROL_PLYR 696
#define CS_MOST_VALUABLE_OFFENSIVE_PLYR 697
#define CS_MOST_VALUABLE_DEFENSIVE_PLYR 698
#define CS_MOST_VALUABLE_PLYR 699
#define CS_GENERIC_COUNT_RED 700
#define CS_GENERIC_COUNT_BLUE 701
#define CS_AD_SCORES 702    // nothing in build 1069 writes it
#define CS_ROUND_WINNER 703 // Red Rover's round winners, as space-separated client numbers
// The [G_InitGame] entries are the ones qagamex64.so build 1069 writes directly.
#define CS_CUSTOM_SETTINGS 704 // [G_InitGame] 0x2c0, g_customSettings
#define CS_ROTATIONMAPS 705
#define CS_ROTATIONVOTES 706
#define CS_DISABLE_VOTE_UI 707
#define CS_ALLREADY_TIME 708
#define CS_INFECTED_SURVIVOR_MINSPEED 709 // [G_InitGame] 0x2c5, g_rrInfectedSurvivorMinSpeed
#define CS_RACE_POINTS 710
#define CS_DISABLE_LOADOUT 711 // [G_InitGame] 0x2c7, g_disableLoadout
// G_InitGame fills 712 from trap_SV_GetRandomGUID. qzeroded's idSteamServer_UpdateConfigStrings
// writes 714 and 715.
#define CS_MATCH_GUID 712         // also sent in the ZMQ stats; the demo/match join key
#define CS_STARTING_WEAPONS 713   // [G_InitGame] 0x2c9, g_startingWeapons; on the client ESC menu
#define CS_STEAM_ID 714           // the server's own SteamID64. It ROTATES, so it identifies nothing
#define CS_STEAM_WORKSHOP_IDS 715 // space separated list of workshop IDs for the client to load
#define CS_MAX 716
#define RESERVED_CONFIGSTRINGS 2 // game can't modify below this, only the system can

// bit field limits
#define MAX_STATS 16
#define MAX_PERSISTANT 16
#define MAX_POWERUPS 16
#define MAX_WEAPONS 16

// Button flags
#define BUTTON_ATTACK 1
#define BUTTON_TALK 2         // displays talk balloon and disables actions
#define BUTTON_USE_HOLDABLE 4 // Mino: +button2
#define BUTTON_GESTURE 8      // Mino: +button3
#define BUTTON_WALKING 16
// Gesture buttons. Pmove plays a torso animation for each, and bots press them too.
#define BUTTON_UNUSED1 32
#define BUTTON_UNUSED2 64
#define BUTTON_UNUSED3 128
#define BUTTON_UNUSED4 256
#define BUTTON_UNUSED5 512
#define BUTTON_UNUSED6 1024
#define BUTTON_UPMOVE 2048     // Mino: Not in Q3. I'm guessing it's for cg_autohop.
#define BUTTON_ANY 4096        // any key whatsoever
#define BUTTON_IS_ACTIVE 65536 // Mino: No idea what it is, but it goes off after a while of being
                               //   AFK, then goes on after being active for a while.

// eflags
#define EF_DEAD 0x00000001            // don't draw a foe marker over players with EF_DEAD
#define EF_TICKING 0x00000002         // used to make players play the prox mine ticking sound
#define EF_TELEPORT_BIT 0x00000004    // toggled every time the origin abruptly changes
#define EF_AWARD_EXCELLENT 0x00000008 // draw an excellent sprite
#define EF_PLAYER_EVENT 0x00000010
#define EF_BOUNCE 0x00000010         // for missiles
#define EF_BOUNCE_HALF 0x00000020    // for missiles
#define EF_AWARD_GAUNTLET 0x00000040 // draw a gauntlet sprite
#define EF_NODRAW 0x00000080         // may have an event, but no model (unspawned items)
#define EF_FIRING 0x00000100         // for lightning gun
#define EF_KAMIKAZE 0x00000200
#define EF_MOVER_STOP 0x00000400       // will push otherwise
#define EF_AWARD_CAP 0x00000800        // draw the capture sprite
#define EF_TALK 0x00001000             // draw a talk balloon
#define EF_CONNECTION 0x00002000       // draw a connection trouble sprite
#define EF_VOTED 0x00004000            // [QL] qagame sets it on spectators
#define EF_AWARD_IMPRESSIVE 0x00008000 // draw an impressive sprite
#define EF_AWARD_DEFEND 0x00010000     // draw a defend sprite
#define EF_AWARD_ASSIST 0x00020000     // draw a assist sprite
#define EF_AWARD_DENIED 0x00040000     // denied
#define EF_TEAMVOTED 0x00080000        // already cast a team vote

// pmove->pm_flags, from qagamex64.so build 1069. The last five have no reader or writer there.
#define PMF_DUCKED 0x0001
#define PMF_JUMP_HELD 0x0002
#define PMF_FROZEN 0x0004 // [QL] can't fire, set in warmup and round countdowns
#define PMF_BACKWARDS_JUMP 0x0008
#define PMF_BACKWARDS_RUN 0x0010
#define PMF_TIME_LAND 0x0020
#define PMF_TIME_KNOCKBACK 0x0040
#define PMF_TIME_WATERJUMP 0x0080
#define PMF_PAUSED 0x0100 // [QL] game is paused
#define PMF_RESPAWNED 0x0200
#define PMF_USE_ITEM_HELD 0x0400 // [QL] BUTTON_USE_HOLDABLE is down
#define PMF_GRAPPLE_PULL 0x0800
#define PMF_FOLLOW 0x1000
#define PMF_HOOKED 0x2000 // [QL] caught by an enemy's grapple
#define PMF_INVULEXPAND 0x4000
#define PMF_HOOK_RELEASED 0x8000          // [QL] set as a grapple lets go; Pmove skips one shot
#define PMF_AIR_CONTROL 0x10000           // [QL] air control enabled
#define PMF_DOUBLE_JUMP 0x20000           // [QL] double jump enabled
#define PMF_NO_AUTOHOP 0x40000            // [QL] auto-hop disabled for this client
#define PMF_ZOMBIE 0x80000                // [QL] Red Rover zombie state
#define PMF_CROUCH_SLIDE 0x100000         // [QL] set when pmove_CrouchSlide is on
#define PMF_CROUCH_SLIDE_ENABLED 0x200000 // [QL] crouch slide feature enabled
#define PMF_CIRCLE_STRAFE 0x400000        // [QL] circle strafe detection
#define PMF_AUTOHOP_BLOCK 0x800000        // [QL] auto-hop blocked temporarily
#define PMF_USE_ITEM 0x1000000            // [QL] use item
#define PMF_LOADOUT_LOCKED 0x2000000      // [QL] loadout locked during round
#define PMF_ALL_TIMES (PMF_TIME_WATERJUMP | PMF_TIME_LAND | PMF_TIME_KNOCKBACK)

// angle helpers
#define ANGLE2SHORT(x) ((int)((x) * 65536 / 360) & 65535)
#define SHORT2ANGLE(x) ((x) * (360.0 / 65536))

// Item numbers
#define MODELINDEX_ARMORSHARD 1
#define MODELINDEX_ARMORYELLOW 2
#define MODELINDEX_ARMORRED 3
#define MODELINDEX_ARMORGREEN 4
#define MODELINDEX_HEALTH5 5
#define MODELINDEX_HEALTH25 6
#define MODELINDEX_HEALTH50 7
#define MODELINDEX_HEALTHMEGA 8
#define MODELINDEX_GAUNTLET 9
#define MODELINDEX_SHOTGUN 10
#define MODELINDEX_MACHINEGUN 11
#define MODELINDEX_GRENADELAUNCHER 12
#define MODELINDEX_ROCKETLAUNCHER 13
#define MODELINDEX_LIGHTNING 14
#define MODELINDEX_RAILGUN 15
#define MODELINDEX_PLASMAGUN 16
#define MODELINDEX_BFG10K 17
#define MODELINDEX_GRAPPLINGHOOK 18
#define MODELINDEX_SHELLS 19
#define MODELINDEX_BULLETS 20
#define MODELINDEX_GRENADES 21
#define MODELINDEX_CELLS 22
#define MODELINDEX_LIGHTNINGAMMO 23
#define MODELINDEX_ROCKETS 24
#define MODELINDEX_SLUGS 25
#define MODELINDEX_BFGAMMO 26
#define MODELINDEX_TELEPORTER 27
#define MODELINDEX_MEDKIT 28
#define MODELINDEX_QUADDAMAGE 29
#define MODELINDEX_BATTLESUIT 30
#define MODELINDEX_HASTE 31
#define MODELINDEX_INVISIBILITY 32
#define MODELINDEX_REGENERATION 33
#define MODELINDEX_FLIGHT 34
#define MODELINDEX_REDFLAG 35
#define MODELINDEX_BLUEFLAG 36
#define MODELINDEX_KAMIKAZE 37
#define MODELINDEX_PORTAL 38
#define MODELINDEX_INVULNERABILITY 39
#define MODELINDEX_NAILS 40
#define MODELINDEX_MINES 41
#define MODELINDEX_BELT 42
#define MODELINDEX_SCOUT 43
#define MODELINDEX_GUARD 44
#define MODELINDEX_DAMAGE 45
#define MODELINDEX_ARMORREGEN 46
#define MODELINDEX_NEUTRALFLAG 47
#define MODELINDEX_REDSKULL 48
#define MODELINDEX_BLUESKULL 49
#define MODELINDEX_NAILGUN 50
#define MODELINDEX_PROXLAUNCHER 51
#define MODELINDEX_CHAINGUN 52
#define MODELINDEX_SPAWNARMOR 53
#define MODELINDEX_HEAVYMACHINEGUN 54
#define MODELINDEX_HEAVYBULLETS 55
#define MODELINDEX_AMMOPACK 56
#define MODELINDEX_KEYSILVER 57
#define MODELINDEX_KEYGOLD 58
#define MODELINDEX_KEYMASTER 59 // the master key doesn't have a model in-game but functionally
                                // works as if the holder has both silver and gold keys

typedef enum {
    qfalse,
    qtrue
} qboolean;
typedef unsigned char byte;

typedef float vec_t;
typedef vec_t vec2_t[2];
typedef vec_t vec3_t[3];
typedef vec_t vec4_t[4];
typedef vec_t vec5_t[5];

typedef int fileHandle_t;

typedef enum {
    STAT_HEALTH,
    STAT_HOLDABLE_ITEM,
    STAT_RUNE,
    STAT_WEAPONS,
    STAT_ARMOR,
    STAT_BSKILL,
    STAT_CLIENTS_READY,
    STAT_MAX_HEALTH,
    STAT_SPINUP,
    STAT_FLIGHT_THRUST,
    STAT_MAX_FLIGHT_FUEL,
    STAT_CUR_FLIGHT_FUEL,
    STAT_FLIGHT_REFUEL,
    STAT_QUADKILLS,
    STAT_ARMORTYPE,
    STAT_KEY,
    STAT_OTHER_HEALTH,
    STAT_OTHER_ARMOR,
} statIndex_t;

enum {
    PERS_ROUND_SCORE      = 0x0,
    PERS_COMBOKILL_COUNT  = 0x1,
    PERS_RAMPAGE_COUNT    = 0x2,
    PERS_MIDAIR_COUNT     = 0x3,
    PERS_REVENGE_COUNT    = 0x4,
    PERS_PERFORATED_COUNT = 0x5,
    PERS_HEADSHOT_COUNT   = 0x6,
    PERS_ACCURACY_COUNT   = 0x7,
    PERS_QUADGOD_COUNT    = 0x8,
    PERS_FIRSTFRAG_COUNT  = 0x9,
    PERS_PERFECT_COUNT    = 0xA,
};

// What STAT_AddCTFFlagStat is handed. QL put the dropped state ahead of the one-flag ones.
typedef enum {
    FLAG_ATBASE = 0,
    FLAG_TAKEN,
    FLAG_DROPPED,
    FLAG_TAKEN_RED,
    FLAG_TAKEN_BLUE,
} flagStatus_t;

typedef enum {
    PM_NORMAL       = 0x0,
    PM_NOCLIP       = 0x1,
    PM_SPECTATOR    = 0x2,
    PM_DEAD         = 0x3,
    PM_FREEZE       = 0x4,
    PM_INTERMISSION = 0x5,
    PM_TUTORIAL     = 0x6,
} pmtype_t;

typedef enum {
    EV_NONE                    = 0x0,
    EV_FOOTSTEP                = 0x1,
    EV_FOOTSTEP_METAL          = 0x2,
    EV_FOOTSPLASH              = 0x3,
    EV_FOOTWADE                = 0x4,
    EV_SWIM                    = 0x5,
    EV_FALL_SHORT              = 0x6,
    EV_FALL_MEDIUM             = 0x7,
    EV_FALL_FAR                = 0x8,
    EV_JUMP_PAD                = 0x9,
    EV_JUMP                    = 0xA,
    EV_WATER_TOUCH             = 0xB,
    EV_WATER_LEAVE             = 0xC,
    EV_WATER_UNDER             = 0xD,
    EV_WATER_CLEAR             = 0xE,
    EV_ITEM_PICKUP             = 0xF,
    EV_GLOBAL_ITEM_PICKUP      = 0x10,
    EV_NOAMMO                  = 0x11,
    EV_CHANGE_WEAPON           = 0x12,
    EV_DROP_WEAPON             = 0x13,
    EV_FIRE_WEAPON             = 0x14,
    EV_USE_ITEM0               = 0x15,
    EV_USE_ITEM1               = 0x16,
    EV_USE_ITEM2               = 0x17,
    EV_USE_ITEM3               = 0x18,
    EV_USE_ITEM4               = 0x19,
    EV_USE_ITEM5               = 0x1A,
    EV_USE_ITEM6               = 0x1B,
    EV_USE_ITEM7               = 0x1C,
    EV_USE_ITEM8               = 0x1D,
    EV_USE_ITEM9               = 0x1E,
    EV_USE_ITEM10              = 0x1F,
    EV_USE_ITEM11              = 0x20,
    EV_USE_ITEM12              = 0x21,
    EV_USE_ITEM13              = 0x22,
    EV_USE_ITEM14              = 0x23,
    EV_USE_ITEM15              = 0x24,
    EV_ITEM_RESPAWN            = 0x25,
    EV_ITEM_POP                = 0x26,
    EV_PLAYER_TELEPORT_IN      = 0x27,
    EV_PLAYER_TELEPORT_OUT     = 0x28,
    EV_GRENADE_BOUNCE          = 0x29,
    EV_GENERAL_SOUND           = 0x2A,
    EV_GLOBAL_SOUND            = 0x2B,
    EV_GLOBAL_TEAM_SOUND       = 0x2C,
    EV_BULLET_HIT_FLESH        = 0x2D,
    EV_BULLET_HIT_WALL         = 0x2E,
    EV_MISSILE_HIT             = 0x2F,
    EV_MISSILE_MISS            = 0x30,
    EV_MISSILE_MISS_METAL      = 0x31,
    EV_RAILTRAIL               = 0x32,
    EV_SHOTGUN                 = 0x33,
    EV_BULLET                  = 0x34,
    EV_PAIN                    = 0x35,
    EV_DEATH1                  = 0x36,
    EV_DEATH2                  = 0x37,
    EV_DEATH3                  = 0x38,
    EV_DROWN                   = 0x39,
    EV_OBITUARY                = 0x3A,
    EV_POWERUP_QUAD            = 0x3B,
    EV_POWERUP_BATTLESUIT      = 0x3C,
    EV_POWERUP_REGEN           = 0x3D,
    EV_POWERUP_ARMORREGEN      = 0x3E,
    EV_GIB_PLAYER              = 0x3F,
    EV_SCOREPLUM               = 0x40,
    EV_PROXIMITY_MINE_STICK    = 0x41,
    EV_PROXIMITY_MINE_TRIGGER  = 0x42,
    EV_KAMIKAZE                = 0x43,
    EV_OBELISKEXPLODE          = 0x44,
    EV_OBELISKPAIN             = 0x45,
    EV_INVUL_IMPACT            = 0x46,
    EV_JUICED                  = 0x47,
    EV_LIGHTNINGBOLT           = 0x48,
    EV_DEBUG_LINE              = 0x49,
    EV_TAUNT                   = 0x4A,
    EV_TAUNT_YES               = 0x4B,
    EV_TAUNT_NO                = 0x4C,
    EV_TAUNT_FOLLOWME          = 0x4D,
    EV_TAUNT_GETFLAG           = 0x4E,
    EV_TAUNT_GUARDBASE         = 0x4F,
    EV_TAUNT_PATROL            = 0x50,
    EV_FOOTSTEP_SNOW           = 0x51,
    EV_FOOTSTEP_WOOD           = 0x52,
    EV_ITEM_PICKUP_SPEC        = 0x53,
    EV_OVERTIME                = 0x54,
    EV_GAMEOVER                = 0x55,
    EV_MISSILE_MISS_DMGTHROUGH = 0x56,
    EV_THAW_PLAYER             = 0x57,
    EV_THAW_TICK               = 0x58,
    EV_SHOTGUN_KILL            = 0x59,
    EV_POI                     = 0x5A,
    EV_DEBUG_HITBOX            = 0x5B,
    EV_LIGHTNING_DISCHARGE     = 0x5C,
    EV_RACE_START              = 0x5D,
    EV_RACE_CHECKPOINT         = 0x5E,
    EV_RACE_FINISH             = 0x5F,
    EV_DAMAGEPLUM              = 0x60,
    EV_AWARD                   = 0x61,
    EV_INFECTED                = 0x62,
    EV_NEW_HIGH_SCORE          = 0x63,
    EV_NUM_ETYPES              = 0x64,
} entity_event_t;

typedef enum {
    IT_BAD,
    IT_WEAPON,   // EFX: rotate + upscale + minlight
    IT_AMMO,     // EFX: rotate
    IT_ARMOR,    // EFX: rotate + minlight
    IT_HEALTH,   // EFX: static external sphere + rotating internal
    IT_POWERUP,  // instant on, timer based
                 // EFX: rotate + external ring that rotates
    IT_HOLDABLE, // single use, holdable item
                 // EFX: rotate + bob
    IT_PERSISTANT_POWERUP,
    IT_TEAM,
    IT_KEY
} itemType_t;

typedef enum {
    PW_NONE            = 0x0,
    PW_SPAWNARMOR      = 0x0,
    PW_REDFLAG         = 0x1,
    PW_BLUEFLAG        = 0x2,
    PW_NEUTRALFLAG     = 0x3,
    PW_QUAD            = 0x4,
    PW_BATTLESUIT      = 0x5,
    PW_HASTE           = 0x6,
    PW_INVIS           = 0x7,
    PW_REGEN           = 0x8,
    PW_FLIGHT          = 0x9,
    PW_INVULNERABILITY = 0xA,
    NOTPW_SCOUT        = 0xB,
    NOTPW_GUARD        = 0xC,
    NOTPW_DOUBLER      = 0xD,
    NOTPW_ARMORREGEN   = 0xE,
    PW_FREEZE          = 0xF,
    PW_NUM_POWERUPS    = 0x10,
} powerup_t;

typedef enum {
    H_NONE        = 0x0,
    H_MEGA        = 0x1,
    H_LARGE       = 0x2,
    H_MEDIUM      = 0x3,
    H_SMALL       = 0x4,
    H_NUM_HEALTHS = 0x5,
} healthPickup_t;

typedef enum {
    HI_NONE            = 0x0,
    HI_TELEPORTER      = 0x1,
    HI_MEDKIT          = 0x2,
    HI_KAMIKAZE        = 0x3,
    HI_PORTAL          = 0x4,
    HI_INVULNERABILITY = 0x5,
    HI_FLIGHT          = 0x6,
    HI_NUM_HOLDABLE    = 0x7,
} holdable_t;

typedef enum {
    WP_NONE             = 0x0,
    WP_GAUNTLET         = 0x1,
    WP_MACHINEGUN       = 0x2,
    WP_SHOTGUN          = 0x3,
    WP_GRENADE_LAUNCHER = 0x4,
    WP_ROCKET_LAUNCHER  = 0x5,
    WP_LIGHTNING        = 0x6,
    WP_RAILGUN          = 0x7,
    WP_PLASMAGUN        = 0x8,
    WP_BFG              = 0x9,
    WP_GRAPPLING_HOOK   = 0xA,
    WP_NAILGUN          = 0xB,
    WP_PROX_LAUNCHER    = 0xC,
    WP_CHAINGUN         = 0xD,
    WP_HMG              = 0xE,
    WP_HANDS            = 0xF,
    WP_NUM_WEAPONS      = 0x10,
} weapon_t;

typedef enum {
    WEAPON_READY    = 0x0,
    WEAPON_RAISING  = 0x1,
    WEAPON_DROPPING = 0x2,
    WEAPON_FIRING   = 0x3,
} weaponstate_t;

typedef enum {
    RUNE_NONE       = 0x0,
    RUNE_SCOUT      = 0x1,
    RUNE_GUARD      = 0x2,
    RUNE_DAMAGE     = 0x3,
    RUNE_ARMORREGEN = 0x4,
    RUNE_MAX        = 0x5,
} rune_t;

// A key's giTag, and its bit in stats[STAT_KEY], is 1 << key.
typedef enum {
    KEY_SILVER = 0x0,
    KEY_GOLD   = 0x1,
    KEY_MASTER = 0x2,
} keys_t;

typedef enum {
    TEAM_FREE,
    TEAM_RED,
    TEAM_BLUE,
    TEAM_SPECTATOR,

    TEAM_NUM_TEAMS
} team_t;

// https://github.com/brugal/wolfcamql/blob/73e2d707e5dd1fb0fc50d4ad9f00940909c4b3ec/code/game/bg_public.h#L1142-L1188
// means of death
typedef enum {
    MOD_UNKNOWN,
    MOD_SHOTGUN,
    MOD_GAUNTLET,
    MOD_MACHINEGUN,
    MOD_GRENADE,
    MOD_GRENADE_SPLASH,
    MOD_ROCKET,
    MOD_ROCKET_SPLASH,
    MOD_PLASMA,
    MOD_PLASMA_SPLASH,
    MOD_RAILGUN,
    MOD_LIGHTNING,
    MOD_BFG,
    MOD_BFG_SPLASH,
    MOD_WATER,
    MOD_SLIME,
    MOD_LAVA,
    MOD_CRUSH,
    MOD_TELEFRAG,
    MOD_FALLING,
    MOD_SUICIDE,
    MOD_TARGET_LASER,
    MOD_TRIGGER_HURT,
    MOD_NAIL,
    MOD_CHAINGUN,
    MOD_PROXIMITY_MINE,
    MOD_KAMIKAZE,
    MOD_JUICED,
    MOD_GRAPPLE,
    MOD_SWITCH_TEAMS,
    MOD_THAW,
    MOD_LIGHTNING_DISCHARGE,
    MOD_HMG,
    MOD_RAILGUN_HEADSHOT
} meansOfDeath_t;

enum cvar_flags {
    CVAR_ARCHIVE      = 1,    // Saves to config file, used for system variables
    CVAR_USERINFO     = 2,    // Sent to server on connect or modification
    CVAR_SERVERINFO   = 4,    // Sent in response to front-end requests
    CVAR_SYSTEMINFO   = 8,    // Sent to all clients when changed
    CVAR_INIT         = 16,   // Allow setting from the command-line only, never from console
    CVAR_LATCH        = 32,   // Save the latched value until the next restart
    CVAR_ROM          = 64,   // Display purposes only, cannot be set by the user
    CVAR_USER_CREATED = 128,  // Created as a result of the 'set' command
    CVAR_TEMP         = 256,  // Can be set when cheats are disabled, but is not archived
    CVAR_CHEAT        = 512,  // Can not be changed if cheats are disabled
    CVAR_NORESTART    = 1024, // Do not clear on a cvar_restart
    CVAR_REPLICATED   = 2048,
    CVAR_MINMAX       = 4096,
    CVAR_OPTIONS      = 8192,
    CVAR_UNKNOWN3     = 16384,
    CVAR_UNKNOWN4     = 32768,
    CVAR_UNKNOWN5     = 65536,
    CVAR_UNKNOWN6     = 131072,
    CVAR_UNKNOWN7     = 262144,
    CVAR_UNKNOWN8     = 524288,
    CVAR_GAMERULE     = 1048576
};

// paramters for command buffer stuffing
typedef enum {
    EXEC_NOW,    // don't return until completed, a VM should NEVER use this,
                 // because some commands might cause the VM to be unloaded...
    EXEC_INSERT, // insert at current position, but don't run yet
    EXEC_APPEND  // add to end of the command buffer (normal case)
} cbufExec_t;

// Mino: Quite different from Q3. Not sure on everything.
typedef struct cvar_s {
    char* name;
    char* string;
    char* resetString;   // cvar_restart will reset to this value
    char* latchedString; // for CVAR_LATCH vars
    char* defaultString; // [QL] the value from before a factory set it, or NULL
    char* minimumString;
    char* maximumString;
    int flags;
    qboolean modified;
    uint8_t _unknown2[4];
    int modificationCount; // incremented each time the cvar is changed
    float value;           // atof( string )
    int integer;           // atoi( string )
    uint8_t _unknown3[8];  // [QL] the float minimum and maximum Cvar_Set2 holds value to
    struct cvar_s* next;
    struct cvar_s* hashNext;
} cvar_t;

/*
 * Cvar_Get at qzeroded 0x426bc0 does `slotOffset = cvar_numIndexes * 0x68` into cvar_indexes, so
 * the stride is the size. Cvar.flags, .modified and .modification_count are written straight
 * through from Python, and a longer header puts one of those into the next cvar.
 */
_Static_assert(sizeof(cvar_t) == 0x68, "cvar_t must match qzeroded; Cvar_Get strides by 0x68 at 0x426bc0");

typedef struct __attribute__((aligned(4))) usercmd_s {
    int serverTime;     // +0
    int angles[3];      // +4
    int buttons;        // +16
    byte weapon;        // +20
    byte weaponPrimary; // +21
    byte fov;           // +22
    char forwardmove;   // +23
    char rightmove;     // +24
    char upmove;        // +25
    byte doubleTap;     // +26  unknown purpose, possibly dodge/double-tap indicator
    byte _pad;          // +27
} usercmd_t;            // 28 bytes

typedef enum {
    TR_STATIONARY,
    TR_INTERPOLATE, // non-parametric, but interpolate between snapshots
    TR_LINEAR,
    TR_LINEAR_STOP,
    TR_SINE, // value = base + sin( time / duration ) * delta
    TR_GRAVITY,
    TR_CUSTOM_GRAVITY // [QL] uses trajectory_t.gravity field
} trType_t;

// trajectory_t - 40 bytes. Q3's is 36; QL adds a gravity field.
typedef struct {
    trType_t trType; // +0
    int trTime;      // +4
    int trDuration;  // +8
    vec3_t trBase;   // +12
    vec3_t trDelta;  // +24
    float gravity;   // +36  [QL] used by TR_CUSTOM_GRAVITY
} trajectory_t;      // 40 bytes

typedef struct entityState_s {
    int number;
    int eType;
    int eFlags;
    trajectory_t pos;
    trajectory_t apos;
    int time;
    int time2;
    vec3_t origin;
    vec3_t origin2;
    vec3_t angles;
    vec3_t angles2;
    int otherEntityNum;
    int otherEntityNum2;
    int groundEntityNum;
    int constantLight;
    int loopSound;
    int modelindex;
    int modelindex2;
    int clientNum;
    int frame;
    int solid;
    int event;
    int eventParm;
    int powerups;
    int health;
    int armor;
    int weapon;
    int location;
    int legsAnim;
    int torsoAnim;
    int generic1;
    int jumpTime;
    int doubleJumped;
} entityState_t;
_Static_assert(offsetof(entityState_t, number) == 0, "entityState_t.number moved");

typedef struct cplane_s {
    vec3_t normal;
    float dist;
    byte type;
    byte signbits;
    byte pad[2];
} cplane_t;

// a trace is returned when a box is swept through the world
typedef struct {
    qboolean allsolid;
    qboolean startsolid;
    float fraction;
    vec3_t endpos;
    cplane_t plane;
    int surfaceFlags;
    int contents;
    int entityNum;
} trace_t;
// CheckGauntletAttack reads surfaceFlags at +44 and entityNum at +52 of its trace.
_Static_assert(sizeof(trace_t) == 56, "trace_t must match qagamex64.so build 1069");
_Static_assert(offsetof(trace_t, endpos) == 12, "trace_t.endpos moved");
_Static_assert(offsetof(trace_t, surfaceFlags) == 44, "trace_t.surfaceFlags moved");
_Static_assert(offsetof(trace_t, entityNum) == 52, "trace_t.entityNum moved");

// playerState_t is a full superset of entityState_t as it is used by players,
// so if a playerState_t is transmitted, the entityState_t can be fully derived
// from it.
// Total size: 592 bytes. Verified from qagamex64.so build 1069.
typedef struct playerState_s {
    int commandTime;                // +0
    int pm_type;                    // +4
    int bobCycle;                   // +8
    int pm_flags;                   // +12
    int pm_time;                    // +16
    vec3_t origin;                  // +20
    vec3_t velocity;                // +32
    int weaponTime;                 // +44
    int gravity;                    // +48
    int speed;                      // +52
    int delta_angles[3];            // +56
    int groundEntityNum;            // +68
    int legsTimer;                  // +72
    int legsAnim;                   // +76
    int torsoTimer;                 // +80
    int torsoAnim;                  // +84
    int movementDir;                // +88
    vec3_t grapplePoint;            // +92
    int eFlags;                     // +104
    int eventSequence;              // +108
    int events[MAX_PS_EVENTS];      // +112
    int eventParms[MAX_PS_EVENTS];  // +120
    int externalEvent;              // +128
    int externalEventParm;          // +132
    int clientNum;                  // +136
    int location;                   // +140  [QL]
    int weapon;                     // +144
    int weaponPrimary;              // +148  [QL]
    int weaponstate;                // +152
    int fov;                        // +156  [QL]
    vec3_t viewangles;              // +160
    int viewheight;                 // +172
    int damageEvent;                // +176
    int damageYaw;                  // +180
    int damagePitch;                // +184
    int damageCount;                // +188
    int stats[MAX_STATS];           // +192
    int persistant[MAX_PERSISTANT]; // +256
    int powerups[MAX_POWERUPS];     // +320
    int ammo[MAX_WEAPONS];          // +384
    int generic1;                   // +448
    int loopSound;                  // +452
    int jumppad_ent;                // +456
    int jumpTime;                   // +460  [QL]
    int doubleJumped;               // +464  [QL]
    int crouchTime;                 // +468  [QL]
    int crouchSlideTime;            // +472  [QL]
    char forwardmove;               // +476  [QL]
    char rightmove;                 // +477  [QL]
    char upmove;                    // +478  [QL]
    char _pad;                      // +479  alignment padding
    int ping;                       // +480
    int pmove_framecount;           // +484
    int jumppad_frame;              // +488
    int entityEventSequence;        // +492
    int freezetime;                 // +496  [QL] freeze tag
    int thawtime;                   // +500  [QL]
    int thawClientNum_valid;        // +504  [QL]
    int thawClientNum;              // +508  [QL]
    int respawnTime;                // +512  [QL]
    int localPersistant[16];        // +516  [QL] (64 bytes)
    int roundDamage;                // +580  [QL]
    int roundShots;                 // +584  [QL]
    int roundHits;                  // +588  [QL]
} playerState_t;                    // 592 bytes

/*
 * Build 1069 offsets. qzeroded's playerStateFields table at 0x50c4a0 has every networked field,
 * and the .ucmd_91 results (features/demos.c) read several of them. CA_RoundStateTransition in
 * qagame reaches others through a gclient_t, which starts with ps:
 *
 *   [client + 0xc]  |= 4           ps.pm_flags                                   12
 *   [client + 0x140] = g_spawnArmor + ...   ps.powerups[PW_SPAWNARMOR]          320
 *   [client + 0x88]                ps.clientNum, passed to trap_GetSteamStat    136
 */
_Static_assert(sizeof(playerState_t) == 592, "playerState_t must match qagamex64.so build 1069");
_Static_assert(offsetof(playerState_t, pm_flags) == 12, "playerState_t.pm_flags moved");
_Static_assert(offsetof(playerState_t, clientNum) == 136, "playerState_t.clientNum moved");
_Static_assert(offsetof(playerState_t, stats) == 192, "playerState_t.stats moved");
_Static_assert(offsetof(playerState_t, persistant) == 256, "playerState_t.persistant moved");
_Static_assert(offsetof(playerState_t, powerups) == 320, "playerState_t.powerups moved");
_Static_assert(offsetof(playerState_t, ammo) == 384, "playerState_t.ammo moved");
_Static_assert(offsetof(playerState_t, commandTime) == 0, "playerState_t.commandTime moved");
_Static_assert(offsetof(playerState_t, pm_type) == 4, "playerState_t.pm_type moved");
_Static_assert(offsetof(playerState_t, origin) == 20, "playerState_t.origin moved");
_Static_assert(offsetof(playerState_t, velocity) == 32, "playerState_t.velocity moved");
_Static_assert(offsetof(playerState_t, delta_angles) == 56, "playerState_t.delta_angles moved");
_Static_assert(offsetof(playerState_t, groundEntityNum) == 68, "playerState_t.groundEntityNum moved");
_Static_assert(offsetof(playerState_t, viewheight) == 172, "playerState_t.viewheight moved");

typedef struct __attribute__((aligned(8))) {
    playerState_t* ps;
    usercmd_t cmd;
    int tracemask;
    int debugLevel;
    int noFootsteps;
    qboolean gauntletHit;
    int numtouch;
    int touchents[32];
    vec3_t mins;
    vec3_t maxs;
    int watertype;
    int waterlevel;
    float xyspeed;
    float stepHeight;
    int stepTime;
    void (*trace)(trace_t*, const vec_t*, const vec_t*, const vec_t*, const vec_t*, int, int);
    int (*pointcontents)(const vec_t*, int);
    qboolean hookEnemy;
} pmove_t;

typedef struct gitem_s {
    char* classname;
    const char* pickup_sound;
    const char* world_model[MAX_ITEM_MODELS];
    const char* premium_model[4];
    const char* icon;
    const char* pickup_name;
    int quantity;
    itemType_t giType;
    int giTag;
    qboolean itemTimer;
    unsigned int maskGametypeRenderSkip;
    unsigned int maskGametypeForceSpawn;
} gitem_t;

/*
 * bg_itemlist is an array, so its stride is the size: BG_FindItemForWeapon at qagame 0x153360
 * returns `&bg_itemlist + index * 0x78`. Nothing writes through this one (see ITEM_FIELDS in
 * engine_fields.h), but Item(n) still indexes by it, so a wrong size reads the wrong item.
 */
_Static_assert(sizeof(gitem_t) == 0x78, "gitem_t must match qagamex64.so; BG_FindItemForWeapon strides by 0x78 at 0x153360");
// Touch_Item logs the classname at +0 and tests giType at +0x64 against IT_POWERUP.
_Static_assert(offsetof(gitem_t, classname) == 0, "gitem_t.classname moved; item_pickup reports it");
_Static_assert(offsetof(gitem_t, giType) == 0x64, "gitem_t.giType moved");

typedef enum {
    ET_GENERAL,
    ET_PLAYER,
    ET_ITEM,
    ET_MISSILE,
    ET_MOVER,
    ET_BEAM,
    ET_PORTAL,
    ET_SPEAKER,
    ET_PUSH_TRIGGER,
    ET_TELEPORT_TRIGGER,
    ET_INVISIBLE,
    ET_GRAPPLE, // grapple hooked on wall
    ET_TEAM,

    ET_EVENTS // any of the EV_* events can be added freestanding
              // by setting eType to ET_EVENTS + eventNum
              // this avoids having to set eFlags and eventNum
} entityType_t;

#endif /* SHARED_H */
