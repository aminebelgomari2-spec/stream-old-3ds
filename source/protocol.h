// Protocole UDP Stream3DS (little-endian). Le serveur Mac (mac/Server.swift)
// doit rester synchronise avec ce fichier.
#pragma once
#include <stdint.h>

#define S3_PORT      47300
#define S3_VERSION   1
#define S3_DATAGRAM  1400
#define S3_FRAME_HDR 12
#define S3_CHUNK     (S3_DATAGRAM - S3_FRAME_HDR)
#define S3_MAX_FRAME (192 * 1024)

// en-tete commun : 'S' '3' type version
enum {
    MSG_DISCOVER = 1, MSG_HELLO = 2, MSG_INPUT = 3, MSG_ACK = 4,
    MSG_NACK = 5, MSG_PING = 6, MSG_TEXT = 7, MSG_BYE = 8,
    MSG_INFO = 0x81, MSG_WELCOME = 0x82, MSG_DENIED = 0x83,
    MSG_FRAME = 0x84, MSG_PONG = 0x86,
};

// bits du champ "boutons" de MSG_INPUT
enum {
    BT_A, BT_B, BT_X, BT_Y, BT_L, BT_R, BT_ZL, BT_ZR, BT_L3, BT_R3,
    BT_START, BT_SELECT, BT_UP, BT_DOWN, BT_LEFT, BT_RIGHT, BT_MENU,
    BT_MOUSE_L, BT_MOUSE_R, BT_SCROLL_UP, BT_SCROLL_DOWN, BT_ENTER,
};

static inline void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static inline void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static inline uint16_t get16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static inline uint32_t get32(const uint8_t *p) { return get16(p) | ((uint32_t)get16(p + 2) << 16); }
static inline void s3_header(uint8_t *p, uint8_t type) { p[0] = 'S'; p[1] = '3'; p[2] = type; p[3] = S3_VERSION; }
