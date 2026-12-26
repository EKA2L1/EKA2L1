"""Run the linked ARM ELF from main() with mocked Vita platform calls.
Requires pyelftools and unicorn 2.1. No SELF loader or console OS is involved.
"""

from elftools.elf.elffile import ELFFile
from unicorn import *
from unicorn.arm_const import *
import struct, sys

pack = lambda *x: struct.pack("<%dI" % len(x), *x)
u = Uc(UC_ARCH_ARM, UC_MODE_ARM)
u.reg_write(UC_ARM_REG_C1_C0_2, 0x00F00000)
u.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
with open(sys.argv[1], "rb") as f:
    elf = ELFFile(f)
    syms = {
        s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()
    }
    u.mem_map(0x81000000, 0x100000)
    for seg in elf.iter_segments():
        if seg["p_type"] == "PT_LOAD":
            print("segment", hex(seg["p_vaddr"]), seg["p_memsz"])
            u.mem_write(seg["p_vaddr"], seg.data())
u.mem_map(0x2000000, 0x3000000)
u.reg_write(UC_ARM_REG_SP, 0x4FFFF00)
heap = 0x2000000
screen = 0x4000000
frames = []
logs = []


def getstr(p):
    return bytes(u.mem_read(p, 128)).split(b"\0")[0]


def hook(uc, addr, size, name):
    global heap
    a, b, c, d = (
        uc.reg_read(i)
        for i in [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
    )
    val = 0
    if name in ("malloc", "_malloc_r", "calloc", "_calloc_r"):
        n = {"malloc": a, "_malloc_r": b, "calloc": a * b, "_calloc_r": b * c}[name]
        val = heap
        heap += (n + 31) & ~15
        assert heap < screen
    elif name == "sceKernelGetTLSAddr":
        val = syms["_impure_ptr"]
    elif name == "sceKernelAllocMemBlock":
        val = 42
    elif name == "sceKernelGetMemBlockBase":
        uc.mem_write(b, pack(screen))
    elif name == "sceIoOpen":
        val = 5 if b != 1 else 0xFFFFFFFF
    elif name == "sceIoWrite":
        msg = bytes(uc.mem_read(b, c)).decode()
        logs.append(msg)
        print(msg, end="", flush=True)
        val = c
    elif name == "sceKernelGetProcessTimeWide":
        val = len(frames) * 16667
        uc.reg_write(UC_ARM_REG_R1, 0)
    elif name == "sceCtrlPeekBufferPositive":
        btn = [0, 0x4020, 8, 0, 8, 1, 0, 1][len(frames)]
        uc.mem_write(b, pack(0, 0, btn, 0x80808080))
        val = 1
    elif name == "sceDisplaySetFrameBuf":
        sz, p, pitch, fmt, w, h = struct.unpack("<6I", uc.mem_read(a, 24))
        assert (sz, pitch, fmt, w, h) == (24, 960, 0, 960, 544)
        assert p == screen + 0x200000 * (len(frames) % 2)
        frames.append(bytes(uc.mem_read(p, 960 * 544 * 4)))
        if len(frames) == 8:
            uc.emu_stop()
    uc.reg_write(UC_ARM_REG_R0, val)
    uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))


for name in (
    "malloc _malloc_r calloc _calloc_r free _free_r sceKernelGetTLSAddr sceKernelAllocMemBlock sceKernelGetMemBlockBase sceIoMkdir sceIoOpen sceIoWrite sceIoClose sceKernelGetProcessTimeWide sceCtrlSetSamplingMode sceCtrlPeekBufferPositive sceDisplaySetFrameBuf sceDisplayWaitVblankStart"
).split():
    if syms.get(name):
        a = syms[name] & ~1
        u.hook_add(UC_HOOK_CODE, hook, name, begin=a, end=a)


def fault(uc, kind, p, size, val, data):
    print("memory fault", kind, hex(p), size)
    return False


u.hook_add(UC_HOOK_MEM_INVALID, fault)
try:
    u.emu_start(syms["main"], 0, timeout=60000000)
finally:
    print(
        "pc",
        hex(u.reg_read(UC_ARM_REG_PC)),
        "lr",
        hex(u.reg_read(UC_ARM_REG_LR)),
        len(frames),
        "frames",
    )
assert len(frames) == 8 and "First guest frame OK" in logs
assert not any("detail=" in msg for msg in logs)


def view(f):
    return b"".join(f[3840 * y + 32 : 3840 * y + 2528] for y in range(8, 536))


assert view(frames[0]) != view(frames[1])
assert view(frames[1]) == view(frames[2]) == view(frames[3])
assert view(frames[3]) != view(frames[4])
if len(sys.argv) > 2:
    with open(sys.argv[2], "wb") as out:
        out.write(b"P6\n960 544\n255\n")
        f = frames[1]
        data = bytearray(960 * 544 * 3)
        for i in range(3):
            data[i::3] = f[i::4]
        out.write(data)
print("PASS")
