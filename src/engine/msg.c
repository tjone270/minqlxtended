/*
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2026 alexeytihomirov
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

#include <stddef.h>
#include <string.h>

#include "protocol.h"

/*
 * id Tech 3's qcommon/msg.c for .dm_91 demos: the Huffman-coded path only, since a demo holds no
 * out-of-band messages, plus the protocol 91 delta coders. A read out of range sets
 * msg->readOverrun and carries on, since a crashed server can leave a file cut off mid-block.
 * Change the read and write halves together, or re-encoded messages stop decoding.
 */

#define FLOAT_INT_BITS 13
#define FLOAT_INT_BIAS (1 << (FLOAT_INT_BITS - 1))

typedef struct {
    const char* name;
    int offset;
    int bits; // 0 for a float, and sign-extended on read when negative
} msg_netField_t;

// The protocol 91 delta field tables, from wolfcamql's qcommon/msg.c. Field i is bit i of a delta
// record, so a reordered table still builds and corrupts every demo. Both match qzeroded's, at
// 0x50c840 for entities and 0x50c4a0 for players, 58 entries each.
#define ESF(x, b) {#x, (int)offsetof(demo_entityState_t, x), b}
#define PSF(x, b) {#x, (int)offsetof(demo_playerState_t, x), b}

static const msg_netField_t msg_entity_state_fields[] = {
    ESF(pos.trTime, 32),
    ESF(pos.trBase[0], 0),
    ESF(pos.trBase[1], 0),
    ESF(pos.trDelta[0], 0),
    ESF(pos.trDelta[1], 0),
    ESF(pos.trBase[2], 0),
    ESF(apos.trBase[1], 0),
    ESF(pos.trDelta[2], 0),
    ESF(apos.trBase[0], 0),
    ESF(pos.gravity, 32),
    ESF(event, 10),
    ESF(angles2[1], 0),
    ESF(eType, 8),
    ESF(torsoAnim, 8),
    ESF(eventParm, 8),
    ESF(legsAnim, 8),
    ESF(groundEntityNum, GENTITYNUM_BITS),
    ESF(pos.trType, 8),
    ESF(eFlags, 19),
    ESF(otherEntityNum, GENTITYNUM_BITS),
    ESF(weapon, 8),
    ESF(clientNum, 8),
    ESF(angles[1], 0),
    ESF(pos.trDuration, 32),
    ESF(apos.trType, 8),
    ESF(origin[0], 0),
    ESF(origin[1], 0),
    ESF(origin[2], 0),
    ESF(solid, 24),
    ESF(powerups, MAX_POWERUPS),
    ESF(modelindex, 8),
    ESF(otherEntityNum2, GENTITYNUM_BITS),
    ESF(loopSound, 8),
    ESF(generic1, 8),
    ESF(origin2[2], 0),
    ESF(origin2[0], 0),
    ESF(origin2[1], 0),
    ESF(modelindex2, 8),
    ESF(angles[0], 0),
    ESF(time, 32),
    ESF(apos.trTime, 32),
    ESF(apos.trDuration, 32),
    ESF(apos.trBase[2], 0),
    ESF(apos.trDelta[0], 0),
    ESF(apos.trDelta[1], 0),
    ESF(apos.trDelta[2], 0),
    ESF(apos.gravity, 32),
    ESF(time2, 32),
    ESF(angles[2], 0),
    ESF(angles2[0], 0),
    ESF(angles2[2], 0),
    ESF(constantLight, 32),
    ESF(frame, 16),
    ESF(jumpTime, 32),    // Quake Live protocol 90
    ESF(doubleJumped, 1), // Quake Live protocol 90
    ESF(health, 16),      // Quake Live protocol 91
    ESF(armor, 16),       // Quake Live protocol 91
    ESF(location, 8)      // Quake Live protocol 91
};

static const int msg_entity_state_field_count = (int)(sizeof(msg_entity_state_fields) / sizeof(msg_entity_state_fields[0]));

static const msg_netField_t msg_player_state_fields[] = {
    PSF(commandTime, 32),
    PSF(origin[0], 0),
    PSF(origin[1], 0),
    PSF(bobCycle, 8),
    PSF(velocity[0], 0),
    PSF(velocity[1], 0),
    PSF(viewangles[1], 0),
    PSF(viewangles[0], 0),
    PSF(weaponTime, -16),
    PSF(origin[2], 0),
    PSF(velocity[2], 0),
    PSF(legsTimer, 8),
    PSF(pm_time, -16),
    PSF(eventSequence, 16),
    PSF(torsoAnim, 8),
    PSF(movementDir, 4),
    PSF(events[0], 8),
    PSF(legsAnim, 8),
    PSF(events[1], 8),
    PSF(pm_flags, 24),
    PSF(groundEntityNum, GENTITYNUM_BITS),
    PSF(weaponstate, 4),
    PSF(eFlags, 16),
    PSF(externalEvent, 10),
    PSF(gravity, 16),
    PSF(speed, 16),
    PSF(delta_angles[1], 16),
    PSF(externalEventParm, 8),
    PSF(viewheight, -8),
    PSF(damageEvent, 8),
    PSF(damageYaw, 8),
    PSF(damagePitch, 8),
    PSF(damageCount, 8),
    PSF(generic1, 8),
    PSF(pm_type, 8),
    PSF(delta_angles[0], 16),
    PSF(delta_angles[2], 16),
    PSF(torsoTimer, 12),
    PSF(eventParms[0], 8),
    PSF(eventParms[1], 8),
    PSF(clientNum, 8),
    PSF(weapon, 5),
    PSF(weaponPrimary, 8),
    PSF(viewangles[2], 0),
    PSF(grapplePoint[0], 0),
    PSF(grapplePoint[1], 0),
    PSF(grapplePoint[2], 0),
    PSF(jumppad_ent, 10),
    PSF(loopSound, 16),
    PSF(jumpTime, 32),        // Quake Live protocol 90
    PSF(doubleJumped, 1),     // Quake Live protocol 90
    PSF(crouchTime, 32),      // Quake Live protocol 91
    PSF(crouchSlideTime, 32), // Quake Live protocol 91
    PSF(location, 8),         // Quake Live protocol 91
    PSF(fov, 8),              // Quake Live protocol 91
    PSF(forwardmove, 8),      // Quake Live protocol 91
    PSF(rightmove, 8),        // Quake Live protocol 91
    PSF(upmove, 8)            // Quake Live protocol 91
};

static const int msg_player_state_field_count = (int)(sizeof(msg_player_state_fields) / sizeof(msg_player_state_fields[0]));

#undef ESF
#undef PSF

void DemoMsg_Init(demo_msg_t* buf, byte* data, int length) {
    DemoHuff_Init();
    memset(buf, 0, sizeof(*buf));
    buf->data    = data;
    buf->maxsize = length;
}

void DemoMsg_BeginReading(demo_msg_t* msg) {
    msg->readcount   = 0;
    msg->bit         = 0;
    msg->readOverrun = 0;
}

int DemoMsg_ReadBits(demo_msg_t* msg, int bits) {
    int value = 0;
    int get;
    int sgn;
    int i, nbits;

    if (msg->readcount > msg->cursize) {
        return 0;
    }

    if (bits < 0) {
        bits = -bits;
        sgn  = 1;
    } else {
        sgn = 0;
    }

    nbits = 0;
    if (bits & 7) {
        nbits = bits & 7;
        if (msg->bit + nbits > msg->cursize << 3) {
            msg->readcount   = msg->cursize + 1;
            msg->readOverrun = 1;
            return 0;
        }
        // huff_get_bit from huffman.c, inlined. This runs for every delta field's "changed" bit,
        // the parser's hottest loop.
        for (i = 0; i < nbits; i++) {
            value |= (((msg->data[msg->bit >> 3] >> (msg->bit & 7)) & 1) << i);
            msg->bit++;
        }
        bits = bits - nbits;
    }
    if (bits) {
        for (i = 0; i < bits; i += 8) {
            get   = DemoHuff_DecodeByte(msg->data, &msg->bit, msg->cursize << 3);
            value = (int)((unsigned)value | ((unsigned)get << (i + nbits)));

            if (msg->bit > msg->cursize << 3) {
                msg->readcount   = msg->cursize + 1;
                msg->readOverrun = 1;
                return 0;
            }
        }
    }
    msg->readcount = (msg->bit >> 3) + 1;

    if (sgn && bits > 0 && bits < 32) {
        if (value & (1 << (bits - 1))) {
            value |= -1 ^ ((1 << bits) - 1);
        }
    }

    return value;
}

// Returns -1 past the end, so the string readers can spot a truncated message.
// A real 0xFF byte comes back as 255.
static int msg_read_byte_raw(demo_msg_t* msg) {
    int c = (unsigned char)DemoMsg_ReadBits(msg, 8);
    if (msg->readcount > msg->cursize) {
        return -1;
    }
    return c;
}

int DemoMsg_ReadByte(demo_msg_t* msg) {
    return msg_read_byte_raw(msg);
}

int DemoMsg_ReadShort(demo_msg_t* msg) {
    int c = (short)DemoMsg_ReadBits(msg, 16);
    if (msg->readcount > msg->cursize) {
        return -1;
    }
    return c;
}

int DemoMsg_ReadLong(demo_msg_t* msg) {
    int c = DemoMsg_ReadBits(msg, 32);
    if (msg->readcount > msg->cursize) {
        return -1;
    }
    return c;
}

void DemoMsg_ReadData(demo_msg_t* msg, void* data, int len) {
    for (int i = 0; i < len; i++) {
        ((byte*)data)[i] = (byte)DemoMsg_ReadByte(msg);
    }
}

static const char* msg_read_string_common(demo_msg_t* msg, char* string, int size) {
    int l = 0;
    for (;;) {
        int c = msg_read_byte_raw(msg);
        if (c == -1 || c == 0) {
            break;
        }
        // QL's MSG_ReadString turns '%' into '.' and keeps bytes over 127, so a re-encoded
        // gamestate matches what a real client builds.
        if (c == '%') {
            c = '.';
        }
        // QL's reader stops after size - 1 characters without reading the next byte. Only a
        // string longer than the engine sends tells the two apart.
        if (l >= size - 1) {
            break;
        }
        string[l++] = (char)c;
    }
    string[l] = '\0';
    return string;
}

const char* DemoMsg_ReadString(demo_msg_t* msg) {
    static _Thread_local char string[MAX_STRING_CHARS];
    return msg_read_string_common(msg, string, (int)sizeof(string));
}

const char* DemoMsg_ReadBigString(demo_msg_t* msg) {
    static _Thread_local char string[BIG_INFO_STRING];
    return msg_read_string_common(msg, string, (int)sizeof(string));
}

void DemoMsg_ReadDeltaEntity(demo_msg_t* msg, const demo_entityState_t* from, demo_entityState_t* to, int number) {
    static const demo_entityState_t null_state;
    const msg_netField_t* field;
    int i, lc, trunc;
    const int num_fields = msg_entity_state_field_count;

    if (number < 0 || number >= MAX_GENTITIES) {
        msg->readOverrun = 1;
        return;
    }
    if (from == NULL) {
        from = &null_state;
    }

    // check for a remove
    if (DemoMsg_ReadBits(msg, 1) == 1) {
        memset(to, 0, sizeof(*to));
        to->number = ENTITYNUM_NONE;
        return;
    }

    // check for no delta
    if (DemoMsg_ReadBits(msg, 1) == 0) {
        *to        = *from;
        to->number = number;
        return;
    }

    lc = DemoMsg_ReadByte(msg);
    if (lc > num_fields || lc < 0) {
        msg->readOverrun = 1;
        *to              = *from;
        to->number       = number;
        return;
    }

    to->number = number;

    field = msg_entity_state_fields;
    for (i = 0; i < lc; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        int* to_f         = (int*)((byte*)to + field->offset);

        if (!DemoMsg_ReadBits(msg, 1)) {
            *to_f = *from_f; // no change
            continue;
        }
        if (field->bits == 0) {
            // float
            if (DemoMsg_ReadBits(msg, 1) == 0) {
                *(float*)to_f = 0.0f;
            } else if (DemoMsg_ReadBits(msg, 1) == 0) {
                trunc = DemoMsg_ReadBits(msg, FLOAT_INT_BITS);
                trunc -= FLOAT_INT_BIAS;
                *(float*)to_f = (float)trunc;
            } else {
                *to_f = DemoMsg_ReadBits(msg, 32);
            }
        } else {
            if (DemoMsg_ReadBits(msg, 1) == 0) {
                *to_f = 0;
            } else {
                *to_f = DemoMsg_ReadBits(msg, field->bits);
            }
        }
    }

    field = &msg_entity_state_fields[lc];
    for (i = lc; i < num_fields; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        int* to_f         = (int*)((byte*)to + field->offset);
        *to_f             = *from_f;
    }
}

void DemoMsg_ReadDeltaPlayerstate(demo_msg_t* msg, const demo_playerState_t* from, demo_playerState_t* to) {
    static const demo_playerState_t null_state;
    const msg_netField_t* field;
    int i, lc, bits, trunc;
    const int num_fields = msg_player_state_field_count;

    if (from == NULL) {
        from = &null_state;
    }
    *to = *from;

    lc = DemoMsg_ReadByte(msg);
    if (lc > num_fields || lc < 0) {
        msg->readOverrun = 1;
        return;
    }

    field = msg_player_state_fields;
    for (i = 0; i < lc; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        int* to_f         = (int*)((byte*)to + field->offset);

        if (!DemoMsg_ReadBits(msg, 1)) {
            *to_f = *from_f; // no change
            continue;
        }
        if (field->bits == 0) {
            // float, with no "exactly zero" bit for playerstates
            if (DemoMsg_ReadBits(msg, 1) == 0) {
                trunc = DemoMsg_ReadBits(msg, FLOAT_INT_BITS);
                trunc -= FLOAT_INT_BIAS;
                *(float*)to_f = (float)trunc;
            } else {
                *to_f = DemoMsg_ReadBits(msg, 32);
            }
        } else {
            *to_f = DemoMsg_ReadBits(msg, field->bits);
        }
    }

    field = &msg_player_state_fields[lc];
    for (i = lc; i < num_fields; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        int* to_f         = (int*)((byte*)to + field->offset);
        *to_f             = *from_f;
    }

    // the arrays
    if (DemoMsg_ReadBits(msg, 1)) {
        if (DemoMsg_ReadBits(msg, 1)) {
            bits = DemoMsg_ReadBits(msg, MAX_STATS);
            for (i = 0; i < MAX_STATS; i++) {
                if (bits & (1 << i)) {
                    to->stats[i] = DemoMsg_ReadShort(msg);
                }
            }
        }
        if (DemoMsg_ReadBits(msg, 1)) {
            bits = DemoMsg_ReadBits(msg, MAX_PERSISTANT);
            for (i = 0; i < MAX_PERSISTANT; i++) {
                if (bits & (1 << i)) {
                    to->persistant[i] = DemoMsg_ReadShort(msg);
                }
            }
        }
        if (DemoMsg_ReadBits(msg, 1)) {
            bits = DemoMsg_ReadBits(msg, MAX_WEAPONS);
            for (i = 0; i < MAX_WEAPONS; i++) {
                if (bits & (1 << i)) {
                    to->ammo[i] = DemoMsg_ReadShort(msg);
                }
            }
        }
        if (DemoMsg_ReadBits(msg, 1)) {
            bits = DemoMsg_ReadBits(msg, MAX_POWERUPS);
            for (i = 0; i < MAX_POWERUPS; i++) {
                if (bits & (1 << i)) {
                    to->powerups[i] = DemoMsg_ReadLong(msg);
                }
            }
        }
    }
}

void DemoMsg_WriteBits(demo_msg_t* msg, int value, int bits) {
    int i;

    if (msg->overflowed) {
        return;
    }
    if (bits == 0 || bits < -31 || bits > 32) {
        msg->overflowed = 1;
        return;
    }
    if (bits < 0) {
        bits = -bits;
    }

    value &= (int)(0xffffffffu >> (32 - bits));

    if (bits & 7) {
        int nbits = bits & 7;
        if (msg->bit + nbits >= msg->maxsize << 3) {
            msg->overflowed = 1;
            return;
        }
        // huff_add_bit from huffman.c, inlined like the read above. A byte is zeroed when this
        // write starts it.
        for (i = 0; i < nbits; i++) {
            const int byte_index = msg->bit >> 3;
            if ((msg->bit & 7) == 0) {
                msg->data[byte_index] = 0;
            }
            msg->data[byte_index] |= (byte)((value & 1) << (msg->bit & 7));
            msg->bit++;
            value = (int)((unsigned)value >> 1);
        }
        bits = bits - nbits;
    }
    if (bits) {
        for (i = 0; i < bits; i += 8) {
            DemoHuff_EncodeByte((value & 0xff), msg->data, &msg->bit, msg->maxsize << 3);
            value = (int)((unsigned)value >> 8);

            if (msg->bit >= msg->maxsize << 3) {
                msg->overflowed = 1;
                return;
            }
        }
    }
    msg->cursize = (msg->bit >> 3) + 1;
}

void DemoMsg_WriteByte(demo_msg_t* msg, int c) {
    DemoMsg_WriteBits(msg, c & 0xff, 8);
}

void DemoMsg_WriteShort(demo_msg_t* msg, int c) {
    DemoMsg_WriteBits(msg, c & 0xffff, 16);
}

void DemoMsg_WriteLong(demo_msg_t* msg, int c) {
    DemoMsg_WriteBits(msg, c, 32);
}

void DemoMsg_WriteData(demo_msg_t* msg, const void* data, int length) {
    for (int i = 0; i < length; i++) {
        DemoMsg_WriteByte(msg, ((const byte*)data)[i]);
    }
}

static void msg_write_string_common(demo_msg_t* msg, const char* s, char* scratch, int size) {
    int l, i;

    if (!s) {
        DemoMsg_WriteData(msg, "", 1);
        return;
    }
    l = (int)strlen(s);
    if (l >= size) {
        // Too long for the protocol. The engine writes an empty string here, and so do we.
        DemoMsg_WriteData(msg, "", 1);
        return;
    }
    memcpy(scratch, s, (size_t)l);
    scratch[l] = '\0';
    for (i = 0; i < l; i++) {
        // QL's writer sends every byte as it is. Turning '%' into '.' changes nothing in a string
        // from DemoMsg_ReadString, which has already done it.
        if (scratch[i] == '%') {
            scratch[i] = '.';
        }
    }
    DemoMsg_WriteData(msg, scratch, l + 1);
}

void DemoMsg_WriteString(demo_msg_t* msg, const char* s) {
    static _Thread_local char scratch[MAX_STRING_CHARS];
    msg_write_string_common(msg, s, scratch, (int)sizeof(scratch));
}

void DemoMsg_WriteBigString(demo_msg_t* msg, const char* s) {
    static _Thread_local char scratch[BIG_INFO_STRING];
    msg_write_string_common(msg, s, scratch, (int)sizeof(scratch));
}

void DemoMsg_WriteDeltaEntity(demo_msg_t* msg, const demo_entityState_t* from, const demo_entityState_t* to, int force) {
    static const demo_entityState_t null_state;
    const msg_netField_t* field;
    int i, lc;
    const int num_fields = msg_entity_state_field_count;

    if (from == NULL) {
        from = &null_state;
    }

    // a NULL to is a delta remove message
    if (to == NULL) {
        DemoMsg_WriteBits(msg, from->number, GENTITYNUM_BITS);
        DemoMsg_WriteBits(msg, 1, 1);
        return;
    }
    if (to->number < 0 || to->number >= MAX_GENTITIES) {
        msg->overflowed = 1;
        return;
    }

    lc    = 0;
    field = msg_entity_state_fields;
    for (i = 0; i < num_fields; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        const int* to_f   = (const int*)((const byte*)to + field->offset);
        if (*from_f != *to_f) {
            lc = i + 1;
        }
    }

    if (lc == 0) {
        if (!force) {
            return; // nothing at all
        }
        DemoMsg_WriteBits(msg, to->number, GENTITYNUM_BITS);
        DemoMsg_WriteBits(msg, 0, 1); // not removed
        DemoMsg_WriteBits(msg, 0, 1); // no delta
        return;
    }

    DemoMsg_WriteBits(msg, to->number, GENTITYNUM_BITS);
    DemoMsg_WriteBits(msg, 0, 1); // not removed
    DemoMsg_WriteBits(msg, 1, 1); // we have a delta
    DemoMsg_WriteByte(msg, lc);

    field = msg_entity_state_fields;
    for (i = 0; i < lc; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        const int* to_f   = (const int*)((const byte*)to + field->offset);

        if (*from_f == *to_f) {
            DemoMsg_WriteBits(msg, 0, 1); // no change
            continue;
        }
        DemoMsg_WriteBits(msg, 1, 1); // changed

        if (field->bits == 0) {
            const float full_float = *(const float*)to_f;
            const int trunc        = (int)full_float;

            if (full_float == 0.0f) {
                DemoMsg_WriteBits(msg, 0, 1);
            } else {
                DemoMsg_WriteBits(msg, 1, 1);
                if ((float)trunc == full_float && trunc + FLOAT_INT_BIAS >= 0 &&
                    trunc + FLOAT_INT_BIAS < (1 << FLOAT_INT_BITS)) {
                    DemoMsg_WriteBits(msg, 0, 1);
                    DemoMsg_WriteBits(msg, trunc + FLOAT_INT_BIAS, FLOAT_INT_BITS);
                } else {
                    DemoMsg_WriteBits(msg, 1, 1);
                    DemoMsg_WriteBits(msg, *to_f, 32);
                }
            }
        } else {
            if (*to_f == 0) {
                DemoMsg_WriteBits(msg, 0, 1);
            } else {
                DemoMsg_WriteBits(msg, 1, 1);
                DemoMsg_WriteBits(msg, *to_f, field->bits);
            }
        }
    }
}

void DemoMsg_WriteDeltaPlayerstate(demo_msg_t* msg, const demo_playerState_t* from, const demo_playerState_t* to) {
    static const demo_playerState_t null_state;
    const msg_netField_t* field;
    int i, lc;
    int statsbits, persistantbits, ammobits, powerupbits;
    const int num_fields = msg_player_state_field_count;

    if (from == NULL) {
        from = &null_state;
    }

    lc    = 0;
    field = msg_player_state_fields;
    for (i = 0; i < num_fields; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        const int* to_f   = (const int*)((const byte*)to + field->offset);
        if (*from_f != *to_f) {
            lc = i + 1;
        }
    }

    DemoMsg_WriteByte(msg, lc);

    field = msg_player_state_fields;
    for (i = 0; i < lc; i++, field++) {
        const int* from_f = (const int*)((const byte*)from + field->offset);
        const int* to_f   = (const int*)((const byte*)to + field->offset);

        if (*from_f == *to_f) {
            DemoMsg_WriteBits(msg, 0, 1); // no change
            continue;
        }
        DemoMsg_WriteBits(msg, 1, 1); // changed

        if (field->bits == 0) {
            const float full_float = *(const float*)to_f;
            const int trunc        = (int)full_float;

            if ((float)trunc == full_float && trunc + FLOAT_INT_BIAS >= 0 &&
                trunc + FLOAT_INT_BIAS < (1 << FLOAT_INT_BITS)) {
                DemoMsg_WriteBits(msg, 0, 1);
                DemoMsg_WriteBits(msg, trunc + FLOAT_INT_BIAS, FLOAT_INT_BITS);
            } else {
                DemoMsg_WriteBits(msg, 1, 1);
                DemoMsg_WriteBits(msg, *to_f, 32);
            }
        } else {
            DemoMsg_WriteBits(msg, *to_f, field->bits);
        }
    }

    statsbits = 0;
    for (i = 0; i < MAX_STATS; i++) {
        if (to->stats[i] != from->stats[i]) {
            statsbits |= 1 << i;
        }
    }
    persistantbits = 0;
    for (i = 0; i < MAX_PERSISTANT; i++) {
        if (to->persistant[i] != from->persistant[i]) {
            persistantbits |= 1 << i;
        }
    }
    ammobits = 0;
    for (i = 0; i < MAX_WEAPONS; i++) {
        if (to->ammo[i] != from->ammo[i]) {
            ammobits |= 1 << i;
        }
    }
    powerupbits = 0;
    for (i = 0; i < MAX_POWERUPS; i++) {
        if (to->powerups[i] != from->powerups[i]) {
            powerupbits |= 1 << i;
        }
    }

    if (!statsbits && !persistantbits && !ammobits && !powerupbits) {
        DemoMsg_WriteBits(msg, 0, 1); // no change
        return;
    }
    DemoMsg_WriteBits(msg, 1, 1); // changed

    if (statsbits) {
        DemoMsg_WriteBits(msg, 1, 1);
        DemoMsg_WriteBits(msg, statsbits, MAX_STATS);
        for (i = 0; i < MAX_STATS; i++) {
            if (statsbits & (1 << i)) {
                DemoMsg_WriteShort(msg, to->stats[i]);
            }
        }
    } else {
        DemoMsg_WriteBits(msg, 0, 1);
    }

    if (persistantbits) {
        DemoMsg_WriteBits(msg, 1, 1);
        DemoMsg_WriteBits(msg, persistantbits, MAX_PERSISTANT);
        for (i = 0; i < MAX_PERSISTANT; i++) {
            if (persistantbits & (1 << i)) {
                DemoMsg_WriteShort(msg, to->persistant[i]);
            }
        }
    } else {
        DemoMsg_WriteBits(msg, 0, 1);
    }

    if (ammobits) {
        DemoMsg_WriteBits(msg, 1, 1);
        DemoMsg_WriteBits(msg, ammobits, MAX_WEAPONS);
        for (i = 0; i < MAX_WEAPONS; i++) {
            if (ammobits & (1 << i)) {
                DemoMsg_WriteShort(msg, to->ammo[i]);
            }
        }
    } else {
        DemoMsg_WriteBits(msg, 0, 1);
    }

    if (powerupbits) {
        DemoMsg_WriteBits(msg, 1, 1);
        DemoMsg_WriteBits(msg, powerupbits, MAX_POWERUPS);
        for (i = 0; i < MAX_POWERUPS; i++) {
            if (powerupbits & (1 << i)) {
                DemoMsg_WriteLong(msg, to->powerups[i]);
            }
        }
    } else {
        DemoMsg_WriteBits(msg, 0, 1);
    }
}
