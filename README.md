# ane-baremetal

Our own program runs on the Apple Neural Engine with no operating system. We load a flat binary over the m1n1 debug USB into a 16-inch M1 Max MacBook Pro and vector a CPU to it. The payload powers the ANE, maps its memory through the IOMMUs, enqueues an fp16 add, and prints the result on the serial console. No kernel, no firmware, no driver.

What works today, measured on 2026-11-30:

```
tm_status=0x00000001 errors 0x22222222 0x22222222 0x00002222 finished=3
lane0 out=0x3e00 want 0x3e00  mismatched lanes: 0/64
ANE_ADD_RESULT PASS
```

That is the h13 add program, fp16 1.5 + 1.5 = 3.0, exact, 64 of 64 lanes correct, on bare metal. The payload proves the whole chain by itself: PMGR power-up of the ANE islands, all three DARTs translating, task manager enqueue, IRQ completion, and the output read back through the CPU caches.

## Getting there took three problems

1. The T6001 register map. Engine, DART, and PMGR addresses plus the dockchannel serial console. We control-verified it byte-exact against a T8103 build of the same payload.
2. The t6000 DART is a 16K-page DART2. Leaf index is iova>>14, the physical address sits in GENMASK(39,10) as pa>>14, SUBPAGE_END is 0xfff<<40. The microcode workspace at iova 0x7f100000 lives in iova[37:36]=01, so root0 slot 0x3F must map a second leaf table for it. Every one of the 16 streams needs its per-stream TCR translate-enable bit.
3. The operating procedure. Push only after the loader proxy reports ready, keep the serial catcher attached before the recycle, allow ~24 s serial round trips, and read the DART fault address registers on failure. One caveat we fixed in the run card: payloads should print their own sha at boot, because the v5d result binding rested on the push-time checksum.

The full fault-isolation story, including the two DART-fault runs that preceded the pass, is in `docs/`.

## Repository

- `src/`: the payload, ARM64 assembly entry, the C program, register definitions, linker script, Makefile. `make CHIP=t6001` builds `ane-add-payload.bin`. The T8103 build is the control.
- `tools/bmn-push.py`: push client. It writes the payload at the load address through the m1n1 proxy, cleans caches, vectors CPU0, and captures serial to a log.
- `docs/run-card.md`: the one-cycle run procedure with the operational gates.
- `docs/serial-20261130-pass.log`: the pass capture.
- `ACCEPTANCE.md`: the acceptance contract. It lists the exact expected serial lines and the two documented failure signatures.
- `docs/SHA256SUMS*`: checksums for the shipped binaries and sources.

## Build and run

You need an aarch64 cross toolchain, a Mac that can be reset remotely, and an m1n1 environment on a second machine with USB to the target's debug port.

```sh
make CHIP=t6001
sha256sum ane-add-payload.bin   # compare against docs/SHA256SUMS.v5d
```

Then follow `docs/run-card.md`: start the serial catcher, recycle the target into the debug USB proxy, wait for `Running proxy`, push with `tools/bmn-push.py` at load address 0x10100000000, and check the capture against `ACCEPTANCE.md`. This is a bare boot payload. Run it only on a machine you can recover remotely.

## What is next

- Print the payload sha at boot so every capture self-identifies. Built in the
  v6 and v7 payloads; not yet run on silicon, so the next capture is still
  tied to the push-time checksum.
- More programs than the 64-lane add. The fp16 matvec program is built (v8,
  with its contract in `docs/BMN-02-v8-H13-matvec-CONTRACT.md`): an H13 program
  compiled by mil-hwxc --target H13 and already device-proven on this die
  (mil-hwx-compiler receipts/2026-10-13-h13-matvec-k512-m1max, 512 of 512
  output lanes in band, padding zero). Its program bytes and manifests are in
  `docs/h13-matvec-fixture/`. The v7 payload carries the H14-format matvec and
  found the generation boundary along the way: the H14 program exists only for
  the ANE generation of the M2 and M6, while this payload's engine runs the
  H13 generation, proven by the add program.
- Generalize the workspace map: the microcode workspace root slot is hard-coded
  for this layout today. The v6 and v7 payloads derive the root slots from the
  workspace region itself; the silicon proof waits for the next run.
- Run the matvec payload: v8 is built and staged, and it needs no ESP write at
  all (the program and its weights live in the blob in RAM). The band check is
  the compiler's own host-side gate, so a pass is re-checkable offline.

## Related projects

- [omarchy-ane](https://github.com/joshuaswarren/omarchy-ane)
- [ane-linux-experiments](https://github.com/joshuaswarren/ane-linux-experiments)
- [mil-hwx-compiler](https://github.com/joshuaswarren/mil-hwx-compiler)
- [omarchy-mlx](https://github.com/joshuaswarren/omarchy-mlx)
- [metal2vk](https://github.com/joshuaswarren/metal2vk)
- [coreglass](https://github.com/joshuaswarren/coreglass)
- [omarchy-local-ai](https://github.com/joshuaswarren/omarchy-local-ai)

MIT license. See [LICENSE](LICENSE).
