#!/usr/bin/env python3
"""Inspect only the four runs blob entries from the captured 24 KiB dump.

Item CRC follows ESP-IDF nvs_types.cpp: bytes 0..3, key bytes 8..23,
then value bytes 24..31, with the standard reflected CRC32 seeded 0xffffffff.
The script reads the supplied dump; it never changes the source image.
"""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import zlib


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    raw = args.dump.read_bytes()
    if len(raw) != 6 * 4096:
        parser.error("Expected the captured 24 KiB partition image")
    rows = []
    for offset in (0x1040, 0x1080, 0x10A0, 0x10E0):
        item = raw[offset:offset + 32]
        if item[8:24].split(b"\0", 1)[0] != b"runs":
            parser.error(f"Expected runs entry at partition offset {offset:#x}")
        stored = int.from_bytes(item[4:8], "little")
        calculated = zlib.crc32(item[:4] + item[8:], 0xFFFFFFFF)
        row = {
            "address": hex(0xF00000 + offset),
            "header_hex": item.hex(),
            "stored_header_crc": hex(stored),
            "calculated_header_crc": hex(calculated),
            "header_crc_matches": stored == calculated,
        }
        if item[1] == 0x42:  # ItemType::BLOB_DATA
            size = int.from_bytes(item[24:26], "little")
            if size != 4:
                parser.error("Expected a four-byte runs counter")
            child = raw[offset + 32:offset + 32 + size]
            data_crc = zlib.crc32(child, 0xFFFFFFFF)
            corrected = bytearray(item)
            corrected[28:32] = struct.pack("<I", data_crc)
            corrected_crc = zlib.crc32(corrected[:4] + corrected[8:], 0xFFFFFFFF)
            row.update(
                data_size=size, chunk_index=item[3], child_hex=child.hex(),
                stored_data_crc=hex(int.from_bytes(item[28:32], "little")),
                calculated_data_crc=hex(data_crc),
                data_crc_matches=int.from_bytes(item[28:32], "little") == data_crc,
                header_crc_if_data_crc_correct=hex(corrected_crc),
                stored_header_crc_matches_corrected_data_crc=stored == corrected_crc,
            )
        rows.append(row)
    result = {
        "dump_sha256": hashlib.sha256(raw).hexdigest(),
        "crc_algorithm": "zlib.crc32(payload, 0xffffffff), equivalent to official Linux esp_rom_crc32_le seed convention",
        "entries": rows,
    }
    text = json.dumps(result, indent=2) + "\n"
    if args.output:
        args.output.write_text(text)
    print(text, end="")


if __name__ == "__main__":
    main()
