# BMN-02 matvec — acceptance contract (v7, H14 object on H13 engines)

**Generation flag (read first):** payload-t6001-v7 embeds
`fixtures/h14-anec/matvec/program-0.anec` (sha cfb057c907695747c37aadf4b9e2695fdf7d4916dcc3957289aad487c4712e52),
which is H14-format (the M2/M6 ANE generation, per ladder-fp16-digests.json
"the five M6 ANE ladder rungs"). The 16-inch (T6001) and the control
(T8103) are H13-generation engines. The H14 anec format and microcode are
not expected to execute on H13 silicon; this run is a plumbing/queue
diagnostic. A PASS-capable matvec on T6001 needs an H13-target matvec
compiled (mil-hwx-compiler h13 target; no such fixture exists today).

## Expected serial lines (same shape as the add contract)

- `build-sha:` + the first 16 hex chars of the payload's sha256
  (self-identifying banner; verify offline: sha256(image minus the
  final 64-byte trailer) == the trailer's first 32 bytes).
- `anec size=131648 td_size=152 td_count=2 tsk_size=516 krn_size=131072`
  (the matvec anec header values).
- `pmgr chain:` then all 9 words with ACTUAL 0xf (no `rc=`).
- `darts: 3x sid0 ttbr+tcr+enable+invalidate`.
- `tm: TQ_EN |= 0x1000; prty table; irq en`.
- `enqueue q4: bar0=0x00014000 bar1=0x000140a0 size1=0x00250000 btsp=0x00010000 nid1=0x00004002`
  (bar1 = cmd + round_up(152,16); size1 = ((152>>2)-1)<<16; nid count = 2).
- `pushed`.
- `tm_status=0x...` with `finished=2` (two descriptors) or `finished=3`
  if both event lines complete.
- `lane0 out=0x3a25` — **the golden y[0] in fp16** (computed from the
  fixture: fp64 accumulate, IEEE half-even; see the cpu_rule).
- `OUT_HEX=` + the full 16384-byte output surface as 32768 hex chars.
- `ANE_MATVEC_RESULT SURFACE_CLEAN` — the output's 0x200..0x4000 bytes
  must be all zero (the checker's padding rule).

## Expected output digest

- Golden surface sha256 (the 16384-byte output buffer: 256 fp16 y then
  zero pad): `f595b6570d55837387481c7f2609b10ea9c9a4e1a4b61a5cc17356ec28912f4a`
  (ladder-fp16-digests.json rungs.matvec.golden_output_sha256; CPU rule
  y[n] = fp16(sum_k x[k]*W[n][k]), fp64 accumulate, IEEE half-even, W
  un-permuted from kernel.bin by Apple's weight packing).
- Expected y[0] = 0x3a25, y[1] = 0x388d (the numpy fp16 emulation of the
  same rule reproduced the golden sha exactly).
- The host verifies: sha256(the OUT_HEX bytes) == the golden, and
  OUT_HEX[0..1023] == the y bytes within the checker's 2-ulp/2^-13 band.

## Input

- x[k] = ((37k + 11) mod 257 - 128)/128, residue 0 -> +1/128 (the
  ladder's deterministic rule; computed in-payload, no input file).
- The golden input fixture for the host cross-check:
  fixtures/h14-anec/ladder-inputs/matvec-in.f16, sha 513c92f1067e1b1a8ec67157333894c7a4a4b777e68d5651b4908420b0184bf1.

## Build artifacts

- payload-t6001-v7.bin sha
  ebbf4e6031ce22709c5b461c7d4ebce3c32da6c07ca4c70906485fd761f409f9
  (145040 bytes), banner build-sha c662d26000651f73.
- payload-t8103-matvec-control.bin sha
  4f2c4a1e7a2d1d194b356b5f7c67b9f2f284bf3747a5b77437b31e1ae5bb371f
  (144896 bytes), the same matvec payload for the T8103 Gen1 DART path.
- The shipped add control 83c81ad3… stays frozen as the reference
  (unchanged).
