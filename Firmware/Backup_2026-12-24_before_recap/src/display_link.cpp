#include "display_link.h"

#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "config.h"
#include "errors.h"
#include "scoreboard_proto.h"

/*
 * ESP32-C5's Arduino core ships only the node-based esp_twai driver (no legacy
 * driver/twai.h), so this uses twai_new_node_onchip()/twai_node_transmit().
 */

enum class DState { INIT, SEND, ACK_WAIT, READY, DEGRADED, BUS_RECOVERY };

struct Board {
    bool present;       /* assigned and answered in this session */
    bool unavailable;   /* expected (or seen before) but not answering */
    uint32_t uid;
    uint16_t faults;    /* TLC59116 drivers failing on I2C, bit = driver index */
    uint8_t fw;
    uint32_t lastSeenMs;
};

struct RxFrame {
    uint32_t id;
    uint8_t len;
    uint8_t data[8];
};

static Preferences dispPrefs;
static uint8_t expectedMask = 0x0F;
static Board boards[SB_MAX_NODES];
static DState state = DState::INIT;

/* CAN */
static twai_node_handle_t canNode = nullptr;
static bool canUp = false;
static QueueHandle_t rxQueue;
static volatile bool busOff = false;
static volatile uint32_t errFlagsSeen = 0; /* twai_error_flags_t bits seen since the last report */

/* The driver queues a pointer to the frame, so frames and their payloads
 * live in a ring that is much deeper than the driver's TX queue. */
static constexpr uint8_t TX_QUEUE_DEPTH = 16;
static constexpr uint8_t TX_RING = 32;
static twai_frame_t txFrames[TX_RING];
static uint8_t txData[TX_RING][8];
static uint8_t txNext = 0;

/* Snapshot / transaction */
static uint8_t session = 1;
static uint16_t seq = 0;
static DisplayContent latest;
static bool haveLatest = false;
static bool pending = false;      /* newest snapshot not yet delivered */
static DisplayContent txContent;
static uint16_t txSeq = 0;
static uint8_t txTargets = 0;
static uint8_t txAcked = 0;
static uint8_t sendCount = 0;
static bool nackSeen = false;
static uint32_t ackDeadlineMs = 0;
static uint32_t lastTxnMs = 0;
static uint32_t lastReprobeMs = 0;

/* DISPLAY_INIT */
static bool powered = false;
static bool initPowering = false;
static uint8_t powerSlot = 0;
static uint32_t slotWindowEndMs = 0;
static uint32_t initDeadlineMs = 0;

/* DISPLAY_BUS_RECOVERY */
static uint32_t recoveryNextMs = 0;
/* After a bus-off recovery the bus is on probation: a bus-off again within
 * BUS_STABLE_MS counts as a failed recovery (stay in the error, retry in 10 s)
 * instead of a new error state. */
static constexpr uint32_t BUS_STABLE_MS = 120000; /* probes alone take ~40-60 s to reach bus-off */
static bool busProbation = false;
static uint32_t busRecoveredAtMs = 0;
static uint8_t reportedMissing = 0;

static bool sameContent(const DisplayContent &a, const DisplayContent &b)
{
    return a.gameId == b.gameId && !memcmp(a.home, b.home, 3) && !memcmp(a.away, b.away, 3) &&
           a.homeScore == b.homeScore && a.awayScore == b.awayScore && a.period == b.period && a.error == b.error &&
           a.flags == b.flags;
}

/* ===================================================================== */
/* CAN driver                                                            */
/* ===================================================================== */
static bool onRx(twai_node_handle_t h, const twai_rx_done_event_data_t *, void *)
{
    uint8_t buf[8];
    twai_frame_t f = {};
    f.buffer = buf;
    f.buffer_len = sizeof(buf);
    if (twai_node_receive_from_isr(h, &f) != ESP_OK || f.header.ide || f.header.rtr)
        return false;
    RxFrame r;
    r.id = f.header.id;
    r.len = (f.header.dlc > 8) ? 8 : f.header.dlc;
    memcpy(r.data, buf, r.len);
    BaseType_t woken = pdFALSE;
    xQueueSendFromISR(rxQueue, &r, &woken);
    return woken == pdTRUE;
}

static bool onStateChange(twai_node_handle_t, const twai_state_change_event_data_t *e, void *)
{
    if (e->new_sta == TWAI_ERROR_BUS_OFF)
        busOff = true;
    return false;
}

static bool onError(twai_node_handle_t, const twai_error_event_data_t *e, void *)
{
    errFlagsSeen |= e->err_flags.val;
    return false;
}

/* "ack bit stuff" etc. for the error flags seen since the last call */
static void errorFlagText(char *buf, size_t len)
{
    twai_error_flags_t f;
    f.val = errFlagsSeen;
    errFlagsSeen = 0;
    snprintf(buf, len, "%s%s%s%s%s", f.ack_err ? "no-ACK " : "", f.bit_err ? "bit " : "", f.stuff_err ? "stuff " : "",
             f.form_err ? "form " : "", f.arb_lost ? "arbitration-lost " : "");
    size_t n = strlen(buf);
    if (n)
        buf[n - 1] = '\0';
    else
        snprintf(buf, len, "none");
}

/* "can swap on": TX/RX swapped in the GPIO matrix, for a board whose
 * transceiver TXD/RXD are still crossed (as drawn on the 9-23-2026 schematic). */
static bool canSwapped = false;

static bool canStart(void)
{
    twai_onchip_node_config_t cfg = {};
    cfg.io_cfg.tx = canSwapped ? PIN_CAN_RX : PIN_CAN_TX;
    cfg.io_cfg.rx = canSwapped ? PIN_CAN_TX : PIN_CAN_RX;
    cfg.io_cfg.quanta_clk_out = (gpio_num_t)-1;
    cfg.io_cfg.bus_off_indicator = (gpio_num_t)-1;
    cfg.bit_timing.bitrate = SB_CAN_BITRATE;
    cfg.tx_queue_depth = TX_QUEUE_DEPTH;
    cfg.fail_retry_cnt = 5; /* application-level retries handle the rest */

    if (twai_new_node_onchip(&cfg, &canNode) != ESP_OK) {
        canNode = nullptr;
        return false;
    }
    twai_event_callbacks_t cbs = {};
    cbs.on_rx_done = onRx;
    cbs.on_state_change = onStateChange;
    cbs.on_error = onError;
    if (twai_node_register_event_callbacks(canNode, &cbs, nullptr) != ESP_OK || twai_node_enable(canNode) != ESP_OK) {
        twai_node_delete(canNode);
        canNode = nullptr;
        return false;
    }
    busOff = false;
    canUp = true;
    return true;
}

static bool canSend(uint32_t id, const uint8_t *data, uint8_t len)
{
    if (!canUp || busOff)
        return false;
    uint8_t i = txNext;
    txNext = (txNext + 1) % TX_RING;
    twai_frame_t &f = txFrames[i];
    memset(&f, 0, sizeof(f));
    if (len)
        memcpy(txData[i], data, len);
    f.header.id = id;
    f.header.dlc = len;
    f.buffer = txData[i];
    f.buffer_len = len;
    return twai_node_transmit(canNode, &f, 0) == ESP_OK;
}

/* ===================================================================== */
/* Boards                                                                */
/* ===================================================================== */
static uint8_t availableMask(void)
{
    uint8_t m = 0;
    for (uint8_t i = 0; i < SB_MAX_NODES; i++)
        if (boards[i].present && !boards[i].unavailable)
            m |= 1u << i;
    return m;
}

static uint8_t unavailableMask(void)
{
    uint8_t m = 0;
    for (uint8_t i = 0; i < SB_MAX_NODES; i++)
        if (boards[i].unavailable)
            m |= 1u << i;
    return m;
}

static void maskToList(uint8_t mask, char *buf, size_t len)
{
    buf[0] = '\0';
    for (uint8_t i = 0; i < SB_MAX_NODES; i++) {
        if (mask & (1u << i)) {
            size_t n = strlen(buf);
            snprintf(buf + n, len - n, "%sS%u", n ? " " : "", (unsigned)i + 1);
        }
    }
}

static void markUnavailable(uint8_t mask)
{
    for (uint8_t i = 0; i < SB_MAX_NODES; i++)
        if (mask & (1u << i))
            boards[i].unavailable = true;
}

static void noteFaults(uint8_t node, uint16_t faults)
{
    Board &b = boards[node - 1];
    if (faults == b.faults)
        return;
    if (faults)
        errorNotice(ErrCode::DISPLAY_DRIVER_FAULT, "display S%u, driver mask 0x%03X", (unsigned)node, faults);
    else
        usbLog("Display S%u: all LED drivers answering again", (unsigned)node);
    b.faults = faults;
}

static void sendProbe(void)
{
    canSend(SB_ID_PROBE, &session, 1);
}

static void sendAssign(uint32_t uid, uint8_t node)
{
    uint8_t d[6] = {(uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24), node, session};
    canSend(SB_ID_ASSIGN, d, sizeof(d));
}

static void powerOn(uint8_t slot)
{
    digitalWrite(PIN_PWR_CTRL[slot], HIGH);
}

/* An unassigned board announced itself: give it a node number. */
static void handleAnnounce(const RxFrame &r)
{
    uint32_t uid = r.data[0] | (r.data[1] << 8) | ((uint32_t)r.data[2] << 16) | ((uint32_t)r.data[3] << 24);
    int node = -1;

    for (uint8_t i = 0; i < SB_MAX_NODES && node < 0; i++) /* known board that rebooted */
        if (boards[i].uid == uid && uid != 0)
            node = i;
    /* The connector that was just powered, but only for the first board to
     * announce in its window: boards that were already powered (or share a
     * supply) announce at the same time and must not all get this node. */
    if (node < 0 && state == DState::INIT && initPowering && !boards[powerSlot].present &&
        boards[powerSlot].uid == 0)
        node = powerSlot;
    for (uint8_t i = 0; i < SB_MAX_NODES && node < 0; i++) /* prefer an expected connector */
        if (!boards[i].present && boards[i].uid == 0 && (expectedMask & (1u << i)))
            node = i;
    for (uint8_t i = 0; i < SB_MAX_NODES && node < 0; i++)
        if (!boards[i].present && boards[i].uid == 0)
            node = i;
    for (uint8_t i = 0; i < SB_MAX_NODES && node < 0; i++)
        if (!boards[i].present || boards[i].unavailable)
            node = i;
    if (node < 0)
        return;

    boards[node].uid = uid;
    sendAssign(uid, (uint8_t)(node + 1));
    pending = true; /* a (re)booted board is blank */
}

static void handleNode(const RxFrame &r)
{
    uint8_t node = (uint8_t)(r.id - SB_ID_NODE_BASE);
    Board &b = boards[node - 1];
    b.lastSeenMs = millis();

    if (r.data[0] == SB_NODE_MSG_HELLO) {
        uint32_t uid = r.data[1] | (r.data[2] << 8) | ((uint32_t)r.data[3] << 16) | ((uint32_t)r.data[4] << 24);
        if (b.present && b.uid != 0 && uid != b.uid)
            usbLog("Display S%u: two boards answer as this node (uid %08lX and %08lX)", (unsigned)node,
                   (unsigned long)b.uid, (unsigned long)uid);
        b.uid = uid;
        b.fw = r.data[7];
        if (!b.present || b.unavailable) {
            usbLog("Display S%u: online (uid %08lX, fw %u)", (unsigned)node, (unsigned long)b.uid, (unsigned)b.fw);
            pending = true;
        }
        b.present = true;
        b.unavailable = false;
        noteFaults(node, r.data[5] | (r.data[6] << 8));
    } else if (r.data[0] == SB_NODE_MSG_ACK) {
        if (r.data[1] != session) /* late / mismatched: ignore */
            return;
        uint16_t ackSeq = r.data[2] | (r.data[3] << 8);
        noteFaults(node, r.data[5] | (r.data[6] << 8));
        if (b.unavailable) {
            usbLog("Display S%u: answering again", (unsigned)node);
            b.unavailable = false;
            b.present = true;
        }
        if (state == DState::ACK_WAIT && ackSeq == txSeq) {
            if (r.data[4] == SB_ACK_APPLIED || r.data[4] == SB_ACK_DUPLICATE)
                txAcked |= 1u << (node - 1);
            else
                nackSeen = true;
        }
    }
}

static void drainRx(void)
{
    RxFrame r;
    while (xQueueReceive(rxQueue, &r, 0) == pdTRUE) {
        if ((r.id & SB_ID_ANNOUNCE_MASK) == SB_ID_ANNOUNCE_BASE && r.len >= 4)
            handleAnnounce(r);
        else if (r.id > SB_ID_NODE_BASE && r.id <= SB_ID_NODE_BASE + SB_MAX_NODES && r.len == 8)
            handleNode(r);
    }
}

/* ===================================================================== */
/* Transactions                                                          */
/* ===================================================================== */
static bool sendSnapshot(uint8_t ackMask)
{
    const DisplayContent &c = txContent;
    uint8_t b[8] = {session, (uint8_t)txSeq, (uint8_t)(txSeq >> 8), (uint8_t)c.gameId, (uint8_t)(c.gameId >> 8),
                    (uint8_t)(c.gameId >> 16), (uint8_t)(c.gameId >> 24), c.flags};
    uint8_t d[8] = {(uint8_t)c.home[0], (uint8_t)c.home[1], (uint8_t)c.home[2], (uint8_t)c.away[0],
                    (uint8_t)c.away[1], (uint8_t)c.away[2], c.homeScore, c.awayScore};
    uint8_t m[8] = {session, (uint8_t)txSeq, (uint8_t)(txSeq >> 8), (uint8_t)c.period, (uint8_t)c.error,
                    (uint8_t)(c.error >> 8), ackMask, 0};
    uint8_t crc = sb_crc8(b, 8, 0);
    crc = sb_crc8(d, 8, crc);
    m[7] = sb_crc8(m, 7, crc);

    return canSend(SB_ID_SNAP_BEGIN, b, 8) && canSend(SB_ID_SNAP_BODY, d, 8) && canSend(SB_ID_SNAP_COMMIT, m, 8);
}

/* One in-flight transaction; anything newer waits in `latest` (coalesced). */
static void startTxn(uint8_t targets)
{
    txContent = latest;
    txSeq = seq;
    pending = false;
    txTargets = targets;
    txAcked = 0;
    sendCount = 0;
    state = DState::SEND;
}

static void doSend(void)
{
    sendSnapshot(txTargets & ~txAcked); /* retry only the boards that have not ACKed */
    sendCount++;
    nackSeen = false;
    ackDeadlineMs = millis() + DISPLAY_ACK_DEADLINE_MS;
    state = DState::ACK_WAIT;
}

static void ackWait(void)
{
    uint32_t now = millis();
    if ((txAcked & txTargets) == txTargets) {
        lastTxnMs = now;
        state = DState::READY;
    } else if (nackSeen && sendCount < DISPLAY_MAX_SENDS) {
        state = DState::SEND;
    } else if ((int32_t)(now - ackDeadlineMs) >= 0) {
        if (sendCount < DISPLAY_MAX_SENDS) {
            state = DState::SEND;
        } else {
            uint8_t lost = txTargets & ~txAcked;
            char list[24];
            maskToList(lost, list, sizeof(list));
            usbLog("Display: no ACK from %s after %u sends", list, (unsigned)DISPLAY_MAX_SENDS);
            markUnavailable(lost);
            lastTxnMs = now;
            state = DState::DEGRADED;
        }
    }
}

/* DISPLAY_READY and DISPLAY_DEGRADED: serve the newest snapshot, send a
 * heartbeat every 5 s, reprobe unavailable boards every 10 s. */
static void idle(void)
{
    uint32_t now = millis();
    uint8_t avail = availableMask();

    if (unavailableMask() && now - lastReprobeMs >= DISPLAY_REPROBE_MS) {
        sendProbe();
        lastReprobeMs = now;
    }
    if (!avail) {
        state = DState::DEGRADED;
        return;
    }
    if (pending || now - lastTxnMs >= SB_HEARTBEAT_MS)
        startTxn(avail);
}

/* ===================================================================== */
/* DISPLAY_INIT                                                          */
/* ===================================================================== */
static void enterInit(bool mayPower)
{
    uint32_t now = millis();
    state = DState::INIT;
    initPowering = mayPower && !powered;
    if (initPowering) {
        /* Power each connector once, in turn, so every board's announce can
         * be matched to its connector. */
        powerSlot = 0;
        powerOn(0);
        slotWindowEndMs = now + DISPLAY_SLOT_WINDOW_MS;
    } else {
        for (Board &b : boards) /* probe without power toggle */
            b.present = false;
        sendProbe();
        initDeadlineMs = now + DISPLAY_READY_DEADLINE_MS;
    }
}

static void serviceInit(void)
{
    uint32_t now = millis();

    if (initPowering) {
        if (boards[powerSlot].present || (int32_t)(now - slotWindowEndMs) >= 0) {
            powerSlot++;
            if (powerSlot < SB_MAX_NODES) {
                powerOn(powerSlot);
                slotWindowEndMs = now + DISPLAY_SLOT_WINDOW_MS;
            } else {
                initPowering = false;
                powered = true;
                initDeadlineMs = now + DISPLAY_READY_DEADLINE_MS;
            }
        }
        return;
    }

    uint8_t avail = availableMask();
    bool allReady = avail && (expectedMask & ~avail) == 0;
    if (!allReady && (int32_t)(now - initDeadlineMs) < 0)
        return;

    for (uint8_t i = 0; i < SB_MAX_NODES; i++)
        if (!boards[i].present && ((expectedMask & (1u << i)) || boards[i].uid != 0))
            boards[i].unavailable = true;

    char list[24];
    maskToList(avail, list, sizeof(list));
    usbLog("Display: %s ready", avail ? list : "no boards");
    lastReprobeMs = now;
    pending = true;
    if (allReady)
        startTxn(avail);          /* boards ready -> DISPLAY_SEND */
    else
        state = DState::DEGRADED; /* readiness timeout */
}

/* ===================================================================== */
/* DISPLAY_BUS_RECOVERY                                                  */
/* ===================================================================== */
static void enterBusRecovery(uint16_t code)
{
    uint32_t now = millis();
    char flags[48];
    errorFlagText(flags, sizeof(flags));
    state = DState::BUS_RECOVERY;
    reportedMissing = 0;

    if (busProbation && now - busRecoveredAtMs < BUS_STABLE_MS) {
        /* recovery failure: stay in the error state, retry in 10 s */
        recoveryNextMs = now + DISPLAY_BUS_RETRY_MS;
        usbLog("CAN: bus-off again %lu s after recovery (errors: %s), next attempt in %lu s",
               (unsigned long)((now - busRecoveredAtMs) / 1000), flags, (unsigned long)(DISPLAY_BUS_RETRY_MS / 1000));
        return;
    }
    busProbation = false;
    recoveryNextMs = now;
    errorRaise(ERR_SLOT_DISPLAY, code, "errors seen: %s; transmit stopped, NHL polling continues, retrying every %lu s",
               flags, (unsigned long)(DISPLAY_BUS_RETRY_MS / 1000));
}

static void serviceRecovery(void)
{
    uint32_t now = millis();

    if (!canUp) {
        if ((int32_t)(now - recoveryNextMs) < 0)
            return;
        if (canStart()) {
            usbLog("CAN: controller started");
            enterInit(true);
        } else {
            recoveryNextMs = now + DISPLAY_BUS_RETRY_MS;
        }
        return;
    }

    twai_node_status_t st;
    if (twai_node_get_info(canNode, &st, nullptr) == ESP_OK && st.state != TWAI_ERROR_BUS_OFF) {
        busOff = false;
        if (!busProbation)
            usbLog("CAN: bus recovered, probing displays");
        busProbation = true;
        busRecoveredAtMs = now;
        enterInit(false);
        return;
    }
    if ((int32_t)(now - recoveryNextMs) >= 0) {
        twai_node_recover(canNode);
        recoveryNextMs = now + DISPLAY_BUS_RETRY_MS;
    }
}

/* ===================================================================== */
/* Errors                                                                */
/* ===================================================================== */
static void updateErrors(void)
{
    if (state == DState::BUS_RECOVERY || state == DState::INIT)
        return; /* a bus error stays raised until the boards have been probed again */
    if (busProbation) {
        if (!availableMask() && millis() - busRecoveredAtMs < BUS_STABLE_MS)
            return; /* keep showing the bus error until the bus has proved itself */
        busProbation = false;
        usbLog("CAN: bus stable since recovery");
    }

    uint8_t missing = unavailableMask();
    if (!missing) {
        errorClear(ERR_SLOT_DISPLAY);
        reportedMissing = 0;
        return;
    }
    uint16_t code = ErrCode::DISPLAY_NONE;
    if (availableMask()) {
        code = ErrCode::DISPLAY_MISSING_BASE + 1;
        for (uint8_t i = 0; i < SB_MAX_NODES; i++)
            if (missing & (1u << i)) {
                code = ErrCode::DISPLAY_MISSING_BASE + 1 + i;
                break;
            }
    }
    /* A board newly went missing, or some came back and the code no longer
     * fits (e.g. 310 "none responding" while S1-S3 answer). */
    if ((missing & ~reportedMissing) || code != errorActive(ERR_SLOT_DISPLAY)) {
        char list[24];
        maskToList(missing, list, sizeof(list));
        errorRaise(ERR_SLOT_DISPLAY, code, "not responding: %s, reprobing every %lu s", list,
                   (unsigned long)(DISPLAY_REPROBE_MS / 1000));
    }
    reportedMissing = missing;
}

/* ===================================================================== */
/* Public                                                                */
/* ===================================================================== */
void displayBegin(void)
{
    for (uint8_t i = 0; i < SB_MAX_NODES; i++) {
        pinMode(PIN_PWR_CTRL[i], OUTPUT);
        digitalWrite(PIN_PWR_CTRL[i], LOW);
    }
    if (dispPrefs.begin("disp", false)) {
        expectedMask = dispPrefs.getUChar("expect", 0x0F) & 0x0F;
        canSwapped = dispPrefs.getBool("swap", false);
    }
    if (canSwapped)
        usbLog("CAN: TX/RX pins swapped (can swap on)");

    do {
        session = (uint8_t)esp_random();
    } while (session == 0);

    rxQueue = xQueueCreate(32, sizeof(RxFrame));
    if (canStart()) {
        usbLog("CAN: up at %lu kbit/s, session %u", (unsigned long)(SB_CAN_BITRATE / 1000), (unsigned)session);
        enterInit(true);
    } else {
        /* Power the boards anyway: without heartbeats they show ERR 330. */
        for (uint8_t i = 0; i < SB_MAX_NODES; i++) {
            powerOn(i);
            delay(80);
        }
        powered = true;
        enterBusRecovery(ErrCode::CAN_FAULT);
        recoveryNextMs = millis() + DISPLAY_BUS_RETRY_MS;
    }
}

void displayService(const DisplayContent &content)
{
    if (canUp)
        drainRx();
    if (busOff && state != DState::BUS_RECOVERY)
        enterBusRecovery(ErrCode::CAN_BUS_OFF);

    if (!haveLatest || !sameContent(content, latest)) {
        latest = content;
        haveLatest = true;
        if (++seq == 0)
            seq = 1;
        pending = true;
    }

    switch (state) {
    case DState::INIT:         serviceInit(); break;
    case DState::SEND:         doSend(); break;
    case DState::ACK_WAIT:     ackWait(); break;
    case DState::READY:
    case DState::DEGRADED:     idle(); break;
    case DState::BUS_RECOVERY: serviceRecovery(); break;
    }
    updateErrors();
}

const char *displayStateName(void)
{
    switch (state) {
    case DState::INIT:         return "DISPLAY_INIT";
    case DState::SEND:         return "DISPLAY_SEND";
    case DState::ACK_WAIT:     return "DISPLAY_ACK_WAIT";
    case DState::READY:        return "DISPLAY_READY";
    case DState::DEGRADED:     return "DISPLAY_DEGRADED";
    case DState::BUS_RECOVERY: return "DISPLAY_BUS_RECOVERY";
    }
    return "?";
}

void displayStatusLine(char *buf, size_t len)
{
    char a[24], u[24];
    maskToList(availableMask(), a, sizeof(a));
    maskToList(unavailableMask(), u, sizeof(u));
    snprintf(buf, len, "%s ok=[%s] missing=[%s] seq=%u", displayStateName(), a, u, (unsigned)seq);
}

void displayPrintStatus(void)
{
    char e[24];
    maskToList(expectedMask, e, sizeof(e));
    usbLog("Display: %s, session %u, snapshot seq %u, expected connectors [%s]", displayStateName(), (unsigned)session,
           (unsigned)seq, e);
    twai_node_status_t st;
    twai_node_record_t rec;
    if (canUp && twai_node_get_info(canNode, &st, &rec) == ESP_OK) {
        static const char *const NAMES[] = {"error-active", "error-warning", "error-passive", "bus-off"};
        char flags[48];
        errorFlagText(flags, sizeof(flags));
        usbLog("  CAN: %s, tx errors %u, rx errors %u, bus errors since start %lu, error types seen: %s",
               NAMES[st.state & 3], (unsigned)st.tx_error_count, (unsigned)st.rx_error_count,
               (unsigned long)rec.bus_err_num, flags);
    } else {
        usbLog("  CAN: controller not running");
    }
    uint32_t now = millis();
    for (uint8_t i = 0; i < SB_MAX_NODES; i++) {
        const Board &b = boards[i];
        const char *s = b.unavailable ? "NOT RESPONDING" : b.present ? "ok" : "empty";
        if (b.present || b.unavailable || b.uid)
            usbLog("  S%u  %-14s uid %08lX  fw %u  drivers-faulted 0x%03X  last seen %lu ms ago", (unsigned)i + 1, s,
                   (unsigned long)b.uid, (unsigned)b.fw, b.faults, (unsigned long)(now - b.lastSeenMs));
        else
            usbLog("  S%u  %s", (unsigned)i + 1, s);
    }
}

bool displaySetExpected(uint8_t mask)
{
    mask &= 0x0F;
    expectedMask = mask;
    dispPrefs.putUChar("expect", mask);
    /* boards dropped from the list stop counting as missing unless they were seen */
    for (uint8_t i = 0; i < SB_MAX_NODES; i++)
        if (!(mask & (1u << i)) && boards[i].unavailable && boards[i].uid == 0)
            boards[i].unavailable = false;
    /* newly expected boards that are not here are missing */
    if (state != DState::INIT && state != DState::BUS_RECOVERY)
        for (uint8_t i = 0; i < SB_MAX_NODES; i++)
            if ((mask & (1u << i)) && !boards[i].present)
                boards[i].unavailable = true;
    return true;
}

uint8_t displayExpected(void)
{
    return expectedMask;
}

/* ===================================================================== */
/* Bench debugging                                                       */
/* ===================================================================== */
static void stopCan(void)
{
    if (canNode) {
        twai_node_disable(canNode);
        twai_node_delete(canNode);
    }
    canNode = nullptr;
    canUp = false;
}

static void restartCan(void)
{
    if (canStart()) {
        usbLog("CAN: restarted (tx GPIO%d, rx GPIO%d)", canSwapped ? PIN_CAN_RX : PIN_CAN_TX,
               canSwapped ? PIN_CAN_TX : PIN_CAN_RX);
        enterInit(false);
    } else {
        enterBusRecovery(ErrCode::CAN_FAULT);
    }
}

/* Count how often a pin reads low over ~20 ms with the given pull. */
static int lowCount(gpio_num_t pin, gpio_pull_mode_t pull)
{
    gpio_reset_pin(pin);
    gpio_set_direction(pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode(pin, pull);
    delayMicroseconds(300);
    int lows = 0;
    for (int i = 0; i < 100; i++) {
        lows += gpio_get_level(pin) == 0;
        delayMicroseconds(200);
    }
    return lows;
}

void displayCanProbe(void)
{
    stopCan();
    const gpio_num_t pins[2] = {PIN_CAN_TX, PIN_CAN_RX};
    const char *names[2] = {"GPIO9  (net CAN_TX)", "GPIO10 (net CAN_RX)"};
    usbLog("CAN pin probe, TWAI stopped. Low readings out of 100:");
    for (int i = 0; i < 2; i++) {
        int up = lowCount(pins[i], GPIO_PULLUP_ONLY);
        int down = lowCount(pins[i], GPIO_PULLDOWN_ONLY);
        const char *v = (up == 0 && down == 100) ? "floating / weak (a transceiver TXD input, or nothing)"
                        : (up == 100 && down == 100) ? "driven LOW (transceiver RXD output: bus dominant)"
                        : (up == 0 && down == 0)     ? "driven HIGH (transceiver RXD output: bus recessive)"
                                                     : "mixed (bus activity or marginal level)";
        usbLog("  %s  pull-up: %3d  pull-down: %3d  -> %s", names[i], up, down, v);
        gpio_reset_pin(pins[i]);
    }
    restartCan();
}

void displayCanSwap(bool on)
{
    canSwapped = on;
    dispPrefs.putBool("swap", on);
    stopCan();
    restartCan();
}

void displayPower(uint8_t slot, bool on)
{
    if (slot < 1 || slot > SB_MAX_NODES)
        return;
    digitalWrite(PIN_PWR_CTRL[slot - 1], on ? HIGH : LOW);
    usbLog("Display S%u power %s", (unsigned)slot, on ? "ON" : "OFF");
}
