// MR25H40 Diagnostics — interactive serial sketch for bring-up and verification.
//
// Connect Teensy 4.1 via USB, open Serial Monitor at 115200, and use the
// single-letter commands listed by 'h' to walk through the test phases
// documented in TESTING.md.

#include <MR25H40_FlexSPI2.h>

MR25H40 mram;

constexpr uint32_t TEST_REGION_BASE = 0x010000;   // 64 KB sandbox region
constexpr uint32_t MARKER_ADDR      = MR25H40::SIZE_BYTES - 64;
constexpr uint32_t MARKER_MAGIC     = 0x4D52414D; // 'MRAM'

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

static uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xEDB88320u & -(int32_t)(c & 1));
    }
    return ~c;
}

static uint32_t readHexFromSerial(uint32_t timeout_ms = 2000) {
    uint32_t v = 0;
    bool started = false;
    uint32_t deadline = millis() + timeout_ms;
    while (millis() < deadline) {
        if (!Serial.available()) continue;
        int ch = Serial.read();
        if (ch == '\r' || ch == '\n' || ch == ' ') { if (started) return v; continue; }
        int d = -1;
        if (ch >= '0' && ch <= '9') d = ch - '0';
        else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
        else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
        if (d < 0) continue;
        v = (v << 4) | d;
        started = true;
        deadline = millis() + timeout_ms;
    }
    return v;
}

static void hexdump(uint32_t addr, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i += 16) {
        Serial.printf("  %06lX  ", (unsigned long)(addr + i));
        for (size_t j = 0; j < 16; j++) {
            if (i + j < n) Serial.printf("%02X ", p[i + j]); else Serial.print("   ");
        }
        Serial.print(" ");
        for (size_t j = 0; j < 16 && i + j < n; j++) {
            uint8_t c = p[i + j];
            Serial.print((c >= 0x20 && c < 0x7F) ? (char)c : '.');
        }
        Serial.println();
    }
}

// ---------------------------------------------------------------------------
// Tests (each returns true on pass)
// ---------------------------------------------------------------------------

static bool test_liveness() {
    uint8_t s = mram.readStatus();
    Serial.printf("  status = 0x%02X\n", s);
    if (s == 0xFF) { Serial.println("  FAIL: bus reads as floating (0xFF)"); return false; }
    return true;
}

static bool test_singleByte() {
    uint8_t orig, val = 0xA5, back = 0;
    mram.read(TEST_REGION_BASE, &orig, 1);
    mram.write(TEST_REGION_BASE, &val, 1);
    mram.read(TEST_REGION_BASE, &back, 1);
    mram.write(TEST_REGION_BASE, &orig, 1);
    Serial.printf("  wrote 0xA5, read 0x%02X — %s\n", back, (back == val) ? "PASS" : "FAIL");
    return back == val;
}

static bool test_transferSizes() {
    static const size_t sizes[] = { 1, 2, 3, 4, 8, 16, 64, 127, 128, 129, 200, 256, 257, 511, 1024 };
    static uint8_t wbuf[1024], rbuf[1024];
    for (size_t i = 0; i < sizeof(wbuf); i++) wbuf[i] = (uint8_t)(i * 13 + 7);
    bool all = true;
    for (size_t s : sizes) {
        memset(rbuf, 0, s);
        mram.write(TEST_REGION_BASE, wbuf, s);
        mram.read (TEST_REGION_BASE, rbuf, s);
        bool ok = memcmp(wbuf, rbuf, s) == 0;
        Serial.printf("    %4u B: %s\n", (unsigned)s, ok ? "PASS" : "FAIL");
        if (!ok) all = false;
    }
    return all;
}

static bool test_addressBoundaries() {
    static const uint32_t addrs[] = {
        0x000000, 0x000001, 0x0000FF, 0x000100, 0x00FFFF, 0x010000,
        MR25H40::SIZE_BYTES - 1024,
        MR25H40::SIZE_BYTES - 80   // just before marker region
    };
    uint8_t pattern[16], orig[16], back[16];
    for (int i = 0; i < 16; i++) pattern[i] = (uint8_t)(i * 17 + 0x33);
    bool all = true;
    for (uint32_t a : addrs) {
        mram.read(a, orig, 16);
        mram.write(a, pattern, 16);
        mram.read(a, back, 16);
        mram.write(a, orig, 16);
        bool ok = memcmp(pattern, back, 16) == 0;
        Serial.printf("    addr 0x%06lX: %s\n", (unsigned long)a, ok ? "PASS" : "FAIL");
        if (!ok) all = false;
    }
    return all;
}

static bool test_patterns() {
    constexpr size_t N = 256;
    uint8_t buf[N], back[N];
    bool all = true;
    auto run = [&](const char* name) {
        mram.write(TEST_REGION_BASE, buf, N);
        memset(back, 0, N);
        mram.read(TEST_REGION_BASE, back, N);
        bool ok = memcmp(buf, back, N) == 0;
        Serial.printf("    %-14s %s\n", name, ok ? "PASS" : "FAIL");
        if (!ok) all = false;
    };
    memset(buf, 0x00, N);                                    run("all zeros");
    memset(buf, 0xFF, N);                                    run("all ones");
    for (size_t i = 0; i < N; i++) buf[i] = 1 << (i & 7);    run("walking ones");
    for (size_t i = 0; i < N; i++) buf[i] = ~(1 << (i & 7)); run("walking zeros");
    for (size_t i = 0; i < N; i++) buf[i] = (uint8_t)i;      run("address-as-data");
    return all;
}

static bool test_fullMemory() {
    constexpr size_t CHUNK = 256;
    uint8_t buf[CHUNK];
    const uint32_t LIMIT = MR25H40::SIZE_BYTES - 256; // leave marker region alone

    Serial.println("  Writing 512 KB (address-as-data)...");
    uint32_t t0 = millis();
    for (uint32_t a = 0; a < LIMIT; a += CHUNK) {
        for (size_t i = 0; i < CHUNK; i++) buf[i] = (uint8_t)((a + i) & 0xFF);
        mram.write(a, buf, CHUNK);
    }
    uint32_t t_w = millis() - t0;

    Serial.println("  Verifying...");
    t0 = millis();
    uint32_t errors = 0;
    for (uint32_t a = 0; a < LIMIT; a += CHUNK) {
        mram.read(a, buf, CHUNK);
        for (size_t i = 0; i < CHUNK; i++) {
            if (buf[i] != (uint8_t)((a + i) & 0xFF)) {
                if (errors < 8) {
                    Serial.printf("    mismatch at 0x%06lX: got 0x%02X expected 0x%02X\n",
                                  (unsigned long)(a + i), buf[i], (uint8_t)((a + i) & 0xFF));
                }
                errors++;
            }
        }
    }
    uint32_t t_r = millis() - t0;
    Serial.printf("  write %lu ms (%.0f KB/s), read %lu ms (%.0f KB/s), errors=%lu\n",
                  (unsigned long)t_w, LIMIT / 1024.0f / (t_w / 1000.0f),
                  (unsigned long)t_r, LIMIT / 1024.0f / (t_r / 1000.0f),
                  (unsigned long)errors);
    return errors == 0;
}

static bool test_sleepWake() {
    uint8_t v = 0x99, b = 0;
    mram.write(TEST_REGION_BASE, &v, 1);
    mram.sleep();
    delay(10);
    mram.wake();
    mram.read(TEST_REGION_BASE, &b, 1);
    bool ok = (b == v);
    Serial.printf("  read back 0x%02X after sleep/wake — %s\n", b, ok ? "PASS" : "FAIL");
    return ok;
}

struct __attribute__((packed)) Marker {
    uint32_t magic;
    uint32_t boot_count;
    uint32_t millis_at_write;
    uint8_t  signature[48];
    uint32_t crc;
};

static void cmd_persistenceWrite() {
    Marker prev;
    mram.read(MARKER_ADDR, &prev, sizeof(prev));
    Marker m{};
    m.magic = MARKER_MAGIC;
    m.boot_count = (prev.magic == MARKER_MAGIC) ? prev.boot_count + 1 : 1;
    m.millis_at_write = millis();
    for (int i = 0; i < 48; i++) m.signature[i] = (uint8_t)random(256);
    m.crc = crc32((uint8_t*)&m, sizeof(m) - 4);
    mram.write(MARKER_ADDR, &m, sizeof(m));
    Serial.printf("  marker written: boot_count=%lu, crc=0x%08lX\n",
                  (unsigned long)m.boot_count, (unsigned long)m.crc);
    Serial.println("  Now power-cycle the Teensy (USB unplug + replug) and run 'V'.");
}

static void cmd_persistenceVerify() {
    Marker m;
    mram.read(MARKER_ADDR, &m, sizeof(m));
    if (m.magic != MARKER_MAGIC) {
        Serial.printf("  FAIL: magic 0x%08lX != expected 0x%08lX. Run 'P' first.\n",
                      (unsigned long)m.magic, (unsigned long)MARKER_MAGIC);
        return;
    }
    uint32_t c = crc32((uint8_t*)&m, sizeof(m) - 4);
    if (c != m.crc) {
        Serial.printf("  FAIL: CRC mismatch (got 0x%08lX, stored 0x%08lX)\n",
                      (unsigned long)c, (unsigned long)m.crc);
        return;
    }
    Serial.printf("  PASS: boot_count=%lu, last write at %lu ms uptime, CRC valid\n",
                  (unsigned long)m.boot_count, (unsigned long)m.millis_at_write);
}

static void cmd_enduranceLoop() {
    Serial.println("  Hammering one address for 60 s. Press any key to stop early.");
    Serial.read();
    uint32_t start = millis();
    uint32_t iters = 0, errors = 0;
    uint8_t  v, b;
    while (millis() - start < 60000) {
        v = (uint8_t)(iters & 0xFF);
        mram.write(TEST_REGION_BASE, &v, 1);
        mram.read (TEST_REGION_BASE, &b, 1);
        if (b != v) errors++;
        iters++;
        if (Serial.available()) { Serial.read(); break; }
    }
    uint32_t dt = millis() - start;
    Serial.printf("  %lu iters in %lu ms (%.0f/s), errors=%lu\n",
                  (unsigned long)iters, (unsigned long)dt,
                  iters * 1000.0f / dt, (unsigned long)errors);
}

static void cmd_logicAnalyzerProbe() {
    Serial.println("  Repeating write-then-read cycles every 50 ms.");
    Serial.println("  Probe SCLK / MOSI / MISO / CS at the SOIC-8 chip pads.");
    Serial.println("  Press any key to stop.");
    while (Serial.available()) Serial.read();
    uint8_t buf[8];
    for (int i = 0; i < 8; i++) buf[i] = 0xA0 | i;
    uint8_t rb[8];
    while (!Serial.available()) {
        mram.write(TEST_REGION_BASE, buf, 8);
        delay(25);
        mram.read(TEST_REGION_BASE, rb, 8);
        delay(25);
    }
    Serial.read();
    Serial.println("  stopped.");
}

// ---------------------------------------------------------------------------
// Command dispatch
// ---------------------------------------------------------------------------

static void cmd_info() {
    Serial.printf("  size       = %lu bytes (4 Mb)\n", (unsigned long)MR25H40::SIZE_BYTES);
    Serial.printf("  status     = 0x%02X\n", mram.readStatus());
    Serial.printf("  RDID       = 0x%06lX  (may be 0x000000 on some die revs)\n",
                  (unsigned long)mram.readDeviceId());
}

static void cmd_dump() {
    Serial.print("  address (hex): ");
    uint32_t a = readHexFromSerial();
    Serial.printf("0x%06lX\n", (unsigned long)a);
    uint8_t buf[64];
    mram.read(a, buf, sizeof(buf));
    hexdump(a, buf, sizeof(buf));
}

static void cmd_writePattern() {
    Serial.print("  address (hex): ");
    uint32_t a = readHexFromSerial();
    Serial.printf("0x%06lX\n", (unsigned long)a);
    uint8_t buf[64];
    for (int i = 0; i < 64; i++) buf[i] = (uint8_t)(i ^ 0x5A);
    mram.write(a, buf, sizeof(buf));
    Serial.println("  wrote 64-byte pattern, dump:");
    uint8_t rb[64];
    mram.read(a, rb, sizeof(rb));
    hexdump(a, rb, sizeof(rb));
}

static void help() {
    Serial.println();
    Serial.println("Commands:");
    Serial.println("  h        help");
    Serial.println("  i        info (size, status, RDID)");
    Serial.println("  d        dump 64 bytes at hex address");
    Serial.println("  w        write 64-byte pattern at hex address (destructive)");
    Serial.println("  1        test: liveness (status reg)");
    Serial.println("  2        test: single-byte write/read");
    Serial.println("  3        test: transfer sizes 1..1024 (boundary)");
    Serial.println("  4        test: address boundaries");
    Serial.println("  5        test: patterns (zeros, ones, walking, addr-as-data)");
    Serial.println("  6        test: full 512 KB write+verify (slow, ~30 s)");
    Serial.println("  7        test: sleep/wake data retention");
    Serial.println("  A        run tests 1-5 in sequence");
    Serial.println("  P        write persistence marker");
    Serial.println("  V        verify persistence marker (run after power cycle)");
    Serial.println("  E        endurance loop, 60 s");
    Serial.println("  L        logic-analyzer probe mode");
    Serial.println();
}

void setup() {
    Serial.begin(115200);
    while (!Serial && millis() < 4000) {}

    Serial.println();
    Serial.println("=========================================");
    Serial.println(" MR25H40 Diagnostics (Teensy 4.1 FlexSPI2)");
    Serial.println("=========================================");

    if (!mram.begin()) {
        Serial.println();
        Serial.println("FATAL: mram.begin() returned false.");
        Serial.println(" - Check chip orientation (pin 1 dot)");
        Serial.println(" - Check soldering on all 8 pads");
        Serial.println(" - Verify 3V3 reaches VCC pin");
        Serial.println(" - Confirm pin map matches your Teensy 4.1 footprint");
        while (1) { delay(1000); }
    }

    cmd_info();
    help();
}

void loop() {
    if (!Serial.available()) return;
    int c = Serial.read();
    switch (c) {
        case 'h': case '?': help(); break;
        case 'i': cmd_info(); break;
        case 'd': cmd_dump(); break;
        case 'w': cmd_writePattern(); break;
        case '1': test_liveness(); break;
        case '2': test_singleByte(); break;
        case '3': test_transferSizes(); break;
        case '4': test_addressBoundaries(); break;
        case '5': test_patterns(); break;
        case '6': test_fullMemory(); break;
        case '7': test_sleepWake(); break;
        case 'A': {
            int passed = 0, total = 5;
            passed += test_liveness();
            passed += test_singleByte();
            passed += test_transferSizes();
            passed += test_addressBoundaries();
            passed += test_patterns();
            Serial.printf("\n  Summary: %d/%d passed\n", passed, total);
            break;
        }
        case 'P': cmd_persistenceWrite(); break;
        case 'V': cmd_persistenceVerify(); break;
        case 'E': cmd_enduranceLoop(); break;
        case 'L': cmd_logicAnalyzerProbe(); break;
        case '\r': case '\n': case ' ': break;
        default: Serial.printf("  unknown command '%c' — press 'h' for help\n", (char)c); break;
    }
}
