# LwRB (vendored)

Lightweight ring buffer by Tilen MAJERLE.

- Upstream: https://github.com/MaJerle/lwrb
- Version: v3.4.0
- License: MIT (see `LICENSE`)
- Files: `lwrb.c`, `lwrb.h` (from `lwrb/src/lwrb/lwrb.c` and `lwrb/src/include/lwrb/lwrb.h`)

The RP2040 build defines `LWRB_DISABLE_ATOMIC=1` because the ring is used from a
single core. If the ring is later shared with core1 or an ISR, remove that define
and make sure the toolchain provides the required atomic operations (Cortex-M0+
has no LDREX/STREX).
