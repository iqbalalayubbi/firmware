#pragma once

#include "MeshTypes.h"

class BenchmarkStats
{
  public:
    enum BenchRole {
        BENCH_ROLE_OFF = 0,
        BENCH_ROLE_TX_ONLY,
        BENCH_ROLE_RX_ONLY,
        BENCH_ROLE_BOTH
    };

    static void onTxAcceptedFromClient(const meshtastic_MeshPacket &p);
    static void onTxEnqueued(const meshtastic_MeshPacket &p);
    static void onRxLoraReceived(const meshtastic_MeshPacket &p);
    static void onRxQueuedToPhone(const meshtastic_MeshPacket &p);

    static bool isReportPacket(const meshtastic_MeshPacket &p);
};
