"""The program must use the system's stack protection, not a linked library's copy.

Zig's runtime has its own __stack_chk_guard with a fixed value.
"""

import subprocess
import sys

undefined = subprocess.check_output(["nm", "-u", sys.argv[1]], text=True).split()
names = {name.split("@")[0].lstrip("_") for name in undefined}
sys.exit("stack_chk_fail" not in names and "The stack protection is not the system's")
