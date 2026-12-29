"""The program must have its platform's protections.

Unix: the system's stack protection, not a linked library's copy. Zig's runtime has its own
__stack_chk_guard with a fixed value. Windows: random 64-bit addresses and no code in data.
"""

import struct
import subprocess
import sys
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
if data.startswith(b"MZ"):
    header = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[header : header + 4] == b"PE\0\0"
    (flags,) = struct.unpack_from("<H", data, header + 24 + 70)
    names = {0x20: "HIGH_ENTROPY_VA", 0x40: "DYNAMIC_BASE", 0x100: "NX_COMPAT"}
    lacking = [name for bit, name in names.items() if not flags & bit]
    sys.exit("The program lacks " + ", ".join(lacking) if lacking else 0)
undefined = subprocess.check_output(["nm", "-u", sys.argv[1]], text=True).split()
names = {name.split("@")[0].lstrip("_") for name in undefined}
sys.exit("stack_chk_fail" not in names and "The stack protection is not the system's")
