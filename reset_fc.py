#!/usr/bin/env python3
"""
reset_fc.py — Reset Secure Channel frame counters pada node Meshtastic.

Mengirim admin message dengan tag reset_frame_counters (102)
ke node lokal via serial. Node akan reset semua FC ke 0
dan reboot otomatis.

Usage:
    python reset_fc.py --port COM10
    python reset_fc.py --port /dev/ttyUSB0

Requires: meshtastic  →  pip install meshtastic
"""

import argparse
import sys
import time

try:
    import meshtastic.serial_interface
except ImportError:
    print("ERROR: meshtastic library tidak ditemukan.")
    print("Install dengan: pip install meshtastic")
    sys.exit(1)

# Tag 102 = reset_frame_counters (ditambahkan di firmware)
RESET_FC_TAG = 102


def build_reset_fc_admin_packet() -> bytes:
    """
    Manually encode protobuf AdminMessage dengan field tag 102 (int32, value=1).

    Protobuf wire format:
      field_number=102, wire_type=0 (varint) → key = (102 << 3) | 0 = 816
      816 in varint encoding = 0xB0 0x06
      value = 1 → 0x01
    """
    # Varint-encode the key: (102 << 3) | 0 = 816
    # 816 = 0x330 → varint: 0xB0 0x06
    key = (RESET_FC_TAG << 3) | 0  # wire type 0 = varint
    varint_bytes = []
    while key > 0x7F:
        varint_bytes.append((key & 0x7F) | 0x80)
        key >>= 7
    varint_bytes.append(key & 0x7F)

    # Value = 1 (int32)
    varint_bytes.append(0x01)

    return bytes(varint_bytes)


def main():
    parser = argparse.ArgumentParser(
        description="Reset Secure Channel frame counters pada node Meshtastic"
    )
    parser.add_argument(
        "--port", "-p",
        required=True,
        help="Serial port, contoh: COM10 atau /dev/ttyUSB0"
    )
    args = parser.parse_args()

    print(f"Menghubungkan ke {args.port}...")
    try:
        iface = meshtastic.serial_interface.SerialInterface(args.port)
    except Exception as e:
        print(f"ERROR: Tidak bisa menghubungkan ke {args.port}: {e}")
        sys.exit(1)

    time.sleep(2)  # Tunggu koneksi stabil

    print("Mengirim perintah reset frame counters...")

    # Kirim raw admin packet
    admin_payload = build_reset_fc_admin_packet()

    # Kirim ke ADMIN_APP port (tag 67) dengan destinasi ke node sendiri
    from meshtastic.protobuf import portnums_pb2
    iface.sendData(
        admin_payload,
        destinationId=iface.myInfo.my_node_num,
        portNum=portnums_pb2.PortNum.ADMIN_APP,
        wantAck=False,
        wantResponse=False,
    )

    print("Perintah reset FC terkirim!")
    print("Node akan reboot dalam beberapa detik...")
    print("Setelah reboot, semua frame counters akan mulai dari 0.")

    time.sleep(2)
    iface.close()


if __name__ == "__main__":
    main()
