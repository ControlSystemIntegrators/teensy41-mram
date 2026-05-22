#include "MR25H40_FlexSPI2.h"

// ---------------------------------------------------------------------------
// Notes / open issues (read before flashing to a real board):
//
// 1. PIN MAP: assumes Teensy 4.1 back-side footprint #1 routes to FlexSPI2 on
//    GPIO_SD_B1_06..11 ALT4 (matches the PSRAM/Flash footprint PJRC ships).
//    Footprint #2 (second chip) requires a separate SS1 pad — not handled.
//
// 2. CLOCK: assumes the Teensy startup leaves the FlexSPI2 root clock at the
//    Teensyduino default (132 MHz). MCR0 divider settings below yield ~26 MHz
//    SCLK, comfortably under MR25H40 spec (40 MHz, 3.3 V).
//
// 3. BIT NAMES: macros like FLEXSPI_MCR0_SWRESET, FLEXSPI_IPCR1_ISEQID(n),
//    FLEXSPI_INTR_IPCMDDONE come from Teensyduino's imxrt.h. If your core
//    version doesn't define them, fall back to literal bit masks from the
//    iMXRT1062 RM §27 (FlexSPI chapter).
//
// 4. STARTUP RACE: Teensyduino's external-RAM probe also touches FlexSPI2.
//    It bails out when no PSRAM/Flash is found, so by the time begin() runs
//    we can safely reset and reconfigure. If you ever see weird state on
//    cold boot, that probe is the first place to look.
//
// 5. The "RDID" command (0x9F) is not documented on every MR25H40 die rev.
//    Use readStatus() as the primary liveness check.
// ---------------------------------------------------------------------------

namespace {

// LUT sequence indices
constexpr uint8_t SEQ_READ  = 0;
constexpr uint8_t SEQ_WRITE = 1;
constexpr uint8_t SEQ_RDSR  = 2;
constexpr uint8_t SEQ_WREN  = 3;
constexpr uint8_t SEQ_SLEEP = 4;
constexpr uint8_t SEQ_WAKE  = 5;
constexpr uint8_t SEQ_RDID  = 6;
constexpr uint8_t SEQ_WRSR  = 7;

// MR25H40 opcodes
constexpr uint8_t OP_WREN  = 0x06;
constexpr uint8_t OP_RDSR  = 0x05;
constexpr uint8_t OP_WRSR  = 0x01;
constexpr uint8_t OP_READ  = 0x03;
constexpr uint8_t OP_WRITE = 0x02;
constexpr uint8_t OP_SLEEP = 0xB9;
constexpr uint8_t OP_WAKE  = 0xAB;
constexpr uint8_t OP_RDID  = 0x9F;

// FlexSPI LUT instruction opcodes (iMXRT1062 RM §27.6.1.18 Table 27-44)
constexpr uint8_t LUT_CMD_SDR   = 0x01;
constexpr uint8_t LUT_RADDR_SDR = 0x02;
constexpr uint8_t LUT_READ_SDR  = 0x09;
constexpr uint8_t LUT_WRITE_SDR = 0x08;
constexpr uint8_t LUT_STOP      = 0x00;

constexpr uint8_t PAD_1 = 0;   // 1-bit (single-line) SPI

constexpr uint16_t lutInstr(uint8_t op, uint8_t pad, uint8_t operand) {
    return (uint16_t(op) << 10) | (uint16_t(pad) << 8) | operand;
}
constexpr uint32_t lutPair(uint16_t i0, uint16_t i1) {
    return (uint32_t(i1) << 16) | i0;
}

inline void lutUnlock() { FLEXSPI2_LUTKEY = 0x5AF05AF0; FLEXSPI2_LUTCR = 0x02; }
inline void lutLock  () { FLEXSPI2_LUTKEY = 0x5AF05AF0; FLEXSPI2_LUTCR = 0x01; }

// Bit-level fallbacks in case imxrt.h lacks a macro on this core version.
#ifndef FLEXSPI_INTR_IPCMDDONE
#define FLEXSPI_INTR_IPCMDDONE  (1u << 0)
#endif
#ifndef FLEXSPI_INTR_IPCMDGE
#define FLEXSPI_INTR_IPCMDGE    (1u << 4)
#endif
#ifndef FLEXSPI_INTR_IPCMDERR
#define FLEXSPI_INTR_IPCMDERR   (1u << 3)
#endif
#ifndef FLEXSPI_IPCMD_TRG
#define FLEXSPI_IPCMD_TRG       (1u << 0)
#endif

}  // namespace

// ---- public API -----------------------------------------------------------

bool MR25H40::begin() {
    resetController();
    configurePins();
    configureController();
    loadLUT();

    // Liveness check: status register top bit is reserved-zero on MR25H40;
    // a floating bus reads back 0xFF. Anything else means the chip ACKed.
    uint8_t s = readStatus();
    return (s != 0xFF);
}

void MR25H40::read(uint32_t addr, void* dst, size_t len) {
    uint8_t* d = (uint8_t*)dst;
    while (len) {
        uint8_t chunk = (len > IP_MAX_BYTES) ? IP_MAX_BYTES : (uint8_t)len;
        ipReadSmall(SEQ_READ, addr, d, chunk);
        d += chunk; addr += chunk; len -= chunk;
    }
}

void MR25H40::write(uint32_t addr, const void* src, size_t len) {
    const uint8_t* s = (const uint8_t*)src;
    while (len) {
        uint8_t chunk = (len > IP_MAX_BYTES) ? IP_MAX_BYTES : (uint8_t)len;
        writeEnable();
        ipWriteSmall(SEQ_WRITE, addr, s, chunk);
        s += chunk; addr += chunk; len -= chunk;
    }
}

uint8_t MR25H40::readStatus() {
    uint8_t v = 0xFF;
    ipReadSmall(SEQ_RDSR, 0, &v, 1);
    return v;
}

void MR25H40::writeStatus(uint8_t v) {
    writeEnable();
    ipWriteSmall(SEQ_WRSR, 0, &v, 1);
}

uint32_t MR25H40::readDeviceId() {
    uint8_t id[3] = {0, 0, 0};
    ipReadSmall(SEQ_RDID, 0, id, 3);
    return (uint32_t(id[0]) << 16) | (uint32_t(id[1]) << 8) | id[2];
}

void MR25H40::sleep() { ipNoData(SEQ_SLEEP); }
void MR25H40::wake () {
    ipNoData(SEQ_WAKE);
    delayMicroseconds(500);   // tRDP ≤ 400 µs per datasheet
}

bool MR25H40::selfTest(uint32_t test_addr) {
    uint8_t orig[64], pattern[64], rd[64];
    read(test_addr, orig, sizeof(orig));
    for (size_t i = 0; i < sizeof(pattern); i++) pattern[i] = (uint8_t)(i * 7 + 0x42);
    write(test_addr, pattern, sizeof(pattern));
    read(test_addr, rd, sizeof(rd));
    bool ok = memcmp(rd, pattern, sizeof(rd)) == 0;
    write(test_addr, orig, sizeof(orig));     // restore
    return ok;
}

// ---- private --------------------------------------------------------------

void MR25H40::writeEnable() {
    ipNoData(SEQ_WREN);
}

void MR25H40::resetController() {
    // Software reset, then disable while we touch config registers.
    FLEXSPI2_MCR0 |= FLEXSPI_MCR0_SWRESET;
    while (FLEXSPI2_MCR0 & FLEXSPI_MCR0_SWRESET) { /* self-clearing */ }
    FLEXSPI2_MCR0 |= FLEXSPI_MCR0_MDIS;
}

void MR25H40::configurePins() {
    const uint32_t mux = 4;                                // ALT4 = FlexSPI2_A
    const uint32_t pad = IOMUXC_PAD_DSE(7) | IOMUXC_PAD_SPEED(2);
    // CS held high when idle — keeper + pull-up so a glitch doesn't strobe.
    const uint32_t padCS = pad | IOMUXC_PAD_PKE | IOMUXC_PAD_PUE | IOMUXC_PAD_PUS(3);

    IOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_06 = mux;   // SCLK
    IOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_07 = mux;   // DATA0  (MOSI)
    IOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_08 = mux;   // DATA1  (MISO)
    IOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_09 = mux;   // DATA2  (WP,   unused on MRAM)
    IOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_10 = mux;   // DATA3  (HOLD, unused on MRAM)
    IOMUXC_SW_MUX_CTL_PAD_GPIO_SD_B1_11 = mux;   // SS0_B  (CS)

    IOMUXC_SW_PAD_CTL_PAD_GPIO_SD_B1_06 = pad;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_SD_B1_07 = pad;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_SD_B1_08 = pad;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_SD_B1_09 = pad;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_SD_B1_10 = pad;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_SD_B1_11 = padCS;
}

void MR25H40::configureController() {
    // Device A1 size in KB. Required so the AHB-mapped window has sane bounds
    // even though we only use IP commands.
    FLEXSPI2_FLSHA1CR0 = SIZE_BYTES / 1024;
    FLEXSPI2_FLSHA2CR0 = 0;
    FLEXSPI2_FLSHB1CR0 = 0;
    FLEXSPI2_FLSHB2CR0 = 0;

    FLEXSPI2_MCR0 = FLEXSPI_MCR0_RXCLKSRC(1)
                  | FLEXSPI_MCR0_MDIS
                  | FLEXSPI_MCR0_IPGRANTWAIT(0xFF)
                  | FLEXSPI_MCR0_AHBGRANTWAIT(0xFF);

    // CS de-assert timing — generous to keep MRAM happy at any clock.
    FLEXSPI2_FLSHA1CR1 = FLEXSPI_FLSHCR1_CSINTERVAL(2)
                       | FLEXSPI_FLSHCR1_TCSH(3)
                       | FLEXSPI_FLSHCR1_TCSS(3);
    FLEXSPI2_FLSHA1CR2 = 0;

    FLEXSPI2_MCR2 = FLEXSPI_MCR2_RESUMEWAIT(0x20);

    FLEXSPI2_IPRXFCR = FLEXSPI_IPRXFCR_CLRIPRXF;
    FLEXSPI2_IPTXFCR = FLEXSPI_IPTXFCR_CLRIPTXF;

    FLEXSPI2_MCR0 &= ~FLEXSPI_MCR0_MDIS;     // enable
}

void MR25H40::loadLUT() {
    lutUnlock();

    // SEQ_READ  : CMD 0x03, 24-bit addr, READ_SDR (size driven by IPCR1.IDATSZ)
    FLEXSPI2_LUT0 = lutPair(lutInstr(LUT_CMD_SDR,   PAD_1, OP_READ),
                            lutInstr(LUT_RADDR_SDR, PAD_1, 24));
    FLEXSPI2_LUT1 = lutPair(lutInstr(LUT_READ_SDR,  PAD_1, 0x04),
                            lutInstr(LUT_STOP,      PAD_1, 0));
    FLEXSPI2_LUT2 = 0;
    FLEXSPI2_LUT3 = 0;

    // SEQ_WRITE : CMD 0x02, 24-bit addr, WRITE_SDR
    FLEXSPI2_LUT4 = lutPair(lutInstr(LUT_CMD_SDR,   PAD_1, OP_WRITE),
                            lutInstr(LUT_RADDR_SDR, PAD_1, 24));
    FLEXSPI2_LUT5 = lutPair(lutInstr(LUT_WRITE_SDR, PAD_1, 0x04),
                            lutInstr(LUT_STOP,      PAD_1, 0));
    FLEXSPI2_LUT6 = 0;
    FLEXSPI2_LUT7 = 0;

    // SEQ_RDSR
    FLEXSPI2_LUT8  = lutPair(lutInstr(LUT_CMD_SDR,  PAD_1, OP_RDSR),
                             lutInstr(LUT_READ_SDR, PAD_1, 1));
    FLEXSPI2_LUT9  = lutPair(lutInstr(LUT_STOP,     PAD_1, 0), 0);
    FLEXSPI2_LUT10 = 0;
    FLEXSPI2_LUT11 = 0;

    // SEQ_WREN
    FLEXSPI2_LUT12 = lutPair(lutInstr(LUT_CMD_SDR,  PAD_1, OP_WREN),
                             lutInstr(LUT_STOP,     PAD_1, 0));
    FLEXSPI2_LUT13 = 0;
    FLEXSPI2_LUT14 = 0;
    FLEXSPI2_LUT15 = 0;

    // SEQ_SLEEP
    FLEXSPI2_LUT16 = lutPair(lutInstr(LUT_CMD_SDR,  PAD_1, OP_SLEEP),
                             lutInstr(LUT_STOP,     PAD_1, 0));
    FLEXSPI2_LUT17 = 0;
    FLEXSPI2_LUT18 = 0;
    FLEXSPI2_LUT19 = 0;

    // SEQ_WAKE
    FLEXSPI2_LUT20 = lutPair(lutInstr(LUT_CMD_SDR,  PAD_1, OP_WAKE),
                             lutInstr(LUT_STOP,     PAD_1, 0));
    FLEXSPI2_LUT21 = 0;
    FLEXSPI2_LUT22 = 0;
    FLEXSPI2_LUT23 = 0;

    // SEQ_RDID
    FLEXSPI2_LUT24 = lutPair(lutInstr(LUT_CMD_SDR,  PAD_1, OP_RDID),
                             lutInstr(LUT_READ_SDR, PAD_1, 3));
    FLEXSPI2_LUT25 = lutPair(lutInstr(LUT_STOP,     PAD_1, 0), 0);
    FLEXSPI2_LUT26 = 0;
    FLEXSPI2_LUT27 = 0;

    // SEQ_WRSR
    FLEXSPI2_LUT28 = lutPair(lutInstr(LUT_CMD_SDR,   PAD_1, OP_WRSR),
                             lutInstr(LUT_WRITE_SDR, PAD_1, 1));
    FLEXSPI2_LUT29 = lutPair(lutInstr(LUT_STOP,      PAD_1, 0), 0);
    FLEXSPI2_LUT30 = 0;
    FLEXSPI2_LUT31 = 0;

    lutLock();
}

// FIFO helpers: treat consecutive RFDR/TFDR registers as a uint32 array.
static inline volatile uint32_t* rxFifo() {
    return reinterpret_cast<volatile uint32_t*>(&FLEXSPI2_RFDR0);
}
static inline volatile uint32_t* txFifo() {
    return reinterpret_cast<volatile uint32_t*>(&FLEXSPI2_TFDR0);
}

void MR25H40::ipNoData(uint8_t seq) {
    FLEXSPI2_INTR = FLEXSPI_INTR_IPCMDDONE | FLEXSPI_INTR_IPCMDERR | FLEXSPI_INTR_IPCMDGE;
    FLEXSPI2_IPCR0 = 0;
    FLEXSPI2_IPCR1 = FLEXSPI_IPCR1_ISEQID(seq);    // IDATSZ = 0
    FLEXSPI2_IPCMD = FLEXSPI_IPCMD_TRG;
    while (!(FLEXSPI2_INTR & FLEXSPI_INTR_IPCMDDONE)) { /* spin */ }
    FLEXSPI2_INTR = FLEXSPI_INTR_IPCMDDONE;
}

void MR25H40::ipReadSmall(uint8_t seq, uint32_t addr, uint8_t* dst, uint8_t len) {
    FLEXSPI2_IPRXFCR = FLEXSPI_IPRXFCR_CLRIPRXF;
    FLEXSPI2_INTR    = FLEXSPI_INTR_IPCMDDONE | FLEXSPI_INTR_IPCMDERR | FLEXSPI_INTR_IPCMDGE;

    FLEXSPI2_IPCR0 = addr;
    FLEXSPI2_IPCR1 = FLEXSPI_IPCR1_ISEQID(seq) | len;
    FLEXSPI2_IPCMD = FLEXSPI_IPCMD_TRG;

    while (!(FLEXSPI2_INTR & FLEXSPI_INTR_IPCMDDONE)) { /* spin */ }
    FLEXSPI2_INTR = FLEXSPI_INTR_IPCMDDONE;

    volatile uint32_t* rf = rxFifo();
    uint8_t got = 0;
    uint8_t widx = 0;
    while (got < len) {
        uint32_t w = rf[widx++];
        for (int b = 0; b < 4 && got < len; b++) {
            dst[got++] = (w >> (b * 8)) & 0xFF;
        }
    }
}

void MR25H40::ipWriteSmall(uint8_t seq, uint32_t addr, const uint8_t* src, uint8_t len) {
    FLEXSPI2_IPTXFCR = FLEXSPI_IPTXFCR_CLRIPTXF;
    FLEXSPI2_INTR    = FLEXSPI_INTR_IPCMDDONE | FLEXSPI_INTR_IPCMDERR | FLEXSPI_INTR_IPCMDGE;

    volatile uint32_t* tf = txFifo();
    uint8_t widx = 0;
    uint8_t sent = 0;
    while (sent < len) {
        uint32_t w = 0;
        for (int b = 0; b < 4; b++) {
            if (sent + b < len) w |= uint32_t(src[sent + b]) << (b * 8);
        }
        tf[widx++] = w;
        sent += (len - sent >= 4) ? 4 : (len - sent);
    }

    FLEXSPI2_IPCR0 = addr;
    FLEXSPI2_IPCR1 = FLEXSPI_IPCR1_ISEQID(seq) | len;
    FLEXSPI2_IPCMD = FLEXSPI_IPCMD_TRG;

    while (!(FLEXSPI2_INTR & FLEXSPI_INTR_IPCMDDONE)) { /* spin */ }
    FLEXSPI2_INTR = FLEXSPI_INTR_IPCMDDONE;
}
