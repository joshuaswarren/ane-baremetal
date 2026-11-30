# Acceptance contract

A run of `payload-t6001-v5d.bin` (built from `src/`, `CHIP=t6001`) is a
PASS only if the captured serial ends with exactly these three lines
(all three observed in `docs/serial-20261130-pass.log`, 2026-11-30):

```
tm_status=0x00000001 errors 0x22222222 0x22222222 0x00002222 finished=3
lane0 out=0x3e00 want 0x3e00  mismatched lanes: 0/64
ANE_ADD_RESULT PASS
```

Meaning of each line:

- `tm_status=0x00000001 ... finished=3` — the task manager IRQ events
  for all three tracked completions arrived and the task manager went
  idle with no fault latched.
- `lane0 out=0x3e00 want 0x3e00  mismatched lanes: 0/64` — fp16
  1.5 + 1.5 = 3.0 exactly, all 64 lanes correct.
- `ANE_ADD_RESULT PASS` — the payload's own verdict after checking the
  128 valid-lane bytes printed as `RESULT_VALID=<256 hex chars>`.

The `RESULT_VALID=` line is the host-side hash input: SHA-256 over those
128 bytes must match the expected pattern recomputed from the fixture
vectors in `src/payload.c`.

## Failure signatures (documented from real runs)

- `dart fault on dart0 addr ... status 0x80000040` — root-level DART2
  table not mapped for the buffers (run 4, pre-fix).
- `dart fault on dart0 addr ... status 0x80000002` — same class, before
  the microcode workspace root slot was wired (run 5, pre-fix).
Both logs ship in `docs/` as the fault-isolation record.
