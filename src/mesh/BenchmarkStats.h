#pragma once

#include "MeshTypes.h"

namespace benchmark
{

enum class Role {
    BENCH_ROLE_OFF = 0,
    BENCH_ROLE_TX_ONLY,
    BENCH_ROLE_RX_ONLY,
    BENCH_ROLE_BOTH,
};

Role getRole();

bool isReportPacket(const meshtastic_MeshPacket *p);

void onTxAcceptedFromClient(const meshtastic_MeshPacket &p);
void onTxEnqueued(const meshtastic_MeshPacket &p);

void onRxLoraReceived(const meshtastic_MeshPacket &p);
void onRxQueuedToPhone(const meshtastic_MeshPacket &p);

} // namespace benchmark
