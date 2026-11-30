# Run card: bare-metal ANE add, one cycle

Every step below ran as written on 2026-11-30 to produce
`serial-20261130-pass.log` (ANE_ADD_RESULT PASS). Names are neutralized;
`$TOOLS` is the directory holding `bmn-push.py` and the m1n1 proxy client.

## Operational gates (learned the hard way)

1. **Fresh serial catcher first.** Start the debug-USB serial capture
   before recycling the target into the debug-USB proxy. Attaching late
   loses the boot window.
2. **No push before the proxy is ready.** Gate the push on the loader's
   own `Running proxy` line appearing in the captured serial. The
   stage-1 window is short (~15 s); the main loader proxy comes up after
   it closes.
3. **Stream-gated push.** Push the payload only over the serial device
   the proxy actually opened; a push into a stale device hangs the
   cycle.
4. **Generous timeouts.** The serial round trip is ~24 s per command
   chunk; a 600 s capture window is comfortable.
5. **Print the payload sha at boot.** (Caveat fixed after the fact.) The
   shipped v5d binding rested on the push-time checksum only. Payloads
   should print their own SHA-256 at boot so the serial log proves which
   binary ran.

## Cycle

```bash
# 1. fresh catcher (serial capture to kisd.log)
sudo pkill -x kisd; sleep 1
sudo env RUST_LOG=debug nohup $TOOLS/kisd -c 1 > kisd.log 2>&1 &
sleep 2
pgrep -x kisd || { echo KISD-DIED; exit 8; }
sudo ln -sfn /dev/m1n1 /run/tty.target

# 2. recycle the target into the debug-USB proxy (VDM reboot to debugusb
#    over the Type-C controller on i2c-0, address 0x38)
echo 0-0038 | sudo tee /sys/bus/i2c/drivers/tps6598x/unbind >/dev/null
sudo vdmtool -b /dev/i2c-0 -a 0x38 nop
sudo vdmtool -b /dev/i2c-0 -a 0x38 reboot debugusb
echo 0-0038 | sudo tee /sys/bus/i2c/drivers/tps6598x/bind >/dev/null

# 3. gate on the loader proxy
for i in $(seq 1 60); do
  grep -aq "Running proxy" kisd.log && break
  sleep 3
done
grep -aq "Running proxy" kisd.log || { echo NEVER-RAN-PROXY; exit 8; }
sleep 5

# 4. push the payload and capture serial
AURATIMEOUT=30 AURADEVICE=/run/tty.target \
  python3 $TOOLS/bmn-push.py payload-t6001-v5d.bin 0x10100000000 . 600
```

`uart.log` must end with `ANE_ADD_RESULT PASS` (see ACCEPTANCE.md).
