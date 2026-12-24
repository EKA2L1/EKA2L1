"""Rebuild the small EKA1-style E32 test image, without a Symbian SDK or ROM."""

import binascii, pathlib, struct, subprocess, tempfile, os

root = pathlib.Path(__file__).resolve().parents[1]
prefix = os.environ.get("ARM_PREFIX", "arm-vita-eabi-")
with tempfile.TemporaryDirectory() as tmp:
    elf = pathlib.Path(tmp) / "sky.elf"
    raw = elf.with_suffix(".bin")
    subprocess.run(
        [
            prefix + "gcc",
            "-mcpu=arm7tdmi",
            "-marm",
            "-mfloat-abi=soft",
            "-ffreestanding",
            "-fomit-frame-pointer",
            "-O2",
            "-nostdlib",
            "-Wl,--build-id=none",
            "-T",
            root / "guest/link.ld",
            root / "guest/sky.c",
            "-o",
            elf,
        ],
        check=True,
    )
    subprocess.run(
        [prefix + "objcopy", "-O", "binary", "-j", ".text", elf, raw], check=True
    )
    code = raw.read_bytes()
    assert len(code) % 4 == 0 and 0 < len(code) < 65536
uid = struct.pack("<3I", 0x1000007A, 0, 0xE000EA01)
check = binascii.crc_hqx(uid[::2], 0) + (binascii.crc_hqx(uid[1::2], 0) << 16)
s = len(code)
checksum = sum(struct.unpack("<%dI" % (s // 4), code)) & 0xFFFFFFFF
header = uid + struct.pack(
    "<28I",
    check,
    0x434F5045,
    0x2000,
    checksum,
    0,
    1,
    0,
    0,
    0,
    s,
    0,
    4096,
    65536,
    16384,
    0,
    0,
    0x10000,
    0x20000,
    0,
    0,
    0,
    s,
    124,
    0,
    0,
    0,
    0,
    350,
)
blob = header + code
(root / "guest/sky.e32").write_bytes(blob)
print("E32 bytes", len(blob))
