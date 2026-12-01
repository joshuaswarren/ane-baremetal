# BMN-02 v8 — the H13 matvec acceptance contract (the device-proven program)

**Generation: RESOLVED.** payload-t6001-v8 embeds
`fixtures/h13-anec/matvec/program-0.anec` (sha
3128f95559d3b758c416e34728aa534fc93d2b3d9e6c9875d64d75718daabd9a,
529,024 bytes) — the H13-generation fp16 matvec, compiled by
mil-hwx-compiler (`h13-source-qualified`), **device-proven on an M1 Max
(T6001) on 2026-10-12: 512/512 output lanes in the 2 ulp / 4
condition-unit band, padding zero, max abs error 0.00755** (the
compiler's receipt). The v7 H14 generation flag is retired for this
object; v7 stays archived as the H14 diagnostic leg.

## The program's layout (the compiler-manifest verbatim numbers)

- **Header: 0x1000 bytes** (mil-hwx-compiler plugins/H13/H13Program.h).
- **Task stream: 628 bytes** at 0x1000; **constant section: 640 bytes
  after the stream**, i.e. the file offset **0x1280 (4736)**, length
  **524,288** — the 512x512 fp16 weights, Apple column-tile packed by
  packWeights (plugins/H13/H13Program.cpp:365-383). Do NOT ship
  row-major weights.
- Content tiles: ceil((0x1000 + 628 + 524,288)/0x4000) = **33 tiles**
  (the anec's own tile array: tiles[0]=33, tiles[4]=2, tiles[5]=2 —
  verified by anec_compare.py::parse_anec: version 1, task_count 1,
  first_task_bytes 628, stream sha 551ae255…, constants sha 27cb971b…).

## The loader model (the v8 payload's role)

The program carries **no addresses** — the task stream binds surfaces by
SLOT SELECTORS (the 6-bit channel selectors in the task word at
task_base+32; bindTasks rewrites them), and the loader assigns the
addresses at load time. **The payload = the loader**: it maps one
contiguous **37-tile IOVA window at 0x10000000** (the anec blob = the
content region, channel 0 = tiles 0-32; the output surface = channel 4 =
tiles 33-34 = buf_out; the input surface = channel 5 = tiles 35-36 =
buf_in0) and sets the bars to the channel bases inside the window:
bar0 = base, bar1 = base+0x1280 (the constants), bar4 = base+0x84000
(the output), bar5 = base+0x8c000 (the input), TQ_ADDR1 = base+0x1000
(the task stream).

## The surfaces (the io table per the compiler manifest)

- **Input, channel 5**: allocation **32,768 bytes**; logical 512 fp16 =
  1024 bytes; nchw [1,512,1,1,64,64]. **512 planes of 64 bytes; the fp16
  value in the FIRST 2 bytes of each plane, the remaining 62 zero**
  (plane stride 0x40; the gate reads lane i at surface[:512*32:32]).
  x[k] = ((37k + 11) mod 257 - 128)/128, residue 0 -> +1/128 (the
  ladder's rule, computed in-payload; the host cross-check fixture:
  ladder-inputs/matvec-in.f16, sha 513c92f1…).
- **Output, channel 4**: allocation **32,768 bytes**; the first 512 fp16
  = y, the remaining bytes zero.
- **The weights**: the constant section (the anec blob's 0x1280), the
  packed order; no separate file; scratchBytes = **0** (no workspace
  window needed — the v5d/v6 root0[0x3F] machinery stays in the binary
  but is not exercised by this program).

## The check (the compiler's own band rule, host-side)

Per output row n: terms = w[n,:] * x[:] in float64; exact = sum(terms);
sumabs = sum(|terms|); want = fp16(exact) with ROUND-HALF-AWAY-FROM-ZERO
(the gate's to_half_away, NOT numpy's default); ulp = max(2^(exp-11),
2^-24) from frexp(|want|), 2^-24 when want == 0. A lane passes iff
isfinite(got) and (|got-want| <= 2*ulp OR |got-exact| <= 4*2^-11*sumabs).
Plus every non-lane byte of the 32,768-byte surface = zero.
Expected: y[0] = 0x3a25, y[1] = 0x388d (the numpy emulation of the same
rule reproduces the golden digest exactly). The device receipt for this
program: 512/512 in band, max abs error 0.00755.

## Expected serial lines

- `build-sha:` + the first 16 hex chars of the v8 payload's sha256.
- `anec size=<the matvec header size> td_size=... td_count=1
  tsk_size=... krn_size=...` (the H13 header values).
- `pmgr chain:` + all 9 words ACTUAL 0xf.
- `darts: 3x sid0 ttbr+tcr+enable+invalidate` + the per-dart readbacks
  (the ttbr/root[0]/root[0x3F]/l2/err — the loader window's mapping).
- `tm: ...`, `enqueue q4:` (the bars = the channel bases), `pushed`.
- `tm_status=0x...` with `finished=3`, then the y surface dump and the
  PASS line (the shape per the payload's report path).

## Build artifacts

- payload-t6001-v8.bin sha
  829dce67936bed6b108bd56cde443725509f0a14befed860b9b7e0e0b95169bf
  (693,984 bytes), banner build-sha de5dfa2c9274dec6.
- payload-t8103-matvec-control.bin sha
  db2af922e5eae18f1fd0d8e6220e7608bdc7e11b2f55a3b1abe3a5887f2e3b18
  (693,856 bytes), the same v8 for the T8103 Gen1 DART path (the
  4K sub-page map per 16K tile).
- The shipped add control 83c81ad3… stays frozen as the reference.
