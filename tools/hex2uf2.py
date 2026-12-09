"""Intel HEX -> UF2，只保留 >= cut 的地址，避免写到 SoftDevice / bootloader 区。"""
import struct
import sys

MAGIC0 = 0x0A324655
MAGIC1 = 0x9E5D5157
MAGIC_END = 0x0AB16F30
FAMILY = 0xADA52840
PAYLOAD = 256


def parse_hex(path):
    mem = {}
    upper = 0
    with open(path, "r", encoding="ascii", errors="ignore") as f:
        for line in f:
            line = line.strip()
            if not line.startswith(":"):
                continue
            raw = bytes.fromhex(line[1:])
            n, addr, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
            data = raw[4:4 + n]
            if rtype == 0x00:
                for i, b in enumerate(data):
                    mem[upper + addr + i] = b
            elif rtype == 0x04:
                upper = ((data[0] << 8) | data[1]) << 16
            elif rtype == 0x02:
                upper = ((data[0] << 8) | data[1]) << 4
    return mem


def main():
    src, dst, cut = sys.argv[1], sys.argv[2], int(sys.argv[3], 0)
    mem = parse_hex(src)
    addrs = sorted(a for a in mem if a >= cut)
    if not addrs:
        print("no data above cut")
        return
    start = addrs[0] - (addrs[0] % PAYLOAD)
    end = addrs[-1] + 1
    end = start + ((end - start + PAYLOAD - 1) // PAYLOAD) * PAYLOAD

    blocks = []
    for base in range(start, end, PAYLOAD):
        chunk = bytes(mem.get(base + i, 0xFF) for i in range(PAYLOAD))
        blocks.append((base, chunk))

    with open(dst, "wb") as f:
        for idx, (base, chunk) in enumerate(blocks):
            hdr = struct.pack("<IIIIIIII", MAGIC0, MAGIC1, 0x00002000, base,
                              PAYLOAD, idx, len(blocks), FAMILY)
            blk = hdr + chunk
            blk += b"\x00" * (512 - len(blk) - 4)
            blk += struct.pack("<I", MAGIC_END)
            assert len(blk) == 512, len(blk)
            f.write(blk)

    print(f"cut=0x{cut:X}  start=0x{start:X}  end=0x{end:X}  blocks={len(blocks)}  out={dst}")
    sp = struct.unpack("<I", bytes(mem.get(start + i, 0xFF) for i in range(4)))[0]
    rv = struct.unpack("<I", bytes(mem.get(start + 4 + i, 0xFF) for i in range(4)))[0]
    print(f"vector @0x{start:X}: SP=0x{sp:08X}  Reset=0x{rv:08X}")


main()
