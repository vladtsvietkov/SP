#!/usr/bin/env python3
"""Derive a repeatable torn SD image from an observed native DewWindow image."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib

from analyze_lab3 import images


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    before = images(args.source)
    records = before["closed"]
    checkpoint = before["latest_open"]
    if len(records) != 32 or not checkpoint or checkpoint["id"] <= records[-1]["id"]:
        parser.error("source must contain 32 closed records and a newer active checkpoint")

    # Prepare the next inactive closed slot. Put the real checkpoint payload
    # there without its commit word, as if a prefix of the sector reached media.
    index = (checkpoint["id"] - 1) % 32
    old = next(row for row in records if (row["id"] - 1) % 32 == index)
    sector = old["sector"] ^ 1
    sequence = max(row["sequence"] for row in before["valid_slots"]) + 1
    payload = struct.pack("<7I", 0x31574544, sequence, checkpoint["id"],
                          checkpoint["start"], checkpoint["duration"], checkpoint["peak"],
                          (checkpoint["flags"] & 7) | 8)
    prefix = payload + struct.pack("<I", zlib.crc32(payload)) + b"\xff" * (508 - 32)
    data = bytearray(args.source.read_bytes())
    offset = sector * 512
    old_marker = bytes(data[offset+508:offset+512])
    if old_marker == struct.pack("<I", 0x4B4F5744 ^ sequence):
        parser.error("the untouched old marker would validate the test record")
    data[offset:offset+508] = prefix
    with args.output.open("xb") as stream:
        stream.write(data)
    after = images(args.output)
    assert after["closed"] == records and after["latest_open"] == checkpoint
    print(json.dumps({"source_sha256": before["sha256"],
                      "torn_sha256": hashlib.sha256(data).hexdigest(),
                      "sector": sector, "bytes_written": len(prefix),
                      "retained_previous": old, "retained_open": checkpoint,
                      "unwritten_marker_hex": old_marker.hex()}, indent=2))


if __name__ == "__main__":
    main()
