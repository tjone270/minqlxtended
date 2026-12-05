/*
Copyright (C) 1997-2001 id Software, Inc.
Copyright (C) 2015 Mino <mino@minomino.org>
Copyright (C) 2026 alexeytihomirov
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

#ifndef PROTOCOL_H
#define PROTOCOL_H

#include "shared.h"

/*
 * The network layer as the server and its demos use it: Q3's qcommon.h, with QL's 32 KB messages
 * and protocol 91.
 */

#define MAX_MSGLEN 32768         // [QL] Q3 was 16384
#define MAX_RELIABLE_COMMANDS 64 // max string commands buffered for restransmit
#define PACKET_BACKUP 32         // number of old messages that must be kept on client and
                                 // server for delta compression and ping estimation
#define PACKET_MASK (PACKET_BACKUP - 1)
#define PROTOCOL_VERSION 91 // [QL] Q3 was 68

// Server-to-client message opcodes.
enum svc_ops_e {
    svc_bad,
    svc_nop,
    svc_gamestate,
    svc_configstring,  // [short] [string] only in gamestate messages
    svc_baseline,      // only in gamestate messages
    svc_serverCommand, // [string] to be executed by client game module
    svc_download,      // [short] size [size bytes]
    svc_snapshot,
    svc_EOF
};

typedef struct {
    qboolean overflowed; // +0x00  set when a write/read overflows the buffer
    qboolean oob;        // +0x04  out-of-band: raw bytes instead of Huffman-coded
    byte* data;          // +0x08
    int maxsize;         // +0x10
    int cursize;         // +0x14
    int readcount;       // +0x18
    int bit;             // +0x1c  bit position for bitwise reads/writes
} msg_t;                 // 0x20 bytes

// msg_t.cursize and .data are what the demo tap copies out of every outgoing message.
_Static_assert(sizeof(msg_t) == 32, "msg_t must match qzeroded.x64 build 1069");
_Static_assert(offsetof(msg_t, data) == 8, "msg_t.data moved; the demo tap reads it");
_Static_assert(offsetof(msg_t, cursize) == 20, "msg_t.cursize moved; the demo tap reads it");

typedef enum {
    NS_CLIENT,
    NS_SERVER
} netsrc_t;

typedef enum {
    NA_BOT,
    NA_BAD, // an address lookup failed
    NA_LOOPBACK,
    NA_BROADCAST,
    NA_IP,
    NA_IPX,
    NA_BROADCAST_IPX
} netadrtype_t;

typedef struct {
    netadrtype_t type;

    byte ip[4];
    byte ipx[10];

    unsigned short port;
} netadr_t;
_Static_assert(sizeof(netadr_t) == 20, "netadr_t must match qzeroded.x64 build 1069");

// netchan_t - 65,596 bytes. Verified from qzeroded.x64 build 1069.
typedef struct {
    netsrc_t sock; // +0

    int dropped; // +4   between last packet and previous

    netadr_t remoteAddress; // +8   (20 bytes)
    int qport;              // +28  qport value to write when transmitting

    // sequencing variables
    int incomingSequence; // +32
    int outgoingSequence; // +36

    // incoming fragment assembly buffer
    int fragmentSequence;            // +40
    int fragmentLength;              // +44
    byte fragmentBuffer[MAX_MSGLEN]; // +48   (32768 bytes)

    // outgoing fragment buffer
    // we need to space out the sending of large fragmented messages
    qboolean unsentFragments;      // +32816
    int unsentFragmentStart;       // +32820
    int unsentLength;              // +32824
    byte unsentBuffer[MAX_MSGLEN]; // +32828 (32768 bytes)
} netchan_t;                       // 65,596 bytes
_Static_assert(sizeof(netchan_t) == 65596, "netchan_t must match qzeroded.x64 build 1069");

/*
 * The protocol 91 codec in msg.c and huffman.c, which reads and writes .dm_91 demos. Its states are
 * the ones a client decodes, from id Tech 3's q_shared.h plus the Quake Live fields in wolfcamql's.
 * msg.c reads and writes each member its field tables list as a 32-bit int or float at its offset,
 * so those members have to stay 4 bytes. qzeroded exports its own MSG_* and Huff_*, hence the
 * DemoMsg_, DemoHuff_ and demo_ names.
 */

typedef struct {
    int trType;
    int trTime;
    int trDuration;
    vec3_t trBase;
    vec3_t trDelta;
    int gravity; // [QL]
} demo_trajectory_t;

typedef struct {
    int number;
    int eType;
    int eFlags;

    demo_trajectory_t pos;
    demo_trajectory_t apos;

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
    int weapon;
    int legsAnim;
    int torsoAnim;

    int generic1;

    // Quake Live protocol 90
    int jumpTime;
    int doubleJumped;

    // Quake Live protocol 91
    int health;
    int armor;
    int location;
} demo_entityState_t;

typedef struct {
    int commandTime;
    int pm_type;
    int bobCycle;
    int pm_flags;
    int pm_time;

    vec3_t origin;
    vec3_t velocity;
    int weaponTime;
    int gravity;
    int speed;
    int delta_angles[3];

    int groundEntityNum;

    int legsTimer;
    int legsAnim;

    int torsoTimer;
    int torsoAnim;

    int movementDir;

    vec3_t grapplePoint;

    int eFlags;

    int eventSequence;
    int events[MAX_PS_EVENTS];
    int eventParms[MAX_PS_EVENTS];

    int externalEvent;
    int externalEventParm;
    int externalEventTime;

    int clientNum;
    int weapon;
    int weaponstate;

    vec3_t viewangles;
    int viewheight;

    int damageEvent;
    int damageYaw;
    int damagePitch;
    int damageCount;

    int stats[MAX_STATS];
    int persistant[MAX_PERSISTANT];
    int powerups[MAX_POWERUPS];
    int ammo[MAX_WEAPONS];

    int generic1;
    int loopSound;
    int jumppad_ent;

    // Quake Live protocol 90
    int doubleJumped;
    int jumpTime;

    // Quake Live protocol 91
    int crouchTime;
    int crouchSlideTime;
    int location;
    int fov;
    int forwardmove; // a char in the engine, sent as 8 bits
    int rightmove;
    int upmove;
    int weaponPrimary;
} demo_playerState_t;

typedef struct {
    int overflowed;  // a write ran past maxsize, and the buffer is junk
    int readOverrun; // a read ran past cursize
    byte* data;
    int maxsize;
    int cursize;
    int readcount;
    int bit; // the bit cursor, for reads and writes
} demo_msg_t;

void DemoMsg_Init(demo_msg_t* buf, byte* data, int length);
void DemoMsg_BeginReading(demo_msg_t* msg);

int DemoMsg_ReadBits(demo_msg_t* msg, int bits);
int DemoMsg_ReadByte(demo_msg_t* msg);
int DemoMsg_ReadShort(demo_msg_t* msg);
int DemoMsg_ReadLong(demo_msg_t* msg);
void DemoMsg_ReadData(demo_msg_t* msg, void* data, int len);
// Both return a per-thread static buffer, good until the next call on that thread, as with
// id Tech 3's MSG_ReadString.
const char* DemoMsg_ReadString(demo_msg_t* msg);
const char* DemoMsg_ReadBigString(demo_msg_t* msg);

void DemoMsg_ReadDeltaEntity(demo_msg_t* msg, const demo_entityState_t* from, demo_entityState_t* to, int number);
void DemoMsg_ReadDeltaPlayerstate(demo_msg_t* msg, const demo_playerState_t* from, demo_playerState_t* to);

void DemoMsg_WriteBits(demo_msg_t* msg, int value, int bits);
void DemoMsg_WriteByte(demo_msg_t* msg, int c);
void DemoMsg_WriteShort(demo_msg_t* msg, int c);
void DemoMsg_WriteLong(demo_msg_t* msg, int c);
void DemoMsg_WriteData(demo_msg_t* msg, const void* data, int length);
void DemoMsg_WriteString(demo_msg_t* msg, const char* s);
void DemoMsg_WriteBigString(demo_msg_t* msg, const char* s);

// force writes the entity even when nothing changed, as a gamestate baseline needs. A NULL to
// writes a removal.
void DemoMsg_WriteDeltaEntity(demo_msg_t* msg, const demo_entityState_t* from, const demo_entityState_t* to, int force);
// A NULL from deltas against an all-zero playerstate, which writes a full one.
void DemoMsg_WriteDeltaPlayerstate(demo_msg_t* msg, const demo_playerState_t* from, const demo_playerState_t* to);

// The static Huffman code every .dm_91 message is coded with. DemoHuff_Init builds the tree on
// first use. It's thread-safe and idempotent, so every entry point calls it.
void DemoHuff_Init(void);

// Decodes the symbol at bit *offset and moves *offset past it. Out of input, it returns 0 and sets
// *offset to maxoffset + 1, which the message layer reads as a truncated block.
int DemoHuff_DecodeByte(const byte* fin, int* offset, int maxoffset);

// Encodes ch at bit *offset and moves *offset past it. Past maxoffset it leaves *offset at
// maxoffset + 1, and the message layer turns that into an overflow.
void DemoHuff_EncodeByte(int ch, byte* fout, int* offset, int maxoffset);

#endif /* PROTOCOL_H */
