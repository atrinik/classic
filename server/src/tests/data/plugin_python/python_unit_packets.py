# Copyright 2026 The Atrinik Project
# SPDX-License-Identifier: GPL-2.0-or-later
"""Keep the test player's outbound packet budget across s_packets edits."""

import Atrinik


player = Atrinik.WhoIsActivator().Controller()
packets = player.s_packets
packets.clear()


def queued(message):
    return any(message.encode() in packet for packet in packets)


# socket_send_packet() queues two entries per packet and refuses a packet
# once the queue would pass 4096 entries or 4 MiB; the socket then drops
# every later packet. clear() must give that budget back, or these sends
# overflow it about two thirds of the way through.
for index in range(3000):
    message = f"packet budget {index}"
    player.DrawInfo(message)
    if not queued(message):
        raise RuntimeError(f"DrawInfo {index} was not queued")
    packets.clear()
    if len(packets) != 0:
        raise RuntimeError("s_packets.clear() left packets queued")

# Appended and replaced buffers still work; clear() resets the counters, so
# their accounting is checked by the socket.lowlevel unit suite instead.
for index in range(3000):
    packets.append(b"staged")
    packets[0] = b"replaced"
    if len(packets) != 1 or packets[0] != b"replaced":
        raise RuntimeError("s_packets append or replace failed")
    packets.clear()

player.DrawInfo("final packet")
if not queued("final packet"):
    raise RuntimeError("the final DrawInfo was not queued")
packets.clear()
