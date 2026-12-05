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

#ifndef GAME_H
#define GAME_H

#include "server.h"

/*
 * qagame's own types, Q3's g_local.h, as qagamex64.so build 1069 lays them out. Python reads
 * and writes most of these through the accessors listed in python/engine_fields.h.
 */

#define MAX_SPAWN_VARS 64
#define MAX_SPAWN_VARS_CHARS 4096
#define BODY_QUEUE_SIZE 8

// gentity->flags
#define FL_GODMODE 0x00000010
#define FL_NOTARGET 0x00000020
#define FL_TEAMSLAVE 0x00000400 // not the first on the team
#define FL_NO_KNOCKBACK 0x00000800
#define FL_DROPPED_ITEM 0x00001000
#define FL_NO_BOTS 0x00002000       // spawn point not for bot use
#define FL_NO_HUMANS 0x00004000     // spawn point just for bots
#define FL_FORCE_GESTURE 0x00008000 // force gesture on client

// Damage flags (dflags parameter to G_Damage)
// Verified from qagamex64.so build 1069.
#define DAMAGE_RADIUS 0x00000001
#define DAMAGE_NO_ARMOR 0x00000002
#define DAMAGE_NO_KNOCKBACK 0x00000004
#define DAMAGE_NO_PROTECTION 0x00000008
#define DAMAGE_NO_TEAM_PROTECTION 0x00000010 // [QL]

// G_Say's mode argument. Verified against the CMP EBP comparisons in qagame 1069.
#define SAY_ALL 0
#define SAY_TEAM 1
#define SAY_TELL 2

typedef struct gentity_s gentity_t;
typedef struct gclient_s gclient_t;

// The permission levels used by QL's admin commands.
typedef enum {
    PRIV_BANNED = 0xFFFFFFFF,
    PRIV_NONE   = 0x0,
    PRIV_MOD    = 0x1,
    PRIV_ADMIN  = 0x2,
    PRIV_ROOT   = 0x3,
} privileges_t;

// Vote type. As opposed to in Q3, votes are counted every frame.
typedef enum {
    VOTE_NONE,
    VOTE_PENDING,
    VOTE_YES,
    VOTE_NO,
    VOTE_FORCE_PASS,
    VOTE_FORCE_FAIL,
    VOTE_EXPIRED
} voteState_t;

typedef enum {
    PREGAME       = 0x0,
    ROUND_WARMUP  = 0x1,
    ROUND_SHUFFLE = 0x2,
    ROUND_BEGUN   = 0x3,
    ROUND_OVER    = 0x4,
    POSTGAME      = 0x5,
} roundStateState_t;

typedef enum {
    TEAM_BEGIN, // Beginning a team game, spawn at base
    TEAM_ACTIVE // Now actively playing
} playerTeamStateState_t;

typedef enum {
    SPECTATOR_NOT,
    SPECTATOR_FREE,
    SPECTATOR_FOLLOW,
    SPECTATOR_SCOREBOARD
} spectatorState_t;

typedef enum {
    CON_DISCONNECTED,
    CON_CONNECTING,
    CON_CONNECTED
} clientConnected_t;

// movers are things like doors, plats, buttons, etc
typedef enum {
    MOVER_POS1,
    MOVER_POS2,
    MOVER_1TO2,
    MOVER_2TO1
} moverState_t;

// playerTeamState_t - 48 bytes, 12 fields.
// Verified from qagamex64.so build 1069.
typedef struct {
    playerTeamStateState_t state; // +0
    int captures;                 // +4
    int basedefense;              // +8
    int carrierdefense;           // +12
    int flagrecovery;             // +16
    int fragcarrier;              // +20
    int assists;                  // +24
    int flagruntime;              // +28  [QL]
    int flagrunrelays;            // +32  [QL]
    int lasthurtcarrier;          // +36
    int lastreturnedflag;         // +40
    int lastfraggedcarrier;       // +44
} playerTeamState_t;              // 48 bytes

// expandedStatObj_t - 812 bytes, 62 fields.
// Verified from qagamex64.so build 1069 (ClientSpawn copies 812 bytes exactly).
typedef struct {
    unsigned int statId;            // +0
    int lastThinkTime;              // +4
    int teamJoinTime;               // +8
    int totalPlayTime;              // +12
    int serverRank;                 // +16
    qboolean serverRankIsTied;      // +20
    int teamRank;                   // +24
    qboolean teamRankIsTied;        // +28
    int numKills;                   // +32
    int numDeaths;                  // +36
    int numSuicides;                // +40
    int numTeamKills;               // +44
    int numTeamKilled;              // +48
    int numWeaponKills[16];         // +52   (64 bytes)
    int numWeaponDeaths[16];        // +116  (64 bytes)
    int shotsFired[16];             // +180  (64 bytes)
    int shotsHit[16];               // +244  (64 bytes)
    int damageDealt[16];            // +308  (64 bytes)
    int damageTaken[16];            // +372  (64 bytes)
    int powerups[16];               // +436  (64 bytes)
    int holdablePickups[7];         // +500  (28 bytes)
    int weaponPickups[16];          // +528  (64 bytes)
    int weaponUsageTime[16];        // +592  (64 bytes)
    int numCaptures;                // +656
    int numAssists;                 // +660
    int numDefends;                 // +664
    int numHolyShits;               // +668
    int totalDamageDealt;           // +672
    int totalDamageTaken;           // +676
    int previousHealth;             // +680
    int previousArmor;              // +684
    int numAmmoPickups;             // +688
    int numFirstMegaHealthPickups;  // +692
    int numMegaHealthPickups;       // +696
    int megaHealthPickupTime;       // +700
    int numHealthPickups;           // +704
    int numFirstRedArmorPickups;    // +708
    int numRedArmorPickups;         // +712
    int redArmorPickupTime;         // +716
    int numFirstYellowArmorPickups; // +720
    int numYellowArmorPickups;      // +724
    int yellowArmorPickupTime;      // +728
    int numFirstGreenArmorPickups;  // +732
    int numGreenArmorPickups;       // +736
    int greenArmorPickupTime;       // +740
    int numQuadDamagePickups;       // +744
    int numQuadDamageKills;         // +748
    int numBattleSuitPickups;       // +752
    int numRegenerationPickups;     // +756
    int numHastePickups;            // +760
    int numInvisibilityPickups;     // +764
    int numRedFlagPickups;          // +768
    int numBlueFlagPickups;         // +772
    int numNeutralFlagPickups;      // +776
    int numMedkitPickups;           // +780
    int numArmorPickups;            // +784
    int numDenials;                 // +788
    int killStreak;                 // +792
    int maxKillStreak;              // +796
    int xp;                         // +800
    int domThreeFlagsTime;          // +804
    int numMidairShotgunKills;      // +808
} expandedStatObj_t;                // 812 bytes

// client data that stays across multiple respawns, but is cleared
// on each level change or team change at ClientBegin()
// Total size: 248 bytes. Verified from qagamex64.so build 1069.
typedef struct __attribute__((aligned(8))) {
    clientConnected_t connected;  // +0
    usercmd_t cmd;                // +4    (28 bytes)
    qboolean localClient;         // +32
    qboolean initialSpawn;        // +36
    qboolean predictItemPickup;   // +40
    char netname[40];             // +44
    char country[24];             // +84   [QL]
    uint64_t steamId;             // +112  [QL] (8 bytes, aligned)
    int maxHealth;                // +120
    int voteCount;                // +124
    voteState_t voteState;        // +128  [QL]
    int complaints;               // +132  [QL]
    int complaintClient;          // +136  [QL]
    int complaintEndTime;         // +140  [QL]
    int damageFromTeammates;      // +144  [QL]
    int damageToTeammates;        // +148  [QL]
    qboolean ready;               // +152  [QL]
    int autoaction;               // +156  [QL]
    int timeouts;                 // +160  [QL]
    int enterTime;                // +164
    playerTeamState_t teamState;  // +168  (48 bytes)
    int damageResidual;           // +216  [QL]
    int inactivityTime;           // +220
    int inactivityWarning;        // +224
    int lastUserinfoUpdate;       // +228  [QL]
    int userInfoFloodInfractions; // +232  [QL]
    int lastMapVoteTime;          // +236  [QL]
    int lastMapVoteIndex;         // +240  [QL]
} clientPersistant_t;             // 248 bytes (4 bytes tail padding)

// client data that stays across multiple levels or tournament restarts
// this is achieved by writing all the data to cvar strings at game shutdown
// time and reading them back at connection time.  Anything added here
// MUST be dealt with in G_InitSessionData() / G_ReadSessionData() / G_WriteSessionData()
// Total size: 56 bytes. Verified from qagamex64.so build 1069.
typedef struct {
    team_t sessionTeam;              // +0
    int spectatorTime;               // +4
    spectatorState_t spectatorState; // +8
    int spectatorClient;             // +12
    int weaponPrimary;               // +16   [QL]
    int wins;                        // +20
    int losses;                      // +24
    qboolean teamLeader;             // +28
    privileges_t privileges;         // +32   [QL]
    int specOnly;                    // +36   [QL]
    int playQueue;                   // +40   [QL]
    qboolean updatePlayQueue;        // +44   [QL]
    int muted;                       // +48   [QL]
    int prevScore;                   // +52   [QL]
} clientSession_t;                   // 56 bytes

struct gclient_s;

struct gentity_s {
    entityState_t s;
    entityShared_t r;
    struct gclient_s* client;
    qboolean inuse;
    char* classname;
    int spawnflags;
    qboolean neverFree;
    int flags;
    char* model;
    char* model2;
    int freetime;
    int eventTime;
    qboolean freeAfterEvent;
    qboolean unlinkAfterEvent;
    qboolean physicsObject;
    float physicsBounce;
    int clipmask;
    moverState_t moverState;
    int soundPos1;
    int sound1to2;
    int sound2to1;
    int soundPos2;
    int soundLoop;
    gentity_t* parent;
    gentity_t* nextTrain;
    gentity_t* prevTrain;
    vec3_t pos1;
    vec3_t pos2;
    char* message;
    char* cvar;
    char* tourPointTarget;
    char* tourPointTargetName;
    char* noise;
    int timestamp;
    float angle;
    char* target;
    char* targetname;
    char* targetShaderName;
    char* targetShaderNewName;
    gentity_t* target_ent;
    float speed;
    vec3_t movedir;
    int nextthink;
    void (*think)(gentity_t*);
    void (*framethink)(gentity_t*);
    void (*reached)(gentity_t*);
    void (*blocked)(gentity_t*, gentity_t*);
    void (*touch)(gentity_t*, gentity_t*);
    void (*use)(gentity_t*, gentity_t*, gentity_t*);
    void (*pain)(gentity_t*, gentity_t*, int);
    void (*die)(gentity_t*, gentity_t*, gentity_t*, int, int);
    int pain_debounce_time;
    int fly_sound_debounce_time;
    int health;
    qboolean takedamage;
    int damage;
    int damageFactor;
    int splashDamage;
    int splashRadius;
    int methodOfDeath;
    int splashMethodOfDeath;
    int count;
    gentity_t* enemy;
    gentity_t* activator;
    const char* team;
    gentity_t* teammaster;
    gentity_t* teamchain;
    int kamikazeTime;
    int kamikazeShockTime;
    int watertype;
    int waterlevel;
    int noise_index;
    int bouncecount;
    float wait;
    float random;
    int spawnTime;
    const gitem_t* item;
    int pickupCount;
};

/*
 * Verified against qagamex64.so build 1069. The stride comes from the g_entities walks in
 * CA_RoundStateTransition (0x420). die comes from ClientSpawn's "MOV [R14+0x388], RAX", the
 * pointer the death events hang off. Touch_Item bumps pickupCount once per successful pickup.
 */
_Static_assert(sizeof(gentity_t) == 1056, "gentity_t must match qagamex64.so build 1069");
_Static_assert(offsetof(gentity_t, die) == 0x388, "gentity_t.die moved; the death events read it");
_Static_assert(offsetof(gentity_t, pickupCount) == 1048, "gentity_t.pickupCount moved; item_pickup diffs it");
/*
 * Touch_Item, in one stretch: "MOV RCX, [RBX + 0x240]" is other->client, "[RBX + 0x260]" is
 * other->flags, "MOV RAX, [RBP + 0x410]" is ent->item, "CMP [RAX + 0x64], 5" is
 * item->giType == IT_POWERUP, and "MOV RDX, [RAX]" is the classname handed to
 * G_LogPrintf("Item: %i %s\n"), the same field item_pickup reports.
 */
_Static_assert(offsetof(gentity_t, client) == 0x240, "gentity_t.client moved");
_Static_assert(offsetof(gentity_t, flags) == 0x260, "gentity_t.flags moved");
_Static_assert(offsetof(gentity_t, item) == 0x410, "gentity_t.item moved; item_pickup reads it");

// raceInfo_t - 552 bytes. Verified from qagamex64.so build 1069.
typedef struct {
    qboolean racingActive; // +0
    int startTime;         // +4
    int lastTime;          // +8
    int best_race[64];     // +12   (256 bytes)
    int current_race[64];  // +268  (256 bytes)
    int currentCheckPoint; // +524
    qboolean weaponUsed;   // +528
    // 4 bytes implicit padding for pointer alignment
    gentity_t* nextRacePoint;  // +536
    gentity_t* nextRacePoint2; // +544
} raceInfo_t;                  // 552 bytes

// ClientSpawn clears this with memset(client, 0, 0xBF8). Around the memset it saves and restores
// pers, sess, ps.persistant, the accuracy and round counters, expandedStats, race.best_race and a
// few more. 3064 bytes (0xBF8), verified from qagamex64.so build 1069.
struct __attribute__((aligned(8))) gclient_s {
    playerState_t ps;          // +0     (592 bytes)
    clientPersistant_t pers;   // +592   (248 bytes)
    clientSession_t sess;      // +840   (56 bytes)
    qboolean noclip;           // +896
    int lastCmdTime;           // +900
    int buttons;               // +904
    int oldbuttons;            // +908
    int damage_armor;          // +912
    int damage_blood;          // +916
    vec3_t damage_from;        // +920
    qboolean damage_fromWorld; // +932
    int impressiveCount;       // +936
    int accuracyCount;         // +940
    int accuracy_shots;        // +944
    int accuracy_hits;         // +948
    // player_die sets the killer's lastClientKilled and the victim's lastKilledClient. [QL]
    // ClientSpawn then swaps the two, so after a respawn each holds the other's value.
    int lastClientKilled;   // +952
    int lastKilledClient;   // +956
    int lastHurtClient[2];  // +960
    int lastHurtMod[2];     // +968
    int lastHurtTime[2];    // +976
    int lastKillTime;       // +984
    int lastGibTime;        // +988
    int rampageCounter;     // +992
    int revengeCounter[64]; // +996   (256 bytes)
    int respawnTime;        // +1252
    int rewardTime;         // +1256
    int airOutTime;         // +1260
    qboolean fireHeld;      // +1264
    // 4 bytes implicit padding for pointer alignment
    gentity_t* hook;            // +1272
    int switchTeamTime;         // +1280
    int timeResidual;           // +1284
    int timeResidualScout;      // +1288
    int timeResidualArmor;      // +1292
    int timeResidualHealth;     // +1296
    int timeResidualPingPOI;    // +1300
    int timeResidualSpecInfo;   // +1304
    qboolean healthRegenActive; // +1308
    qboolean armorRegenActive;  // +1312
    // 4 bytes implicit padding for pointer alignment
    gentity_t* persistantPowerup;    // +1320
    int portalID;                    // +1328
    int ammoTimes[16];               // +1332  (64 bytes)
    int invulnerabilityTime;         // +1396
    expandedStatObj_t expandedStats; // +1400  (812 bytes)
    int ignoreChatsTime;             // +2212
    int lastUserCmdTime;             // +2216
    qboolean freezePlayer;           // +2220
    int deferredSpawnTime;           // +2224
    int deferredSpawnCount;          // +2228
    raceInfo_t race;                 // +2232  (552 bytes)
    int shotgunDmg[64];              // +2784  (256 bytes) per-client SG damage accumulator for damage plums
    int round_shots;                 // +3040
    int round_hits;                  // +3044
    int round_damage;                // +3048
    qboolean queuedSpectatorFollow;  // +3052
    int queuedSpectatorClient;       // +3056
    // 4 bytes tail padding (struct alignment to 8-byte boundary)
}; // 3064 bytes total
_Static_assert(sizeof(gclient_t) == 3064, "gclient_t must match qagamex64.so build 1069");
_Static_assert(sizeof(expandedStatObj_t) == 812, "expandedStatObj_t must match qagamex64.so build 1069");

/*
 * Sub-offsets within gclient_t, from literal displacements in qagamex64.so build 1069.
 * CA_RoundStateTransition alone pins most of them:
 *
 *   [client + 0x250] != 2          pers.connected != CON_CONNECTED       pers   592
 *   [client + 0x348] == 3          sess.sessionTeam == TEAM_SPECTATOR    sess   840
 *   ([client+0xbe4] * 100) / [client+0xbe0]   the CA accuracy medal: hits/shots
 *   [client + 0xbe8] == 0          the CA perfect medal: no damage taken
 *
 * The two strides are Touch_Item's denial loop (0xbf8 per client) and the g_entities walks
 * in CA_RoundStateTransition (0x420 per entity).
 */
_Static_assert(offsetof(gclient_t, ps) == 0, "gclient_t.ps moved");
_Static_assert(offsetof(gclient_t, pers) == 592, "gclient_t.pers moved");
_Static_assert(offsetof(gclient_t, sess) == 840, "gclient_t.sess moved");
_Static_assert(offsetof(gclient_t, expandedStats) == 1400, "gclient_t.expandedStats moved; Player.expanded_stats reads it");
_Static_assert(offsetof(gclient_t, round_shots) == 3040, "gclient_t.round_shots moved");
_Static_assert(offsetof(gclient_t, round_hits) == 3044, "gclient_t.round_hits moved");
_Static_assert(offsetof(gclient_t, round_damage) == 3048, "gclient_t.round_damage moved");
_Static_assert(offsetof(clientPersistant_t, connected) == 0, "clientPersistant_t.connected moved; the team poll tests it");
_Static_assert(offsetof(clientSession_t, sessionTeam) == 0, "clientSession_t.sessionTeam moved; team_switch edge-detects it");

/*
 * What the .ucmd_91 command results read (features/demos.c). G_Damage adds to
 * [client + 0x390] and [client + 0x394]; ClientThink_real reads [client + 0x8b0] and
 * [client + 0xbec].
 */
_Static_assert(offsetof(gclient_t, damage_armor) == 912, "gclient_t.damage_armor moved");
_Static_assert(offsetof(gclient_t, damage_blood) == 916, "gclient_t.damage_blood moved");
_Static_assert(offsetof(gclient_t, deferredSpawnTime) == 2224, "gclient_t.deferredSpawnTime moved");
_Static_assert(offsetof(gclient_t, queuedSpectatorFollow) == 3052, "gclient_t.queuedSpectatorFollow moved");
_Static_assert(offsetof(clientSession_t, spectatorState) == 8, "clientSession_t.spectatorState moved");
/*
 * HAX_Begin sets and HAX_End restores r.currentOrigin, r.mins and r.maxs at 0x220, 0x1ec and
 * 0x1f8. G_RadiusDamage reads takedamage at 0x39c and s.weapon at 0xd0.
 */
_Static_assert(offsetof(gentity_t, r.mins) == 0x1ec, "gentity_t.r.mins moved");
_Static_assert(offsetof(gentity_t, r.maxs) == 0x1f8, "gentity_t.r.maxs moved");
_Static_assert(offsetof(gentity_t, r.currentOrigin) == 0x220, "gentity_t.r.currentOrigin moved");
_Static_assert(offsetof(gentity_t, r.ownerNum) == 0x238, "gentity_t.r.ownerNum moved");
_Static_assert(offsetof(gentity_t, s.eType) == 4, "gentity_t.s.eType moved");
_Static_assert(offsetof(gentity_t, s.weapon) == 0xd0, "gentity_t.s.weapon moved");
_Static_assert(offsetof(gentity_t, health) == 0x398, "gentity_t.health moved");
_Static_assert(offsetof(gentity_t, takedamage) == 0x39c, "gentity_t.takedamage moved");

typedef struct {
    roundStateState_t eCurrent;
    roundStateState_t eNext;
    int tNext;
    int startTime;
    int turn;
    int round;
    team_t prevRoundWinningTeam;
    qboolean touch;
    qboolean capture;
} roundState_t;

typedef struct __attribute__((aligned(8))) {
    struct gclient_s* clients;
    struct gentity_s* gentities;
    int gentitySize;
    int num_entities;
    int warmupTime;
    fileHandle_t logFile;
    int maxclients;
    int time;
    int frametime;
    int startTime;
    int teamScores[4];
    int nextTeamInfoTime;
    qboolean newSession;
    qboolean restarted;
    qboolean shufflePending;
    int shuffleReadyTime;
    int numConnectedClients;
    int numNonSpectatorClients;
    int numPlayingClients;
    int numReadyClients;
    int numReadyHumans;
    int numStandardClients;
    int sortedClients[64];
    int follow1;
    int follow2;
    int snd_fry;
    int warmupModificationCount;
    char voteString[1024];
    char voteDisplayString[1024];
    int voteExecuteTime;
    int voteTime;
    int voteYes;
    int voteNo;
    int pendingVoteCaller;
    qboolean spawning;
    int numSpawnVars;
    char* spawnVars[MAX_SPAWN_VARS][2];
    int numSpawnVarChars;
    char spawnVarChars[MAX_SPAWN_VARS_CHARS];
    int intermissionQueued;
    int intermissionTime;
    qboolean readyToExit;
    qboolean votingEnded;
    int exitTime;
    vec3_t intermission_origin;
    vec3_t intermission_angle;
    qboolean locationLinked;
    gentity_t* locationHead;
    int timePauseBegin;
    int timeOvertime;
    /*
     * Easy to miss, and roundState and everything after it shifts if you do.
     * G_SpawnEntitiesFromString fills both with "<delay> + random() * <random>" seconds, and
     * FinishSpawningItem defers an item's first spawn by whichever applies: keys here, powerups
     * below. The two writes are level+0x1de0 and level+0x1de4 on qagamex64.so build 1069.
     * bodyQue is 8-aligned, so dropping one int here moves the back half by eight bytes.
     */
    int timeInitialKeySpawn;             // +7648, from g_spawnDelay_key / g_spawnDelayRandom_key
    int timeInitialPowerupSpawn;         // +7652, from g_spawnDelay_powerup / g_spawnDelayRandom_powerup
    int bodyQueIndex;                    // +7656
    gentity_t* bodyQue[BODY_QUEUE_SIZE]; // +7664, after 4 bytes of alignment padding
    int portalSequence;
    qboolean gameStatsReported;
    qboolean mapIsTrainingMap;
    int clientNum1stPlayer;
    int clientNum2ndPlayer;
    char scoreboardArchive1[1024];
    char scoreboardArchive2[1024];
    char firstScorer[40];
    char lastScorer[40];
    char lastTeamScorer[40];
    char firstFrag[40];
    vec3_t red_flag_origin;
    vec3_t blue_flag_origin;
    int spawnCount[4];
    int runeSpawns[5];
    int itemCount[60];
    int suddenDeathRespawnDelay;
    int suddenDeathRespawnDelayLastAnnounced;
    int numRedArmorPickups[4];
    int numYellowArmorPickups[4];
    int numGreenArmorPickups[4];
    int numMegaHealthPickups[4];
    int numQuadDamagePickups[4];
    int numBattleSuitPickups[4];
    int numRegenerationPickups[4];
    int numHastePickups[4];
    int numInvisibilityPickups[4];
    int quadDamagePossessionTime[4];
    int battleSuitPossessionTime[4];
    int regenerationPossessionTime[4];
    int hastePossessionTime[4];
    int invisibilityPossessionTime[4];
    int numFlagPickups[4];
    int numMedkitPickups[4];
    int flagPossessionTime[4];
    gentity_t* dominationPoints[5];
    int dominationPointCount;
    int dominationPointsTallied;
    int racePointCount;
    qboolean disableDropWeapon;
    qboolean teamShuffleActive;
    int lastTeamScores[4];
    int lastTeamRoundScores[4];
    team_t attackingTeam;    // +10628
    roundState_t roundState; // +10632
    int lastTeamCountSent;
    int infectedConscript;
    int lastZombieSurvivor;
    int zombieScoreTime;
    int lastInfectionTime;
    char intermissionMapNames[3][1024];
    char intermissionMapTitles[3][1024];
    char intermissionMapConfigs[3][1024];
    int intermissionMapVotes[3];
    qboolean matchForfeited; // +19916. ForfeitMatch writes 1 here (0x91a34c).
    int allReadyTime;
    qboolean notifyCvarChange;
    int notifyCvarChangeTime;
    int lastLeadChangeTime;
    int lastLeadChangeClient;
    int lastLeadChangeElapsedTime;
} level_locals_t; // Verified from qagamex64.so build 1069.

/*
 * Offsets as well as sizes. A wrong offset returns a neighbouring field instead of failing, so
 * it has to be asserted: this struct carried a "verified" comment while roundState and
 * everything after it sat 8 bytes early.
 *
 * level is at 0x915580 in build 1069 (the GOT slot at 0x3ce9d8), so each figure below is the
 * absolute address in the listing minus that base:
 *
 *   BeginIntermission      reads  0x917320 -> intermissionTime  7584
 *   AD_RoundStateTransition writes 0x917f04 -> attackingTeam    10628
 *   CA_GetRoundState       reads  0x917f08 -> roundState        10632  (its eCurrent)
 *   CA/RR/Freeze transitions use  0x917f1c -> roundState.round  10652
 *   ForfeitMatch           writes 0x91a34c -> matchForfeited    19916
 */
_Static_assert(offsetof(level_locals_t, num_entities) == 20, "level_locals_t.num_entities moved");
_Static_assert(offsetof(level_locals_t, maxclients) == 32, "level_locals_t.maxclients moved");
_Static_assert(offsetof(level_locals_t, time) == 36, "level_locals_t.time moved");
_Static_assert(offsetof(level_locals_t, teamScores) == 48, "level_locals_t.teamScores moved; round_end diffs it");
_Static_assert(offsetof(level_locals_t, intermissionQueued) == 7580, "level_locals_t.intermissionQueued moved; game_end watches it");
_Static_assert(offsetof(level_locals_t, intermissionTime) == 7584, "level_locals_t.intermissionTime moved");
/*
 * These bracket the easiest spot to be short an int. bodyQue is asserted as well because
 * it is 8-aligned, so a lost or gained field ahead of it can hide in padding.
 */
_Static_assert(offsetof(level_locals_t, timePauseBegin) == 7640, "level_locals_t.timePauseBegin moved; the .ucmd_91 results read it");
_Static_assert(offsetof(level_locals_t, timeInitialKeySpawn) == 7648, "level_locals_t.timeInitialKeySpawn moved");
_Static_assert(offsetof(level_locals_t, timeInitialPowerupSpawn) == 7652, "level_locals_t.timeInitialPowerupSpawn moved");
_Static_assert(offsetof(level_locals_t, bodyQueIndex) == 7656, "level_locals_t.bodyQueIndex moved");
_Static_assert(offsetof(level_locals_t, bodyQue) == 7664, "level_locals_t.bodyQue moved");
_Static_assert(offsetof(level_locals_t, mapIsTrainingMap) == 7736, "level_locals_t.mapIsTrainingMap moved; Game reads it");
_Static_assert(offsetof(level_locals_t, numRedArmorPickups) == 10264, "level_locals_t.numRedArmorPickups moved");
_Static_assert(offsetof(level_locals_t, attackingTeam) == 10628, "level_locals_t.attackingTeam moved");
_Static_assert(offsetof(level_locals_t, roundState) == 10632, "level_locals_t.roundState moved; round_end watches it");
_Static_assert(offsetof(level_locals_t, matchForfeited) == 19916, "level_locals_t.matchForfeited moved; game_end reports it");
/*
 * The tail past the 9 KiB of intermission map strings. matchForfeited is the last field with a
 * listing address of its own and six ints follow it, so these bracket the other easy spot to be
 * short one. The end bound comes from the engine: G_InitGame does memset(&level, 0, 0x4de8) at
 * 0x1806c5, and a field declared past that is a Python-writable accessor pointing into whatever
 * follows `level`. 19944 is equally consistent with the last member ending at 19940 plus four
 * bytes of tail padding, so lastLeadChangeElapsedTime (19940, no xrefs) is unverified either way.
 */
_Static_assert(offsetof(level_locals_t, intermissionMapVotes) == 19904, "level_locals_t.intermissionMapVotes moved");
_Static_assert(sizeof(level_locals_t) == 19944, "level_locals_t must match qagamex64.so build 1069; G_InitGame memsets 0x4de8 at 0x1806c5");

/*
 * CA_GetRoundState is the whole struct in miniature: it returns eCurrent, copies eNext
 * into it once level.time passes tNext, and stamps startTime with level.time on the way
 * through.
 */
_Static_assert(sizeof(roundState_t) == 36, "roundState_t must match qagamex64.so build 1069");
_Static_assert(offsetof(roundState_t, eCurrent) == 0, "roundState_t.eCurrent moved; round_end edge-detects it");
_Static_assert(offsetof(roundState_t, round) == 20, "roundState_t.round moved");

// Some extra stuff that's not in the Q3 source. These are the commands you
// get when you type ? in the console. The array has a sentinel struct, so
// check "cmd" == NULL.
typedef struct {
    privileges_t needed_privileges;
    int unknown1;
    char* cmd; // The command name, e.g. "tempban".
    void (*admin_func)(gentity_t* ent, int isServer);
    int unknown2;
    int unknown3;
    char* description; // Command description that gets printed when you do "?".
} adminCmd_t;

#endif /* GAME_H */
