#include "BenchmarkStats.h"

#include "MeshService.h"
#include "NodeDB.h"
#include "Router.h"
#include "concurrency/Lock.h"
#include "concurrency/LockGuard.h"
#include "mesh-pb-constants.h"
#include <Arduino.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

namespace benchmark
{

#if defined(MESHTASTIC_BENCHMARK_TX_ONLY)
static constexpr Role BENCHMARK_ROLE = Role::BENCH_ROLE_TX_ONLY;
#elif defined(MESHTASTIC_BENCHMARK_RX_ONLY)
static constexpr Role BENCHMARK_ROLE = Role::BENCH_ROLE_RX_ONLY;
#else
static constexpr Role BENCHMARK_ROLE = Role::BENCH_ROLE_BOTH;
#endif

static constexpr const char *REPORT_PREFIX = "[BENCH_REPORT]";
static constexpr uint8_t SAMPLE_BATCH_SIZE = 5;
static constexpr size_t PENDING_SLOTS = 32;

struct PendingTimestamp {
    uint32_t id = 0;
    uint32_t startUs = 0;
};

struct Aggregate {
    uint8_t count = 0;
    uint64_t totalUs = 0;
    uint32_t minUs = 0;
    uint32_t maxUs = 0;
    bool reportPending = false;
};

static concurrency::Lock benchmarkLock;
static PendingTimestamp txPending[PENDING_SLOTS];
static PendingTimestamp rxPending[PENDING_SLOTS];
static Aggregate txAggregate;
static Aggregate rxAggregate;

static inline bool isTxBenchmarkEnabled()
{
    return BENCHMARK_ROLE == Role::BENCH_ROLE_TX_ONLY || BENCHMARK_ROLE == Role::BENCH_ROLE_BOTH;
}

static inline bool isRxBenchmarkEnabled()
{
    return BENCHMARK_ROLE == Role::BENCH_ROLE_RX_ONLY || BENCHMARK_ROLE == Role::BENCH_ROLE_BOTH;
}

Role getRole()
{
    return BENCHMARK_ROLE;
}

static bool startsWithReportPrefix(const meshtastic_MeshPacket *p)
{
    if (!p || p->which_payload_variant != meshtastic_MeshPacket_decoded_tag ||
        p->decoded.portnum != meshtastic_PortNum_TEXT_MESSAGE_APP) {
        return false;
    }

    const size_t prefixLen = strlen(REPORT_PREFIX);
    if (p->decoded.payload.size < prefixLen) {
        return false;
    }

    return memcmp(p->decoded.payload.bytes, REPORT_PREFIX, prefixLen) == 0;
}

bool isReportPacket(const meshtastic_MeshPacket *p)
{
    return startsWithReportPrefix(p);
}

static bool isBenchmarkTrafficForCounting(const meshtastic_MeshPacket *p)
{
    if (!p || p->which_payload_variant != meshtastic_MeshPacket_decoded_tag) {
        return false;
    }

    if (p->decoded.portnum != meshtastic_PortNum_TEXT_MESSAGE_APP) {
        return false;
    }

    return !startsWithReportPrefix(p);
}

static void logBenchmarkReportReceived(const meshtastic_MeshPacket &p)
{
    if (!startsWithReportPrefix(&p)) {
        return;
    }

    const size_t rawLen = p.decoded.payload.size;
    size_t copyLen = rawLen;
    if (copyLen > 180) {
        copyLen = 180;
    }

    char msg[181];
    memcpy(msg, p.decoded.payload.bytes, copyLen);
    msg[copyLen] = '\0';

    LOG_INFO("BENCHMARK report received from=0x%x id=0x%x msg=%s", p.from, p.id, msg);
}

static void upsertStart(PendingTimestamp *pending, uint32_t id, uint32_t startUs)
{
    if (id == 0) {
        return;
    }

    size_t freeSlot = PENDING_SLOTS;
    for (size_t i = 0; i < PENDING_SLOTS; ++i) {
        if (pending[i].id == id) {
            pending[i].startUs = startUs;
            return;
        }
        if (pending[i].id == 0 && freeSlot == PENDING_SLOTS) {
            freeSlot = i;
        }
    }

    if (freeSlot < PENDING_SLOTS) {
        pending[freeSlot].id = id;
        pending[freeSlot].startUs = startUs;
    } else {
        // Replace the oldest slot to keep tracking bounded and non-allocating on hot paths.
        memmove(&pending[0], &pending[1], (PENDING_SLOTS - 1) * sizeof(PendingTimestamp));
        pending[PENDING_SLOTS - 1].id = id;
        pending[PENDING_SLOTS - 1].startUs = startUs;
    }
}

static bool takeStart(PendingTimestamp *pending, uint32_t id, uint32_t *startUs)
{
    if (!startUs || id == 0) {
        return false;
    }

    for (size_t i = 0; i < PENDING_SLOTS; ++i) {
        if (pending[i].id == id) {
            *startUs = pending[i].startUs;
            pending[i].id = 0;
            pending[i].startUs = 0;
            return true;
        }
    }

    return false;
}

static void addSample(Aggregate &agg, uint32_t durationUs)
{
    if (agg.reportPending) {
        return;
    }

    if (agg.count == 0) {
        agg.minUs = durationUs;
        agg.maxUs = durationUs;
    } else {
        if (durationUs < agg.minUs)
            agg.minUs = durationUs;
        if (durationUs > agg.maxUs)
            agg.maxUs = durationUs;
    }

    agg.totalUs += durationUs;
    agg.count++;
    if (agg.count >= SAMPLE_BATCH_SIZE) {
        agg.reportPending = true;
    }
}

static bool shouldAttemptReport(const Aggregate &agg)
{
    return agg.reportPending && agg.count >= SAMPLE_BATCH_SIZE;
}

static ErrorCode sendReportPacket(const char *kind, const Aggregate &agg)
{
    if (!router) {
        return ERRNO_NO_INTERFACES;
    }

    meshtastic_MeshPacket *report = router->allocForSending();
    if (!report) {
        return ERRNO_UNKNOWN;
    }

    report->decoded.portnum = meshtastic_PortNum_TEXT_MESSAGE_APP;
    report->channel = 0;
    report->want_ack = false;

    const uint32_t avgUs = (agg.count > 0) ? static_cast<uint32_t>(agg.totalUs / agg.count) : 0;
    char payload[196];
    int written = snprintf(payload, sizeof(payload),
                           "%s %s count=%u avg_us=%lu min_us=%lu max_us=%lu total_us=%" PRIu64 " node=0x%x",
                           REPORT_PREFIX, kind, agg.count, static_cast<unsigned long>(avgUs),
                           static_cast<unsigned long>(agg.minUs), static_cast<unsigned long>(agg.maxUs), agg.totalUs,
                           nodeDB ? nodeDB->getNodeNum() : 0);
    if (written < 0) {
        packetPool.release(report);
        return ERRNO_UNKNOWN;
    }

    size_t payloadLen = static_cast<size_t>(written);
    if (payloadLen > sizeof(payload) - 1) {
        payloadLen = sizeof(payload) - 1;
    }
    if (payloadLen > sizeof(report->decoded.payload.bytes)) {
        payloadLen = sizeof(report->decoded.payload.bytes);
    }

    memcpy(report->decoded.payload.bytes, payload, payloadLen);
    report->decoded.payload.size = payloadLen;

    ErrorCode res = router->sendLocal(report, RX_SRC_LOCAL);
    if (res == ERRNO_OK) {
        LOG_INFO("BENCHMARK %s report sent: count=%u avg=%luus min=%luus max=%luus", kind, agg.count,
                 static_cast<unsigned long>(avgUs), static_cast<unsigned long>(agg.minUs),
                 static_cast<unsigned long>(agg.maxUs));
    } else {
        LOG_WARN("BENCHMARK %s report send failed, res=%d. Keeping counters for retry", kind, res);
    }

    return res;
}

static void maybeSendPendingReport(Aggregate &agg, const char *kind)
{
    Aggregate snapshot;
    {
        concurrency::LockGuard lockGuard(&benchmarkLock);
        if (!shouldAttemptReport(agg)) {
            return;
        }
        snapshot = agg;
    }

    ErrorCode res = sendReportPacket(kind, snapshot);
    if (res == ERRNO_OK) {
        concurrency::LockGuard lockGuard(&benchmarkLock);
        if (shouldAttemptReport(agg)) {
            agg = {};
        }
    }
}

void onTxAcceptedFromClient(const meshtastic_MeshPacket &p)
{
    if (!isTxBenchmarkEnabled()) {
        return;
    }

    if (!isBenchmarkTrafficForCounting(&p)) {
        return;
    }

    const uint32_t nowUs = micros();
    concurrency::LockGuard lockGuard(&benchmarkLock);
    upsertStart(txPending, p.id, nowUs);
}

void onTxEnqueued(const meshtastic_MeshPacket &p)
{
    if (!isTxBenchmarkEnabled()) {
        return;
    }

    uint32_t startUs = 0;
    uint32_t deltaUs = 0;
    {
        concurrency::LockGuard lockGuard(&benchmarkLock);
        if (!takeStart(txPending, p.id, &startUs)) {
            return;
        }

        deltaUs = micros() - startUs;
        addSample(txAggregate, deltaUs);
    }

    LOG_DEBUG("BENCHMARK TX sample id=0x%x duration_us=%lu", p.id, static_cast<unsigned long>(deltaUs));
    maybeSendPendingReport(txAggregate, "TX");
}

void onRxLoraReceived(const meshtastic_MeshPacket &p)
{
    if (!isRxBenchmarkEnabled()) {
        return;
    }

    const uint32_t nowUs = micros();
    concurrency::LockGuard lockGuard(&benchmarkLock);
    upsertStart(rxPending, p.id, nowUs);
}

void onRxQueuedToPhone(const meshtastic_MeshPacket &p)
{
    if (!isRxBenchmarkEnabled()) {
        return;
    }

    if (startsWithReportPrefix(&p)) {
        logBenchmarkReportReceived(p);
        return;
    }

    uint32_t startUs = 0;
    uint32_t deltaUs = 0;
    {
        concurrency::LockGuard lockGuard(&benchmarkLock);
        if (!takeStart(rxPending, p.id, &startUs)) {
            return;
        }

        if (!isBenchmarkTrafficForCounting(&p)) {
            return;
        }

        deltaUs = micros() - startUs;
        addSample(rxAggregate, deltaUs);
    }

    LOG_DEBUG("BENCHMARK RX sample id=0x%x duration_us=%lu", p.id, static_cast<unsigned long>(deltaUs));
    maybeSendPendingReport(rxAggregate, "RX");
}

} // namespace benchmark
