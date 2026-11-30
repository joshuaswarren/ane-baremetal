#!/usr/bin/env python3
"""Push a raw bare-metal payload at a fixed load address and capture its UART.

Usage: python3 bmn-push.py PAYLOAD LOAD_ADDR OUTDIR [SECONDS]
- Runs wherever the m1n1 proxy is up and the target is sitting in its
  Debug USB proxy window.
- AURADEVICE selects the serial device (default: a /dev/ttyUSBn).
- Writes the payload at LOAD_ADDR, cleans caches, vectors CPU0 to it with
  no bootargs, then captures the payload's serial output into
  OUTDIR/uart.log for SECONDS (default 600).
- The way back afterwards: reboot the target into its normal boot chain.
"""
import os
import pathlib
import sys
import time

sys.path.append(os.environ.get('AURAPROXY', './m1n1-proxyclient'))
from m1n1.setup import *  # noqa: F401,F403 - provides u, p, iface

PAYLOAD = sys.argv[1]
LOAD_ADDR = int(sys.argv[2], 0)
OUTDIR = sys.argv[3]
SECONDS = float(sys.argv[4]) if len(sys.argv) > 4 else 600.0

data = pathlib.Path(PAYLOAD).read_bytes()
print(f'payload {len(data)} bytes -> LOAD_ADDR 0x{LOAD_ADDR:x}', flush=True)
iface.writemem(LOAD_ADDR, data)
p.dc_cvac(LOAD_ADDR, len(data))
p.ic_ivau(LOAD_ADDR, len(data))
print('vectoring CPU0 to the payload; capturing UART', flush=True)
p.request(p.P_VECTOR, LOAD_ADDR, 0, 0, 0, 0)

deadline = time.monotonic() + SECONDS
out = pathlib.Path(OUTDIR) / 'uart.log'
with out.open('wb') as log:
    while time.monotonic() < deadline:
        chunk = iface.dev.read(4096)
        if chunk:
            log.write(chunk)
            log.flush()
            sys.stdout.write(chunk.decode('latin1'))
            sys.stdout.flush()
print(f'\ncapture window closed, wrote {out}', flush=True)
