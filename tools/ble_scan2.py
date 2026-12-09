import asyncio
from bleak import BleakScanner


def cb(device, adv):
    name = device.name or adv.local_name or "<no name>"
    uuids = ",".join(u for u in (adv.service_uuids or []))
    md = adv.manufacturer_data
    mds = ",".join(f"0x{k:04X}:{v.hex()}" for k, v in md.items()) if md else ""
    print(f"  {adv.rssi:>4} dBm  {device.address}  {name}  uuid=[{uuids}]  mfr=[{mds}]")


async def main():
    print("active scan 15s ...")
    async with BleakScanner(detection_callback=cb, scanning_mode="active"):
        await asyncio.sleep(15)
    print("done")


asyncio.run(main())
