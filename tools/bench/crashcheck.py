"""Does a viewer stay up with this file? Launches it and reports whether it is still running after 1, 2, 4 and 6 s,
or its exit code (3221225477 = 0xC0000005, an access violation). Found Tenmon closing on a 7-plane cube.

    python crashcheck.py <exe> <file>

Open the file from a folder that holds only it: viewers that read ahead also open its neighbours.
"""
import subprocess
import sys
import time

exe, f = sys.argv[1], sys.argv[2]
p = subprocess.Popen([exe, f])
t0 = time.perf_counter()
for t in (1, 2, 4, 6):
    time.sleep(max(0.0, t - (time.perf_counter() - t0)))
    if p.poll() is not None:
        print(f"{t} s: exited, code {p.returncode} (0x{p.returncode & 0xFFFFFFFF:08X})")
        break
    print(f"{t} s: running")
else:
    p.kill()
