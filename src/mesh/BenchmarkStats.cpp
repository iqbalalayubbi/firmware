#include "BenchmarkStats.h"

#include "MeshService.h"
#include "NodeDB.h"
#include "Router.h"
#include "configuration.h"
#include "mesh/generated/meshtastic/mesh.pb.h"
#include <stdio.h>
#include <string.h>

namespace
{
constexpr uint32_t kBatchSize = 5;
constexpr size_t kPendingSlots = 16;
const char kReportPrefix[] = "[BENCH_REPORT]";
constexpr size_t kReportPrefixLen = sizeof(kReportPrefix) - 1;

struct PendingSample {
    PacketId id = 0;
    uint32_t startUs = 0;
    bool used = false;
};

struct BenchAggregate {
    uint32_t count = 0;
    uint64_t totalUs = 0;
    uint32_t minUs = 0;
    uint32_t maxUs = 0;
};

PendingSample txPending[kPendingSlots] = {};
PendingSample rxPending[kPendingSlots] = {};
BenchAggregate txAgg = {};
BenchAggregate rxAgg = {};

BenchmarkStats::BenchRole getRole()
{
#if defined(BENCH_OFF)
    return BenchmarkStats::BENCH_ROLE_OFF;
#elif defined(BENCH_TX_ONLY) && defined(BENCH_RX_ONLY)
    return BenchmarkStats::BENCH_ROLE_BOTH;
#elif defined(BENCH_TX_ONLY)
    return BenchmarkStats::BENCH_ROLE_TX_ONLY;
#elif defined(BENCH_RX_ONLY)
    return BenchmarkStats::BENCH_ROLE_RX_ONLY;
#else
    return BenchmarkStats::BENCH_ROLE_BOTH;
#endif
}

bool isTextMessage(const meshtastic_MeshPacket &p)
{
    if (p.which_payload_variant != meshtastic_MeshPacket_decoded_tag)
        return false;
    return p.decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP;
}

int findSlot(PendingSample *slots, PacketId id)
{
    for (size_t i = 0; i < kPendingSlots; i++) {
        if (slots[i].used && slots[i].id == id)
            return static_cast<int>(i);
    }
    return -1;
}

int findFreeSlot(PendingSample *slots)
{
    for (size_t i = 0; i < kPendingSlots; i++) {
        if (!slots[i].used)
            return static_cast<int>(i);
    }
    return -1;
}

bool storePending(PendingSample *slots, PacketId id, uint32_t startUs)
{
    int idx = findSlot(slots, id);
    if (idx < 0)
        idx = findFreeSlot(slots);
    if (idx < 0)
        return false;
    slots[idx].used = true;
    slots[idx].id = id;
    slots[idx].startUs = startUs;
    return true;
}

bool consumePending(PendingSample *slots, PacketId id, uint32_t *startUs)
{
    int idx = findSlot(slots, id);
    if (idx < 0)
        return false;
    *startUs = slots[idx].startUs;
    slots[idx].used = false;
    return true;
}

void clearPending(PendingSample *slots, PacketId id)
{
    int idx = findSlot(slots, id);
    if (idx >= 0)
        slots[idx].used = false;
}

void resetAgg(BenchAggregate *agg)
{
    agg->count = 0;
    agg->totalUs = 0;
    agg->minUs = 0;
    agg->maxUs = 0;
}

bool sendReport(const char *kind, const BenchAggregate &agg)
{
    if (!router || !service)
        return false;
    if (agg.count == 0)
        return false;

    uint32_t avgUs = static_cast<uint32_t>(agg.totalUs / agg.count);
    char payload[meshtastic_Constants_DATA_PAYLOAD_LEN];
    int written = snprintf(payload, sizeof(payload),
                           "%s %s count=%lu avg_us=%lu min_us=%lu max_us=%lu total_us=%llu node=0x%lx",
                           kReportPrefix, kind,
                           static_cast<unsigned long>(agg.count),
                           static_cast<unsigned long>(avgUs),
                           static_cast<unsigned long>(agg.minUs),
                           static_cast<unsigned long>(agg.maxUs),
                           static_cast<unsigned long long>(agg.totalUs),
                           static_cast<unsigned long>(router->getNodeNum()));
    if (written <= 0 || written >= static_cast<int>(sizeof(payload))) {
        LOG_WARN("BENCHMARK report too large, skip send");
        return false;
    }

    meshtastic_MeshPacket *p = router->allocForSending();
    p->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
    p->decoded.payload.size = static_cast<size_t>(written);
    memcpy(p->decoded.payload.bytes, payload, p->decoded.payload.size);
    p->channel = 0;
    p->to = NODENUM_BROADCAST;
    p->want_ack = false;

    ErrorCode res = router->sendLocal(p, RX_SRC_LOCAL);
    if (res == ERRNO_OK || res == ERRNO_SHOULD_RELEASE)
        return true;

    LOG_WARN("BENCHMARK %s report send failed, err=%d", kind, res);
    return false;
}

void logReportSent(const char *kind, const BenchAggregate &agg)
{
    uint32_t avgUs = static_cast<uint32_t>(agg.totalUs / agg.count);
    LOG_INFO("BENCHMARK %s report sent: count=%lu avg=%luus min=%luus max=%luus",
             kind,
             static_cast<unsigned long>(agg.count),
             static_cast<unsigned long>(avgUs),
             static_cast<unsigned long>(agg.minUs),
             static_cast<unsigned long>(agg.maxUs));
}

void addSample(const char *kind, BenchAggregate *agg, PacketId id, uint32_t durationUs)
{
    if (agg->count >= kBatchSize) {
        if (!sendReport(kind, *agg)) {
            LOG_WARN("BENCHMARK %s report pending, drop sample", kind);
            return;
        }
        logReportSent(kind, *agg);
        resetAgg(agg);
    }

    if (agg->count == 0) {
        agg->minUs = durationUs;
        agg->maxUs = durationUs;
    } else {
        if (durationUs < agg->minUs)
            agg->minUs = durationUs;
        if (durationUs > agg->maxUs)
            agg->maxUs = durationUs;
    }

    agg->count++;
    agg->totalUs += durationUs;

    LOG_DEBUG("BENCHMARK %s sample id=0x%x duration_us=%lu",
              kind, id, static_cast<unsigned long>(durationUs));

    if (agg->count >= kBatchSize) {
        if (sendReport(kind, *agg)) {
            logReportSent(kind, *agg);
            resetAgg(agg);
        }
    }
}

bool roleAllowsTx()
{
    auto role = getRole();
    return role == BenchmarkStats::BENCH_ROLE_TX_ONLY || role == BenchmarkStats::BENCH_ROLE_BOTH;
}

bool roleAllowsRx()
{
    auto role = getRole();
    return role == BenchmarkStats::BENCH_ROLE_RX_ONLY || role == BenchmarkStats::BENCH_ROLE_BOTH;
}
}

bool BenchmarkStats::isReportPacket(const meshtastic_MeshPacket &p)
{
    if (!isTextMessage(p))
        return false;
    if (p.decoded.payload.size < kReportPrefixLen)
        return false;
    return memcmp(p.decoded.payload.bytes, kReportPrefix, kReportPrefixLen) == 0;
}

void BenchmarkStats::onTxAcceptedFromClient(const meshtastic_MeshPacket &p)
{
    if (!roleAllowsTx())
        return;
    if (!isTextMessage(p))
        return;
    if (isReportPacket(p))
        return;

    if (!storePending(txPending, p.id, micros()))
        LOG_WARN("BENCHMARK pending full, drop id=0x%x", p.id);
}

void BenchmarkStats::onTxEnqueued(const meshtastic_MeshPacket &p)
{
    if (!roleAllowsTx())
        return;

    uint32_t startUs = 0;
    if (!consumePending(txPending, p.id, &startUs))
        return;

    uint32_t durationUs = micros() - startUs;
    addSample("TX", &txAgg, p.id, durationUs);
}

void BenchmarkStats::onRxLoraReceived(const meshtastic_MeshPacket &p)
{
    if (!roleAllowsRx())
        return;

    storePending(rxPending, p.id, micros());
}

void BenchmarkStats::onRxQueuedToPhone(const meshtastic_MeshPacket &p)
{
    if (!roleAllowsRx())
        return;

    if (!isTextMessage(p)) {
        clearPending(rxPending, p.id);
        return;
    }

    if (isReportPacket(p)) {
        char msg[meshtastic_Constants_DATA_PAYLOAD_LEN + 1];
        size_t msgLen = p.decoded.payload.size;
        if (msgLen > sizeof(msg) - 1)
            msgLen = sizeof(msg) - 1;
        memcpy(msg, p.decoded.payload.bytes, msgLen);
        msg[msgLen] = '\0';
        LOG_INFO("BENCHMARK report received from=0x%x id=0x%x msg=%s", p.from, p.id, msg);
        clearPending(rxPending, p.id);
        return;
    }

    uint32_t startUs = 0;
    if (!consumePending(rxPending, p.id, &startUs))
        return;

    uint32_t durationUs = micros() - startUs;
    addSample("RX", &rxAgg, p.id, durationUs);
}
