# ETA USB: advanced

[Back to the simple page](../README.md)

What a USB DAC is and how to talk to it, for ETA's players that drive one directly, without Linux's sound system.

It reads the DAC's description, finds its clock, sets the sample rate, sizes each packet and follows the DAC's own pace, so the sound
arrives bit-perfect at the speed the DAC asks for. It doesn't choose the DAC, queue the sound or keep the time: each player does that
its own way.

**Status (2026-12-23):** new. Taken from [eta-receiver](https://github.com/etaaudio/eta-receiver) and
[Lyte OS](https://github.com/etaaudio/lyte-os), which had a copy each and will move to this one. Tested against a pretend DAC only:
this version hasn't played on a real one yet.

```
eta-usb ─▶ eta-receiver ─▶ ETA, ODE
     └───▶ Lyte OS
```

Nothing to install here: start at [ETA](https://github.com/etaaudio/ETA).

## What it drives

USB Audio 2 DACs at high speed, with two channels, 16 to 32 bits, 44.1 to 1411.2 kHz, that tell their own pace (explicit feedback).
Native DSD: `raw` is the setting a DAC calls "raw data" and nothing else. Its descriptors can't say that this is DSD, or in which byte order, so a player that knows sets `dsd` after `dac_parse`; without that it is never used. DSD as DoP goes over it like any 24 bit sound.

## For programmers

`usb_dac.h` says how to use it. Two files, C11, no threads, no allocation. `sh tests/run.sh` on Linux.
`tests/pretend_dac.h` is a DAC in pretend time that players can test against too.

MIT, see `LICENSE`.
