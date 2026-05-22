#include <MR25H40_FlexSPI2.h>

MR25H40 mram;

static void hexdump(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        Serial.printf("%02X ", p[i]);
        if ((i & 0x0F) == 0x0F) Serial.println();
    }
    if (n & 0x0F) Serial.println();
}

void setup() {
    Serial.begin(115200);
    while (!Serial && millis() < 4000) {}

    Serial.println("MR25H40 on Teensy 4.1 FlexSPI2 — bring-up");

    if (!mram.begin()) {
        Serial.println("begin() failed (status read = 0xFF, chip not responding)");
        while (1) { delay(1000); }
    }

    Serial.printf("status   = 0x%02X\n", mram.readStatus());
    Serial.printf("RDID     = 0x%06lX (may be 0x000000 — not all dies implement it)\n",
                  (unsigned long)mram.readDeviceId());

    uint8_t pattern[32];
    for (int i = 0; i < 32; i++) pattern[i] = (uint8_t)(i ^ 0xA5);

    mram.write(0x1000, pattern, sizeof(pattern));

    uint8_t back[32] = {0};
    mram.read(0x1000, back, sizeof(back));

    Serial.println("read back:");
    hexdump(back, sizeof(back));

    Serial.printf("self-test: %s\n", mram.selfTest() ? "PASS" : "FAIL");
}

void loop() {}
