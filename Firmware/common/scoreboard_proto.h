/*
 * Controller <-> Display CAN protocol v2 (shared by both firmwares).
 * See ../CAN_PROTOCOL.md for the full description. If you change anything
 * here, rebuild and reflash BOTH boards.
 *
 * Classic CAN 2.0B, 11-bit IDs, 500 kbit/s. Controller frames use the lowest
 * IDs so they always win arbitration over display replies.
 */
#ifndef SCOREBOARD_PROTO_H
#define SCOREBOARD_PROTO_H

#include <stdint.h>

#define SB_PROTO_VERSION        2u
#define SB_CAN_BITRATE          500000u
#define SB_MAX_NODES            4u        /* node 1..4 = controller connector S1..S4 */

/* ---- controller -> all displays ---------------------------------------- */
#define SB_ID_SNAP_BEGIN        0x110u    /* [0]=session [1..2]=seq [3..6]=game id [7]=flags          */
#define SB_ID_SNAP_BODY         0x111u    /* [0..2]=home name [3..5]=away name [6]=home score [7]=away */
#define SB_ID_SNAP_COMMIT       0x112u    /* [0]=session [1..2]=seq [3]=period [4..5]=error
                                             [6]=ack mask (bit n-1 = node n must ACK) [7]=crc8        */
#define SB_ID_PROBE             0x120u    /* [0]=session                                              */
#define SB_ID_ASSIGN            0x121u    /* [0..3]=uid [4]=node [5]=session                          */

/* ---- display -> controller --------------------------------------------- */
#define SB_ID_NODE_BASE         0x180u    /* + node (1..4): ACK or HELLO, see below                   */
#define SB_ID_ANNOUNCE_BASE     0x1C0u    /* | (uid & 0x3F): unassigned board announcing itself        */
#define SB_ID_ANNOUNCE_MASK     0x7C0u

/* Node frame (SB_ID_NODE_BASE + node), byte 0 = message type */
#define SB_NODE_MSG_ACK         1u        /* [1]=session [2..3]=seq [4]=result [5..6]=driver faults [7]=fw */
#define SB_NODE_MSG_HELLO       2u        /* [1..4]=uid [5..6]=driver faults [7]=fw                   */

/* ACK result */
#define SB_ACK_APPLIED          0u
#define SB_ACK_DUPLICATE        1u        /* same session+seq already applied: re-ACK, no replay       */
#define SB_ACK_REJECTED         2u        /* incomplete transaction or CRC mismatch                    */

/* ANNOUNCE: [0..3]=uid [4..5]=driver faults [6]=fw [7]=0 */

/* Snapshot field values */
#define SB_SCORE_BLANK          0xFFu     /* score digit(s) dark                                       */
#define SB_FLAG_STALE           0x01u     /* data is stale: display dims itself                        */

/* Error codes the display raises on its own (the controller's codes are
 * listed in CAN_PROTOCOL.md / Controller/src/errors.h). */
#define SB_ERR_NO_CONTROLLER    330u      /* no valid snapshot/heartbeat for SB_WATCHDOG_MS            */
#define SB_ERR_BUS_STUCK        331u      /* display CAN controller cannot sync: bus held dominant      */
#define SB_WATCHDOG_MS          15000u
#define SB_HEARTBEAT_MS         5000u

/* CRC-8, polynomial 0x07, over BEGIN[0..7] + BODY[0..7] + COMMIT[0..6]. */
static inline uint8_t sb_crc8(const uint8_t *data, unsigned len, uint8_t crc)
{
    for (unsigned i = 0; i < len; i++) {
        crc ^= data[i];
        for (unsigned b = 0; b < 8u; b++)
            crc = (uint8_t)((crc & 0x80u) ? ((crc << 1) ^ 0x07u) : (crc << 1));
    }
    return crc;
}

#endif /* SCOREBOARD_PROTO_H */
