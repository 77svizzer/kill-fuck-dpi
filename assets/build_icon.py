"""Rebuild logo.ico from the vector master with resvg-py."""
from pathlib import Path
import struct
from resvg_py import svg_to_bytes

source = Path(__file__).with_name("logo.svg")
sizes = (16, 20, 24, 28, 32, 40, 48, 64, 128, 256)
images = [svg_to_bytes(svg_path=str(source), width=n, height=n) for n in sizes]
offset = 6 + 16 * len(images)
with source.with_suffix(".ico").open("wb") as icon:
    icon.write(struct.pack("<HHH", 0, 1, len(images)))
    for n, data in zip(sizes, images):
        assert struct.unpack_from(">II", data, 16) == (n, n)
        icon.write(struct.pack("<BBBBHHII", n % 256, n % 256, 0, 0, 1, 32, len(data), offset))
        offset += len(data)
    icon.writelines(images)
