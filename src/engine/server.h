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

#ifndef SERVER_H
#define SERVER_H

#include "protocol.h"

/*
 * The server's side of the engine: Q3's server.h, and what the server and qagame share through
 * g_public.h. The server keeps its state in two globals, svs and sv (see server/dllmain.h).
 */

#define MAX_CHALLENGES 1024
#define MAX_DOWNLOAD_WINDOW 8 // max of eight download frames
#define MAX_ENT_CLUSTERS 16

// entity->svFlags
// the server does not know how to interpret most of the values
// in entityStates (level eType), so the game must explicitly flag
// special server behaviors
#define SVF_NOCLIENT 0x00000001 // don't send entity to clients, even if it has effects
#define SVF_CLIENTMASK 0x00000002
#define SVF_BOT 0x00000008                // set if the entity is a bot
#define SVF_BROADCAST 0x00000020          // send to all connected clients
#define SVF_PORTAL 0x00000040             // merge a second pvs at origin2 into snapshots
#define SVF_USE_CURRENT_ORIGIN 0x00000080 // entity->r.currentOrigin instead of entity->s.origin
                                          // for link position (missiles and movers)
#define SVF_SINGLECLIENT 0x00000100       // only send to a single client (entityShared_t->singleClient)
#define SVF_NOSERVERINFO 0x00000200       // don't send CS_SERVERINFO updates to this client
                                          // so that it can be updated for ping tools without
                                          // lagging clients
#define SVF_CAPSULE 0x00000400            // use capsule for collision detection instead of bbox
#define SVF_NOTSINGLECLIENT 0x00000800    // send entity to everyone but one client
                                          // (entityShared_t->singleClient)

typedef enum {
    CS_FREE,      // can be reused for a new connection
    CS_ZOMBIE,    // client has been disconnected, but don't reuse
                  // connection for a couple seconds
    CS_CONNECTED, // has been assigned to a client_t, but no gamestate yet
    CS_PRIMED,    // gamestate has been sent, but client hasn't sent a usercmd
    CS_ACTIVE     // client is fully in game
} clientState_t;

// QL's vmMain dispatch table ordering. Differs from Q3!
// Verified from qagamex64.so build 1069 vmMain jump table at 0x3cff00.
typedef enum {
    GAME_SHUTDOWN,                // 0  G_ShutdownGame(int restart)
    GAME_RUN_FRAME,               // 1  G_RunFrame(int levelTime)
    GAME_REGISTER_CVARS,          // 2  G_RegisterCvars(void)  [QL addition]
    GAME_INIT,                    // 3  G_InitGame(int levelTime, int randomSeed, int restart)
    GAME_CONSOLE_COMMAND,         // 4  ConsoleCommand(void)
    GAME_CLIENT_USERINFO_CHANGED, // 5  ClientUserinfoChanged(int clientNum)
    GAME_CLIENT_THINK,            // 6  ClientThink(int clientNum)
    GAME_CLIENT_DISCONNECT,       // 7  ClientDisconnect(int clientNum)
    GAME_CLIENT_CONNECT,          // 8  ClientConnect(int clientNum, qboolean firstTime, qboolean isBot)
    GAME_CLIENT_COMMAND,          // 9  ClientCommand(int clientNum)
} gameExport_t;

typedef struct {
    entityState_t s;
    qboolean linked;
    int linkcount;
    int svFlags;
    int singleClient;
    qboolean bmodel;
    vec3_t mins;
    vec3_t maxs;
    int contents;
    vec3_t absmin;
    vec3_t absmax;
    vec3_t currentOrigin;
    vec3_t currentAngles;
    int ownerNum;
} entityShared_t;

typedef struct {
    entityState_t s;  // communicated by server to clients
    entityShared_t r; // shared by both the server system and game
} sharedEntity_t;

// SV_DropClient tests SVF_BOT as "TEST byte ptr [RAX + 0x1e0], 8" on client->gentity.
_Static_assert(offsetof(sharedEntity_t, r) + offsetof(entityShared_t, svFlags) == 0x1e0,
               "sharedEntity_t.r.svFlags moved");

typedef struct {
    int areabytes;
    byte areabits[MAX_MAP_AREA_BYTES]; // portalarea visibility bits
    playerState_t ps;
    int num_entities;
    int first_entity; // into the circular sv_packet_entities[]
                      // the entities MUST be in increasing state number
                      // order, otherwise the delta compression will fail
    int messageSent;  // time the message was transmitted
    int messageAcked; // time the message was acked
    int messageSize;  // used to rate drop packets
} clientSnapshot_t;
_Static_assert(sizeof(clientSnapshot_t) == 648, "clientSnapshot_t must match qzeroded.x64 build 1069");

typedef struct netchan_buffer_s {
    msg_t msg;
    byte msgBuffer[MAX_MSGLEN];
    struct netchan_buffer_s* next;
} netchan_buffer_t;

// client_t - 158,328 bytes (x64). Verified from qzeroded.x64 build 1069.
// Layout reconstructed from SV_Status_f loop stride (0x26A78) and field
// access patterns in SV_DirectConnect, SV_DropClient, SV_SendClientGameState,
// SV_CheckTimeouts, SV_ClientEnterWorld, SV_Netchan_Transmit.
typedef struct client_s {
    clientState_t state;            // +0
    char userinfo[MAX_INFO_STRING]; // +4       (1024 bytes)

    char reliableCommands[MAX_RELIABLE_COMMANDS][MAX_STRING_CHARS]; // +1028 (64*1024=65536)
    int reliableSequence;                                           // +66564
    int reliableAcknowledge;                                        // +66568
    int reliableSent;                                               // +66572
    int messageAcknowledge;                                         // +66576

    int gamestateMessageNum; // +66580
    int challenge;           // +66584

    usercmd_t lastUsercmd;                          // +66588  (28 bytes)
    int lastMessageNum;                             // +66616
    int lastClientCommand;                          // +66620
    char lastClientCommandString[MAX_STRING_CHARS]; // +66624  (1024 bytes)
    sharedEntity_t* gentity;                        // +67648  (8 bytes, ptr)
    char name[MAX_NAME_LENGTH];                     // +67656  [QL] 40 bytes (Q3 used 32)

    // UDP download fields. QL tests downloadName[0] and never uses the rest.
    char downloadName[MAX_QPATH];                       // +67696  (64 bytes)
    fileHandle_t download;                              // +67760
    int downloadSize;                                   // +67764
    int downloadCount;                                  // +67768
    int downloadClientBlock;                            // +67772
    int downloadCurrentBlock;                           // +67776
    int downloadXmitBlock;                              // +67780
    unsigned char* downloadBlocks[MAX_DOWNLOAD_WINDOW]; // +67784  (64 bytes on x64)
    int downloadBlockSize[MAX_DOWNLOAD_WINDOW];         // +67848  (32 bytes)
    qboolean downloadEOF;                               // +67880
    int downloadSendTime;                               // +67884

    // --- Dead space: unreferenced region, likely remnant of removed features ---
    uint8_t _dead_space[3972]; // +67888

    int deltaMessage;                       // +71860
    int nextReliableTime;                   // +71864  [QL] svs.time of the last floodCount update
    float floodCount;                       // +71868  [QL] token-bucket flood counter
    int lastPacketTime;                     // +71872
    int lastConnectTime;                    // +71876
    int nextSnapshotTime;                   // +71880
    qboolean rateDelayed;                   // +71884
    int timeoutCount;                       // +71888
    clientSnapshot_t frames[PACKET_BACKUP]; // +71892  (32*648=20736)
    int ping;                               // +92628
    int rate;                               // +92632
    int snapshotMsec;                       // +92636
    int pureAuthentic;                      // +92640
    qboolean gotCP;                         // +92644
    netchan_t netchan;                      // +92648  (65596 bytes)
    // implicit 4-byte padding for pointer alignment    // +158244
    netchan_buffer_t* netchan_start_queue; // +158248 (8 bytes, ptr)
    netchan_buffer_t** netchan_end_queue;  // +158256 (8 bytes, ptr)

    // --- Post-netchan fields (QL additions) ---
    uint8_t _reserved[40]; // +158264 unreferenced
    int rageQuit;          // +158304 [QL] set by game module via syscall
    int serverIdSequence;  // +158308 [QL] 7-bit server ID tracking
    int oldServerTime;     // +158312 [QL] map_restart time adjustment
    int _padding;          // +158316
    uint64_t steam_id;     // +158320 [QL]
} client_t;                // 158,328 bytes (x64)

/*
 * The code indexes on these strides: svs->clients[i], level->clients[i], cl - svs->clients.
 * A wrong size shifts every element past index 0, and scoreboard.c writes through those.
 */
_Static_assert(sizeof(client_t) == 158328, "client_t must match qzeroded.x64 build 1069");

/*
 * Offsets as well as sizes, for every client_t field the codebase dereferences. Sizes alone
 * do not catch a field being moved within the struct. level_locals_t went wrong that way.
 * Each figure below is a literal displacement out of qzeroded.x64 build 1069:
 *
 *   SV_SendClientMessages   ADD RBX, 0x26a78          sizeof(client_t)      158328
 *   SV_DropClient           CMP [RDI], 1              state                      0
 *                           MOV RAX, [RDI + 0x10840]  gentity              0x10840
 *   SV_AddServerCommand     MOV EAX, [RDI + 0x10404]  reliableSequence     0x10404
 *                           SUB EDX, [RDI + 0x10408]  reliableAcknowledge  0x10408
 *   SV_SendClientGameState  MOV [RBP + 0x10414], EAX  gamestateMessageNum  0x10414
 *                           MOV EAX, [RBP + 0x16a0c]  netchan.outgoingSequence
 *                           LEA RBX, [RDI + 0x10848]  name                 0x10848
 *   SV_SendMessageToClient  MOV [R12 + 0x11b58], EDX  frames[0].messageSize
 *                           MOV EDX, [RDI + 0x14]     msg_t.cursize             20
 */
_Static_assert(offsetof(client_t, state) == 0, "client_t.state moved");
_Static_assert(offsetof(client_t, reliableSequence) == 0x10404, "client_t.reliableSequence moved; the reliable guard tracks it");
_Static_assert(offsetof(client_t, reliableAcknowledge) == 0x10408, "client_t.reliableAcknowledge moved; the reliable guard tracks it");
_Static_assert(offsetof(client_t, gamestateMessageNum) == 0x10414, "client_t.gamestateMessageNum moved");
_Static_assert(offsetof(client_t, gentity) == 0x10840, "client_t.gentity moved");
_Static_assert(offsetof(client_t, name) == 0x10848, "client_t.name moved");
_Static_assert(offsetof(client_t, netchan) + offsetof(netchan_t, outgoingSequence) == 0x16a0c,
               "client_t.netchan.outgoingSequence moved; the demo writer keys off it");
_Static_assert(offsetof(client_t, frames) + offsetof(clientSnapshot_t, messageSize) == 0x11b58,
               "client_t.frames layout moved");

// challenge_t - 696 bytes (0x2B8 stride). Verified from qzeroded.x64 build 1069.
// [QL] adds Steam authentication fields after the Q3 base fields.
typedef struct {
    netadr_t adr;         // +0    (20 bytes)
    int challenge;        // +20
    int time;             // +24   time the last packet was sent to the authorize server
    int pingTime;         // +28   time the challenge response was sent to client
    int firstTime;        // +32   time the adr was first used, for authorize timeout checks
    qboolean connected;   // +36
    uint64_t steamKey;    // +40   [QL] the client's SteamID64
    byte authToken[512];  // +48   [QL] Steam authentication token
    int authTokenLen;     // +560  [QL] length of authToken
    char wasRefused[132]; // +564  [QL] refusal reason string
} challenge_t;            // 696 bytes

// serverStatic_t. Cleared only when the game dll changes.
// Verified from qzeroded.x64 build 1069.
typedef struct {
    qboolean initialized;                   // +0    sv_init has completed
    int time;                               // +4    will be strictly increasing across level changes
    int snapFlagServerBit;                  // +8    ^= SNAPFLAG_SERVERCOUNT every SV_SpawnServer()
    int _padding;                           // +12
    client_t* clients;                      // +16   [sv_maxclients->integer]
    int numSnapshotEntities;                // +24   sv_maxclients->integer*PACKET_BACKUP*MAX_PACKET_ENTITIES
    int nextSnapshotEntities;               // +28   next snapshotEntities to use
    entityState_t* snapshotEntities;        // +32   [numSnapshotEntities]
    challenge_t challenges[MAX_CHALLENGES]; // +40   (1024 * 696 = 712,704 bytes)
    netadr_t redirectAddress;               // +712744
    int _unknown;                           // +712764 [QL] read and set by SV_DirectConnect
    void* factory;                          // +712768 [QL] the current factory
} serverStatic_t;

/*
 * svs is a global at 0x1472280 in qzeroded.x64 build 1069. SV_SendClientMessages reads
 * svs.time as an absolute at 0x1472284 and svs.clients at 0x1472290, and SV_DropClient
 * walks the challenges array from 0x14722a8 with a 0x2b8 stride.
 */
_Static_assert(sizeof(challenge_t) == 696, "challenge_t must match qzeroded.x64 build 1069");
_Static_assert(offsetof(serverStatic_t, time) == 4, "serverStatic_t.time moved");
_Static_assert(offsetof(serverStatic_t, clients) == 16, "serverStatic_t.clients moved; every client lookup goes through it");
_Static_assert(offsetof(serverStatic_t, challenges) == 40, "serverStatic_t.challenges moved");
_Static_assert(sizeof(serverStatic_t) == 0xae048, "SV_Shutdown clears 0xae048 bytes of svs");

typedef struct svEntity_s {
    struct worldSector_s* worldSector;
    struct svEntity_s* nextEntityInWorldSector;

    entityState_t baseline; // for delta compression of initial sighting
    int numClusters;        // if -1, use headnode instead
    int clusternums[MAX_ENT_CLUSTERS];
    int lastCluster; // if all the clusters don't fit in clusternums
    int areanum, areanum2;
    int snapshotCounter; // used to prevent double adding from portal views
} svEntity_t;

typedef struct worldSector_s {
    int axis; // -1 = leaf node
    float dist;
    struct worldSector_s* children[2];
    svEntity_t* entities;
} worldSector_t;

typedef enum {
    SS_DEAD,    // no map loaded
    SS_LOADING, // spawning level entities
    SS_GAME     // actively running
} serverState_t;

typedef struct {
    serverState_t state;
    qboolean restarting;   // if true, send configstring changes during SS_LOADING
    int serverId;          // changes each server start
    int restartedServerId; // serverId before a map_restart
    int checksumFeed;      // the feed key that we use to compute the pure checksum strings
    // https://zerowing.idsoftware.com/bugzilla/show_bug.cgi?id=475
    // the serverId associated with the current checksumFeed (always <= serverId)
    int checksumFeedServerId;
    int snapshotCounter; // incremented for each snapshot built
    int timeResidual;    // <= 1000 / sv_frame->value
    int nextFrameTime;   // when time > nextFrameTime, process world
    struct cmodel_s* models[MAX_MODELS];
    char* configstrings[MAX_CONFIGSTRINGS];
    svEntity_t svEntities[MAX_GENTITIES];

    char* entityParsePoint; // used during game VM init

    // the game virtual machine will update these on init and changes
    sharedEntity_t* gentities;
    int gentitySize;
    int num_entities; // current number, <= MAX_GENTITIES

    playerState_t* gameClients;
    int gameClientSize; // will be > sizeof(playerState_t) due to game private data

    int restartTime;
    int time; // the level clock
} server_t;

/*
 * sv is a global at 0x15202e0 in qzeroded.x64 build 1069, derived from SV_GetConfigstring's read
 * of sv.configstrings (see OFFSET_PP_SV_CONFIGSTRINGS). Get that member's offset wrong and the
 * whole struct is placed wrong. The layout is stock Q3 and Ghidra confirms it in 1069:
 * SV_SetConfigstring compares sv.state at 0x15202e0 against SS_GAME and reads sv.restarting at
 * 0x15202e4.
 */
_Static_assert(offsetof(server_t, state) == 0, "server_t.state moved");
_Static_assert(offsetof(server_t, restarting) == 4, "server_t.restarting moved");
_Static_assert(offsetof(server_t, configstrings) == 2088,
               "server_t.configstrings moved; sv itself is derived by subtracting this");
_Static_assert(offsetof(server_t, restartTime) == 354380, "server_t.restartTime moved");
_Static_assert(offsetof(server_t, time) == 354384, "server_t.time moved");
_Static_assert(sizeof(server_t) == 354392,
               "server_t must match qzeroded.x64 build 1069, where SV_ClearServer clears 0x56858 bytes");

#endif /* SERVER_H */
