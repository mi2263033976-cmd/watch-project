import asyncio
from bleak import BleakScanner


async def main():
    print("scanning 10s ...")
    found = await BleakScanner.discover(timeout=10.0, return_adv=True)
    rows = []
    for addr, (dev, adv) in found.items():
        name = dev.name or adv.local_name or "<no name>"
        rows.append((adv.rssi, addr, name, adv.service_uuids))
    rows.sort(key=lambda r: r[0], reverse=True)
    print(f"found {len(rows)} device(s)")
    for rssi, addr, name, uuids in rows:
        extra = "" if not uuids else "  svc=" + ",".join(u[:8] for u in uuids[:3])
        print(f"  RSSI {rssi:>4}  {addr}  {name}{extra}")


asyncio.run(main())
