#pragma once
//
// Driver for Everspin MR25H40 (4 Mb / 512 KB single-bit SPI MRAM)
// installed in the Teensy 4.1 back-side FlexSPI2 memory footprint.
//
// Targets footprint #1 only (CS = FLEXSPI2_A_SS0_B on GPIO_SD_B1_11).
// Single-bit SPI, ~26 MHz SCLK, IP-command (polling) mode.
//
// UNTESTED ON HARDWARE.  Treat as a starting scaffold — see notes in .cpp.
//

#include <Arduino.h>
#include <imxrt.h>
#include <stdint.h>
#include <stddef.h>

class MR25H40 {
public:
    static constexpr uint32_t SIZE_BYTES = 512u * 1024u;   // 4 Mb
    static constexpr uint16_t IP_MAX_BYTES = 128;          // matches FIFO depth

    bool     begin();
    bool     selfTest(uint32_t test_addr = SIZE_BYTES - 256);

    void     read (uint32_t addr,       void* dst, size_t len);
    void     write(uint32_t addr, const void* src, size_t len);

    uint8_t  readStatus();
    void     writeStatus(uint8_t v);
    uint32_t readDeviceId();   // RDID 0x9F: 3 bytes packed big-endian

    void     sleep();
    void     wake();

private:
    void     resetController();
    void     configurePins();
    void     configureController();
    void     loadLUT();

    void     ipReadSmall (uint8_t seq, uint32_t addr,       uint8_t* dst, uint8_t len);
    void     ipWriteSmall(uint8_t seq, uint32_t addr, const uint8_t* src, uint8_t len);
    void     ipNoData    (uint8_t seq);
    void     writeEnable();
};
