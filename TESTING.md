# Testing and Verification Procedure

This document describes how to verify a freshly soldered MR25H40 in the
Teensy 4.1 back-side FlexSPI2 footprint, end-to-end, before trusting the
driver in a real application.

The runtime checks are implemented in
[`examples/Diagnostics/Diagnostics.ino`](examples/Diagnostics/Diagnostics.ino).
Open the Serial Monitor at **115200 baud** and use the single-letter commands
listed below (or press `h` for help).

---

## Phase 0 — before applying power

These are physical checks, done with the Teensy unpowered.

- [ ] **Visual.** Chip orientation matches the silkscreen pin-1 mark. All
      eight pads are wetted, no solder bridges between adjacent pads
      (especially `DATA0`/`DATA1` and `WP`/`HOLD`).
- [ ] **Continuity.** `VCC` pad to a 3V3 net point on the Teensy. `GND`
      pad to a Teensy GND pin.
- [ ] **Shorts.** Multimeter resistance from `VCC` to `GND` should be in
      the kΩ–MΩ range, never near 0.
- [ ] **Pin-to-pin shorts.** Each chip pin to its neighbors: open circuit.

If any of these fail, do **not** apply power — fix the build issue first.

---

## Phase 1 — first power-on

- [ ] Plug in USB. Teensy should enumerate normally.
- [ ] (Optional but recommended) Measure USB current draw before and
      after soldering the MRAM. The MR25H40 standby current is ~3 mA;
      anything materially higher than that (especially >20 mA) suggests
      a configuration error or partial short — unplug immediately.

---

## Phase 2 — liveness (`1`)

Flash `Diagnostics.ino`. On boot you should see:

```
 MR25H40 Diagnostics (Teensy 4.1 FlexSPI2)
  size       = 524288 bytes (4 Mb)
  status     = 0x00   (or some value < 0xFF)
  RDID       = 0x000000  (may be 0x000000 on some die revs)
```

If `begin()` returns false you get a `FATAL` block instead. The status
register reading `0xFF` is the classic "bus is floating, chip never
responded" symptom — work down the checklist in the fatal message.

Then run `1` to see the status register explicitly. Anything that's not
`0xFF` is a pass.

---

## Phase 3 — single byte (`2`)

Writes `0xA5` to address `0x10000`, reads it back, restores the original
byte. This is the smallest possible exercise of the
WREN → WRITE → READ pipeline through your LUT.

Expected output: `wrote 0xA5, read 0xA5 — PASS`.

If you see `0x00`, `0xFF`, or `0xA5` repeated four times across the
buffer, suspect FIFO endianness or `IDATSZ` mis-setting in the IP-command
helpers.

---

## Phase 4 — transfer sizes (`3`)

Walks transfer sizes `1, 2, 3, 4, 8, 16, 64, 127, 128, 129, 200, 256, 257,
511, 1024` bytes. This is the critical test for the chunking logic in
`read()` / `write()`: 128 is exactly the FIFO depth, and 129 forces the
API layer to split into multiple IP commands.

Common failure pattern: `1..128` all PASS, `129..` all FAIL. That means
chunking is broken — check the loop in `MR25H40::read()` / `write()` in
`MR25H40_FlexSPI2.cpp`.

---

## Phase 5 — address boundaries (`4`)

Verifies that 24-bit addressing works at:

- `0x000000` (first byte)
- `0x000001`, `0x0000FF`, `0x000100` (byte-pair / page-style boundaries)
- `0x00FFFF`, `0x010000` (16-bit address boundary — important if a
  16-bit cast slipped into the LUT or driver)
- `SIZE_BYTES - 1024` (near top)
- `SIZE_BYTES - 80` (just below the persistence marker region)

If only the high addresses fail, your `RADDR_SDR` instruction in the LUT
is probably configured for fewer than 24 bits.

---

## Phase 6 — pattern integrity (`5`)

Writes and reads back 256-byte buffers with five patterns:

- all zeros
- all ones
- walking ones (`0x01, 0x02, 0x04, 0x08, ...`)
- walking zeros (`0xFE, 0xFD, 0xFB, ...`)
- address-as-data (`buf[i] = i`)

Catches stuck bits and crosstalk on the data lines. If a particular bit
position fails across all patterns, suspect a short or open on the
corresponding `DATA0`/`DATA1` trace.

---

## Phase 7 — full memory pass (`6`)

Writes and verifies 512 KB. Also reports throughput. Expected rough
numbers at the default ~26 MHz SCLK, single-bit SPI, 128-byte chunks
with polling overhead:

- write: ≈ 200–300 KB/s
- read:  ≈ 250–350 KB/s

If you see <50 KB/s you're paying a lot more polling overhead than
expected — worth profiling once basic function is confirmed.

---

## Phase 8 — sleep / wake (`7`)

Writes a known byte, issues `SLEEP` (`0xB9`), waits 10 ms, issues `WAKE`
(`0xAB`), reads back. Verifies that data survives the deep-power-down
cycle and that the chip wakes up correctly.

If the read returns `0xFF`, the wake-up isn't completing before the next
command — bump the `delayMicroseconds(500)` in `MR25H40::wake()`.

---

## Phase 9 — persistence across power cycle (`P` → unplug → `V`)

This is the **defining MRAM test** — the whole reason to use MRAM
instead of PSRAM.

1. Run `P`. The sketch writes a marker containing a magic word, a boot
   counter, a timestamp, 48 random bytes, and a CRC32 over all of it,
   into the last 64 bytes of the chip.
2. Unplug the Teensy USB cable (or remove external power if it's
   running standalone). Wait several seconds.
3. Plug back in. Open Serial Monitor.
4. Run `V`. Expected:
   ```
   PASS: boot_count=N, last write at <ms> uptime, CRC valid
   ```
5. Run `P` again, power-cycle, run `V` — the boot counter should
   increment by one each cycle. This confirms not just that data
   survives but that the read-modify-write path works correctly.

A `CRC mismatch` after power cycle would indicate either bit corruption
during retention (unexpected for MRAM and worth investigating) or a
read-path inconsistency between sessions.

---

## Phase 10 — endurance sanity (`E`)

Hammers a single address for 60 seconds: write, read, compare, repeat.
MR25H40 is rated for >10¹⁴ writes/byte so this test will not wear it
out — it's exercising the IP-command engine under sustained load. You
want zero errors and steady throughput throughout.

---

## Phase 11 — logic-analyzer trace (`L`)

Drives a repeating write/read pattern at low rate so you can capture
clean SPI frames on a logic analyzer (Saleae, Logic Pro, sigrok, etc.).

Recommended probe points: directly at the **SOIC-8 chip pads** (back of
the Teensy). The pads are small but accessible with a needle probe or
0.1" pogo pins. Mapping:

| SOIC-8 pin | Function | Teensy net |
|---|---|---|
| 1 | CS_N        | `FLEXSPI2_A_SS0_B`  (GPIO_SD_B1_11) |
| 2 | SO (DATA1)  | `FLEXSPI2_A_DATA01` (GPIO_SD_B1_08) |
| 3 | WP_N        | `FLEXSPI2_A_DATA02` (GPIO_SD_B1_09) |
| 4 | GND         | GND |
| 5 | SI (DATA0)  | `FLEXSPI2_A_DATA00` (GPIO_SD_B1_07) |
| 6 | SCK         | `FLEXSPI2_A_SCLK`   (GPIO_SD_B1_06) |
| 7 | HOLD_N      | `FLEXSPI2_A_DATA03` (GPIO_SD_B1_10) |
| 8 | VCC (3V3)   | 3V3 |

What to look for on a clean READ frame:

1. `CS` falls.
2. SCK runs for 8 cycles, MOSI carries `0x03` (READ opcode), MSB first.
3. SCK runs for 24 more cycles, MOSI carries the 24-bit address, MSB first.
4. SCK runs for `8 × N` cycles, MISO carries the data, MSB first.
5. `CS` rises.

`WP_N` and `HOLD_N` should idle high. If they ever drop, the IOMUXC pad
config is asserting them — they should be left as inputs from the MCU's
perspective when running single-bit SPI.

---

## Troubleshooting matrix

| Symptom | Likely cause |
|---|---|
| `begin()` returns false, status = `0xFF` | No SPI traffic reaching the chip — pin mux ALT mode wrong, or chip not getting 3V3 |
| `begin()` true, but data reads back as garbage | LUT misconfigured (wrong opcode or pad count), or FIFO endianness reversed |
| Single byte works, larger transfers fail | `IDATSZ` not being set correctly in `IPCR1`, or FIFO not drained between commands |
| Sizes ≤ 128 pass, > 128 fail | API-layer chunking bug in `read()` / `write()` |
| High addresses fail, low addresses pass | `RADDR_SDR` configured for fewer than 24 bits in LUT |
| Reads work, writes don't persist | `WREN` not being issued before WRITE, or WREN sequence broken |
| Intermittent corruption at high speed | SCLK too fast for board layout — lower the FlexSPI2 clock divider |
| Persistence test fails after power cycle | Either the chip is not actually MRAM (FRAM/EEPROM?) or VCC dropped before the WRITE completed — add bulk capacitance on 3V3 |

---

## Hardware needed

Minimum:

- Teensy 4.1 with MR25H40 soldered to back-side footprint #1
- USB cable, a host computer with Arduino IDE + Teensyduino installed

Strongly recommended for first bring-up:

- Multimeter (continuity / resistance for Phase 0)
- Logic analyzer with ≥ 50 MS/s sampling and ≥ 4 channels (Phase 11)
- Bench supply or USB power meter (Phase 1 current measurement)
