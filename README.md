# teensy41-mram

Arduino-style driver for **Everspin MR25H40** (4 Mb / 512 KB SPI MRAM)
installed in the **Teensy 4.1 back-side FlexSPI2 memory footprint**.

> **Status: untested scaffold.** No chip has been soldered or exercised
> against this code yet. The structure compiles in principle and follows
> the iMXRT1062 FlexSPI conventions, but every line below the public API
> needs hardware verification before you trust it. Issues and PRs welcome.

## Why

Two related ideas are driving this:

1. **Cold-restart parameter memory for a Teensy-based industrial controller.**
   Industrial controllers need a place to keep setpoints, tuning, recipes,
   and totalizers across power cycles. MRAM is a great fit because it's
   byte-writable with effectively unlimited endurance — you can write
   through to it on every parameter change without worrying about wear
   leveling or flash erase cycles.

2. **Standalone Modbus persistent register file on a DIN rail.** A Teensy
   4.1 + MR25H40 + isolated RS-485 (or the Teensy's built-in ethernet PHY
   for Modbus TCP) gives you a networked non-volatile holding-register
   store. Every Modbus write commits directly to MRAM; there's no
   brownout-flush dance because the MRAM *is* the register file.

## Hardware target

- **Board:** Teensy 4.1 (NXP iMXRT1062)
- **Memory:** Everspin MR25H40 in SOIC-8, JEDEC standard SPI flash pinout
- **Slot:** back-side footprint #1 (CS = `FLEXSPI2_A_SS0_B`). Footprint #2
  is not wired in this driver yet.

The MR25H40 is pin-compatible with the W25Q footprint that ships with the
Teensy 4.1, but it speaks the MRAM command set, not the Winbond Flash
command set — which is why PJRC's `LittleFS_QSPIFlash` won't recognize it
and a dedicated driver is needed.

## Interface

Single-bit SPI through FlexSPI2 IP commands. No quad mode (MRAM doesn't
support it). Conservative timing: ~26 MHz SCLK from the stock 132 MHz
FlexSPI2 root clock, well under the MR25H40's 40 MHz spec at 3.3 V.

Polling mode, transfers capped at the 128-byte FIFO depth and chunked at
the API layer. This is a deliberate simplification for the first cut — a
production version would use watermark interrupts and/or DMA.

## Example

```cpp
#include <MR25H40_FlexSPI2.h>

MR25H40 mram;

void setup() {
    Serial.begin(115200);
    if (!mram.begin()) { Serial.println("MRAM not responding"); while (1) {} }

    uint8_t data[32] = { /* ... */ };
    mram.write(0x1000, data, sizeof(data));

    uint8_t back[32];
    mram.read(0x1000, back, sizeof(back));
}
```

See [`examples/BasicReadWrite`](examples/BasicReadWrite) for the simple
sketch, or [`examples/Diagnostics`](examples/Diagnostics) for the
interactive verification harness referenced in [TESTING.md](TESTING.md).

## Testing

[TESTING.md](TESTING.md) is the procedural verification document — what
to check before applying power, what to expect at each bring-up phase,
how to capture clean logic-analyzer traces, and a troubleshooting matrix
mapping symptoms to likely causes. It pairs with the `Diagnostics.ino`
sketch, which provides interactive single-letter commands for each
phase.

## Open questions / things that need verification

Before this is trustworthy, these need eyes on a real board:

1. **Pin map.** Driver assumes back-side footprint #1 routes to FlexSPI2
   on `GPIO_SD_B1_06..11` ALT4. Matches the documented PSRAM/Flash
   footprint, but cross-check against the Teensy 4.1 schematic.
2. **`imxrt.h` macro names.** `FLEXSPI_MCR0_SWRESET`,
   `FLEXSPI_IPCR1_ISEQID(n)`, `FLEXSPI_INTR_IPCMDDONE`, etc. come from
   Teensyduino's core. Fallback literal bit masks are provided for a few;
   if compilation fails, map missing symbols to iMXRT1062 RM §27.
3. **Startup race with PJRC's external-memory probe.** Their probe should
   bail when no PSRAM/Flash JEDEC ID is detected, but if cold-boot is
   flaky, this is the first suspect.
4. **`RDID` (0x9F)** isn't documented on every MR25H40 die rev. Treat
   `readStatus()` as the primary liveness check.
5. **Second back-side slot (SS1).** Not implemented. Needs a separate
   IOMUX pad — verify which pin the Teensy 4.1 routes to it before adding.
6. **Ethernet co-existence.** If you use this alongside NativeEthernet
   for Modbus TCP, check that FlexSPI2 IP-command spins don't starve the
   ethernet ISR. MRAM throughput on single-bit SPI is modest (~3 MB/s
   peak), so a long burst could matter.

## Layout

```
teensy41-mram/
├── src/
│   ├── MR25H40_FlexSPI2.h
│   └── MR25H40_FlexSPI2.cpp
├── examples/
│   └── BasicReadWrite/
│       └── BasicReadWrite.ino
├── library.properties
├── keywords.txt
├── LICENSE
└── README.md
```

Drop the repo folder into your Arduino `libraries/` directory (or symlink
it) and the example shows up under **File → Examples → TeensyMRAM**.

## License

MIT. See [LICENSE](LICENSE).
