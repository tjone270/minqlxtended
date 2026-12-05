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

#include <string.h>

#include "protocol.h"

/*
 * id Tech 3's adaptive Huffman coder, used the way the engine uses it for messages: the tree is
 * built once by feeding msg_hData through addRef and never updated, so the code is fixed. Every
 * .dm_91 was written with this tree, and ours has to match it bit for bit.
 */

// The tree, built once by DemoHuff_Init.

#define HMAX 256
#define NYT HMAX
#define INTERNAL_NODE (HMAX + 1)

typedef struct huff_node_s {
    struct huff_node_s *left, *right, *parent;
    struct huff_node_s *next, *prev;
    struct huff_node_s** head;
    int weight;
    int symbol;
} huff_node_t;

typedef struct {
    int blocNode;
    int blocPtrs;

    huff_node_t* tree;
    huff_node_t* lhead;
    huff_node_t* ltail;
    huff_node_t* loc[HMAX + 1];
    huff_node_t** freelist;

    huff_node_t nodeList[768];
    huff_node_t* nodePtrs[768];
} huff_tree_t;

// Lookup tables for the hot paths, filled by walking the finished tree. The decode table is
// indexed by the next HUFF_DECODE_BITS bits in read order, LSB first in each byte, and a code of
// length len fills the 2^(HUFF_DECODE_BITS - len) entries it prefixes. A zero entry is a longer
// code, which takes the tree walk. The encode table holds each symbol's code and length.

#define HUFF_DECODE_BITS 11
#define HUFF_DECODE_SIZE (1 << HUFF_DECODE_BITS)
// Room for the longest code in the tree. A longer one gets no table entry and takes the walk.
#define HUFF_MAX_CODE_BITS 32

typedef struct {
    unsigned code; // bit i of the code is the i-th bit written/read
    int len;       // 0 for a symbol missing from the tree
} huff_code_t;

// msg_hData from id Tech 3's qcommon/msg.c, the symbol frequencies the tree is built from. It
// matches qzeroded's copy at 0x50c0a0, and changing any number changes every bitstream.
// clang-format off
static const int msg_hData[256] = {
     250315,   41193,    6292,    7106,    3730,    3750,    6110,   23283,
      33317,    6950,    7838,    9714,    9257,   17259,    3949,    1778,
       8288,    1604,    1590,    1663,    1100,    1213,    1238,    1134,
       1749,    1059,    1246,    1149,    1273,    4486,    2805,    3472,
      21819,    1159,    1670,    1066,    1043,    1012,    1053,    1070,
       1726,     888,    1180,     850,     960,     780,    1752,    3296,
      10630,    4514,    5881,    2685,    4650,    3837,    2093,    1867,
       2584,    1949,    1972,     940,    1134,    1788,    1670,    1206,
       5719,    6128,    7222,    6654,    3710,    3795,    1492,    1524,
       2215,    1140,    1355,     971,    2180,    1248,    1328,    1195,
       1770,    1078,    1264,    1266,    1168,     965,    1155,    1186,
       1347,    1228,    1529,    1600,    2617,    2048,    2546,    3275,
       2410,    3585,    2504,    2800,    2675,    6146,    3663,    2840,
      14253,    3164,    2221,    1687,    3208,    2739,    3512,    4796,
       4091,    3515,    5288,    4016,    7937,    6031,    5360,    3924,
       4892,    3743,    4566,    4807,    5852,    6400,    6225,    8291,
      23243,    7838,    7073,    8935,    5437,    4483,    3641,    5256,
       5312,    5328,    5370,    3492,    2458,    1694,    1821,    2121,
       1916,    1149,    1516,    1367,    1236,    1029,    1258,    1104,
       1245,    1006,    1149,    1025,    1241,     952,    1287,     997,
       1713,    1009,    1187,     879,    1099,     929,    1078,     951,
       1656,     930,    1153,    1030,    1262,    1062,    1214,    1060,
       1621,     930,    1106,     912,    1034,     892,    1158,     990,
       1175,     850,    1121,     903,    1087,     920,    1144,    1056,
       3462,    2240,    4397,   12136,    7758,    1345,    1307,    3278,
       1950,     886,    1023,    1112,    1077,    1042,    1061,    1071,
       1484,    1001,    1096,     915,    1052,     995,    1070,     876,
       1111,     851,    1059,     805,    1112,     923,    1103,     817,
       1899,    1872,     976,     841,    1127,     956,    1159,     950,
       7791,     954,    1289,     933,    1127,    3207,    1020,     927,
       1355,     768,    1040,     745,     952,     805,    1073,     740,
       1013,     805,    1008,     796,     996,    1057,   11457,   13504
};
// clang-format on

// The bit cursor huff_add_bit, huff_get_bit and huff_send share. It's a file static as in the
// engine, and thread-local so two threads coding at once each keep their own.
static _Thread_local int huff_bloc = 0;

// Only the tree walk uses these. msg.c inlines the same steps for the sub-byte bits, which are
// too hot for a call per bit.
static void huff_add_bit(char bit, byte* fout) {
    if ((huff_bloc & 7) == 0) {
        fout[(huff_bloc >> 3)] = 0;
    }
    fout[(huff_bloc >> 3)] |= bit << (huff_bloc & 7);
    huff_bloc++;
}

static int huff_get_bit(const byte* fin) {
    int t;
    t = (fin[(huff_bloc >> 3)] >> (huff_bloc & 7)) & 0x1;
    huff_bloc++;
    return t;
}

static huff_node_t** huff_get_ppnode(huff_tree_t* huff) {
    huff_node_t** tppnode;
    if (!huff->freelist) {
        return &(huff->nodePtrs[huff->blocPtrs++]);
    }
    tppnode        = huff->freelist;
    huff->freelist = (huff_node_t**)*tppnode;
    return tppnode;
}

static void huff_free_ppnode(huff_tree_t* huff, huff_node_t** ppnode) {
    *ppnode        = (huff_node_t*)huff->freelist;
    huff->freelist = ppnode;
}

/* Swap the location of these two nodes in the tree */
static void huff_swap(huff_tree_t* huff, huff_node_t* node1, huff_node_t* node2) {
    huff_node_t *par1, *par2;

    par1 = node1->parent;
    par2 = node2->parent;

    if (par1) {
        if (par1->left == node1) {
            par1->left = node2;
        } else {
            par1->right = node2;
        }
    } else {
        huff->tree = node2;
    }

    if (par2) {
        if (par2->left == node2) {
            par2->left = node1;
        } else {
            par2->right = node1;
        }
    } else {
        huff->tree = node1;
    }

    node1->parent = par2;
    node2->parent = par1;
}

/* Swap these two nodes in the linked list (update ranks) */
static void huff_swaplist(huff_node_t* node1, huff_node_t* node2) {
    huff_node_t* par1;

    par1        = node1->next;
    node1->next = node2->next;
    node2->next = par1;

    par1        = node1->prev;
    node1->prev = node2->prev;
    node2->prev = par1;

    if (node1->next == node1) {
        node1->next = node2;
    }
    if (node2->next == node2) {
        node2->next = node1;
    }
    if (node1->next) {
        node1->next->prev = node1;
    }
    if (node2->next) {
        node2->next->prev = node2;
    }
    if (node1->prev) {
        node1->prev->next = node1;
    }
    if (node2->prev) {
        node2->prev->next = node2;
    }
}

/* Do the increments */
static void huff_increment(huff_tree_t* huff, huff_node_t* node) {
    huff_node_t* lnode;

    if (!node) {
        return;
    }

    if (node->next != NULL && node->next->weight == node->weight) {
        lnode = *node->head;
        if (lnode != node->parent) {
            huff_swap(huff, lnode, node);
        }
        huff_swaplist(lnode, node);
    }
    if (node->prev && node->prev->weight == node->weight) {
        *node->head = node->prev;
    } else {
        *node->head = NULL;
        huff_free_ppnode(huff, node->head);
    }
    node->weight++;
    if (node->next && node->next->weight == node->weight) {
        node->head = node->next->head;
    } else {
        node->head  = huff_get_ppnode(huff);
        *node->head = node;
    }
    if (node->parent) {
        huff_increment(huff, node->parent);
        if (node->prev == node->parent) {
            huff_swaplist(node, node->parent);
            if (*node->head == node) {
                *node->head = node->parent;
            }
        }
    }
}

static void huff_add_ref(huff_tree_t* huff, byte ch) {
    huff_node_t *tnode, *tnode2;
    if (huff->loc[ch] == NULL) { /* if this is the first transmission of this node */
        tnode  = &(huff->nodeList[huff->blocNode++]);
        tnode2 = &(huff->nodeList[huff->blocNode++]);

        tnode2->symbol = INTERNAL_NODE;
        tnode2->weight = 1;
        tnode2->next   = huff->lhead->next;
        if (huff->lhead->next) {
            huff->lhead->next->prev = tnode2;
            if (huff->lhead->next->weight == 1) {
                tnode2->head = huff->lhead->next->head;
            } else {
                tnode2->head  = huff_get_ppnode(huff);
                *tnode2->head = tnode2;
            }
        } else {
            tnode2->head  = huff_get_ppnode(huff);
            *tnode2->head = tnode2;
        }
        huff->lhead->next = tnode2;
        tnode2->prev      = huff->lhead;

        tnode->symbol = ch;
        tnode->weight = 1;
        tnode->next   = huff->lhead->next;
        if (huff->lhead->next) {
            huff->lhead->next->prev = tnode;
            if (huff->lhead->next->weight == 1) {
                tnode->head = huff->lhead->next->head;
            } else {
                /* this should never happen */
                tnode->head  = huff_get_ppnode(huff);
                *tnode->head = tnode2;
            }
        } else {
            /* this should never happen */
            tnode->head  = huff_get_ppnode(huff);
            *tnode->head = tnode;
        }
        huff->lhead->next = tnode;
        tnode->prev       = huff->lhead;
        tnode->left = tnode->right = NULL;

        if (huff->lhead->parent) {
            if (huff->lhead->parent->left == huff->lhead) { /* lhead is guaranteed to be the NYT */
                huff->lhead->parent->left = tnode2;
            } else {
                huff->lhead->parent->right = tnode2;
            }
        } else {
            huff->tree = tnode2;
        }

        tnode2->right = tnode;
        tnode2->left  = huff->lhead;

        tnode2->parent      = huff->lhead->parent;
        huff->lhead->parent = tnode->parent = tnode2;

        huff->loc[ch] = tnode;

        huff_increment(huff, tnode2->parent);
    } else {
        huff_increment(huff, huff->loc[ch]);
    }
}

static void huff_offset_receive(const huff_node_t* node, int* ch, const byte* fin, int* offset,
                                int maxoffset) {
    huff_bloc = *offset;
    while (node && node->symbol == INTERNAL_NODE) {
        if (huff_bloc >= maxoffset) {
            *ch     = 0;
            *offset = maxoffset + 1;
            return;
        }
        if (huff_get_bit(fin)) {
            node = node->right;
        } else {
            node = node->left;
        }
    }
    if (!node) {
        *ch = 0;
        return;
    }
    *ch     = node->symbol;
    *offset = huff_bloc;
}

/* Send the prefix code for this node */
static void huff_send(const huff_node_t* node, const huff_node_t* child, byte* fout, int maxoffset) {
    if (node->parent) {
        huff_send(node->parent, node, fout, maxoffset);
    }
    if (child) {
        if (huff_bloc >= maxoffset) {
            huff_bloc = maxoffset + 1;
            return;
        }
        if (node->right == child) {
            huff_add_bit(1, fout);
        } else {
            huff_add_bit(0, fout);
        }
    }
}

static void huff_offset_transmit(const huff_tree_t* huff, int ch, byte* fout, int* offset,
                                 int maxoffset) {
    if (ch < 0 || ch > HMAX || huff->loc[ch] == NULL) {
        // Unreachable with the static tree, where all 256 symbols have a non-zero count in
        // msg_hData.
        return;
    }
    huff_bloc = *offset;
    huff_send(huff->loc[ch], NULL, fout, maxoffset);
    *offset = huff_bloc;
}

static huff_tree_t huff_tree;
static unsigned short huff_decode_lut[HUFF_DECODE_SIZE]; // (symbol << 4) | length, 0 = miss
static huff_code_t huff_encode_table[HMAX + 1];
static int huff_ready = 0;

// Walks the finished tree and records the path to every leaf, root first, in the order huff_send
// writes and huff_get_bit reads. Bit i of `code` is the i-th bit on the wire. Fills both tables.
static void huff_build_tables(const huff_node_t* node, unsigned code, int len) {
    if (node == NULL) {
        return;
    }
    if (node->symbol != INTERNAL_NODE) {
        if (node->symbol >= 0 && node->symbol <= HMAX && len > 0 && len <= HUFF_MAX_CODE_BITS) {
            huff_encode_table[node->symbol].code = code;
            huff_encode_table[node->symbol].len  = len;

            if (len <= HUFF_DECODE_BITS) {
                // Every window that starts with this code decodes to this symbol. The bits after
                // it belong to the next symbol.
                const unsigned step = 1u << len;
                for (unsigned i = code; i < HUFF_DECODE_SIZE; i += step) {
                    huff_decode_lut[i] = (unsigned short)((node->symbol << 4) | len);
                }
            }
        }
        return;
    }
    if (len < HUFF_MAX_CODE_BITS) {
        huff_build_tables(node->left, code, len + 1);
        huff_build_tables(node->right, code | (1u << len), len + 1);
    }
}

// Huff_Init's setup for our one tree: just the NYT node, which each new symbol's addRef splits.
static void huff_reset(huff_tree_t* huff) {
    memset(huff, 0, sizeof(*huff));

    huff->tree = huff->lhead = huff->ltail = huff->loc[NYT] = &(huff->nodeList[huff->blocNode++]);

    huff->tree->symbol = NYT;
    huff->tree->weight = 0;
    huff->lhead->next = huff->lhead->prev = NULL;
    huff->tree->parent = huff->tree->left = huff->tree->right = NULL;
}

void DemoHuff_Init(void) {
    // Serialised so a second caller never sees a half-built tree, since plugins can call DemoCut_*
    // from several threads at once. A spin on our own flag keeps this file off -lpthread.
    static _Atomic int building = 0;
    if (huff_ready) {
        return;
    }
    // Cheap spin: the build is a few milliseconds and happens once per process.
    int expected = 0;
    while (!__atomic_compare_exchange_n(&building, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        expected = 0;
        if (huff_ready) {
            return;
        }
    }
    if (!huff_ready) {
        huff_reset(&huff_tree);
        for (int i = 0; i < 256; i++) {
            for (int j = 0; j < msg_hData[i]; j++) {
                huff_add_ref(&huff_tree, (byte)i);
            }
        }
        memset(huff_decode_lut, 0, sizeof(huff_decode_lut));
        memset(huff_encode_table, 0, sizeof(huff_encode_table));
        huff_build_tables(huff_tree.tree, 0, 0);
        __atomic_store_n(&huff_ready, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&building, 0, __ATOMIC_RELEASE);
}

// The two entry points the message layer uses.

int DemoHuff_DecodeByte(const byte* fin, int* offset, int maxoffset) {
    DemoHuff_Init();

    const int bloc       = *offset;
    const int byte_index = bloc >> 3;

    // The fast path needs all four bytes of the window inside the buffer, which leaves at least 25
    // bits after the shift. The tail of a message and any code longer than HUFF_DECODE_BITS take
    // the tree walk.
    if (byte_index + 4 <= (maxoffset >> 3)) {
        const unsigned window      = ((unsigned)fin[byte_index]) | ((unsigned)fin[byte_index + 1] << 8) |
                                     ((unsigned)fin[byte_index + 2] << 16) |
                                     ((unsigned)fin[byte_index + 3] << 24);
        const unsigned short entry = huff_decode_lut[(window >> (bloc & 7)) & (HUFF_DECODE_SIZE - 1)];
        if (entry != 0) {
            *offset = bloc + (int)(entry & 15);
            return (int)(entry >> 4);
        }
    }

    int ch = 0;
    huff_offset_receive(huff_tree.tree, &ch, fin, offset, maxoffset);
    return ch;
}

void DemoHuff_EncodeByte(int ch, byte* fout, int* offset, int maxoffset) {
    DemoHuff_Init();

    if (ch < 0 || ch > HMAX) {
        return;
    }
    const huff_code_t code = huff_encode_table[ch];
    const int bloc         = *offset;

    // Anything that doesn't fit whole goes to the slow path, which stops at maxoffset and leaves
    // the cursor one past it.
    if (code.len > 0 && bloc + code.len <= maxoffset) {
        const int byte_index           = bloc >> 3;
        const int shift                = bloc & 7;
        const unsigned long long value = (unsigned long long)code.code << shift;
        const int byte_count           = (shift + code.len + 7) >> 3;

        // As in huff_add_bit, the first byte is zeroed only if this write starts it. Every later
        // byte is new, so it's assigned.
        if (shift == 0) {
            fout[byte_index] = (byte)(value & 0xff);
        } else {
            fout[byte_index] |= (byte)(value & 0xff);
        }
        for (int i = 1; i < byte_count; i++) {
            fout[byte_index + i] = (byte)((value >> (8 * i)) & 0xff);
        }
        *offset = bloc + code.len;
        return;
    }

    huff_offset_transmit(&huff_tree, ch, fout, offset, maxoffset);
}
