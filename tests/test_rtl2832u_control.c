/** @file test_rtl2832u_control.c @brief Verify the native RTL2832U control wire contract. */
#include "common/frontend/rtl2832u_control.h"
#include <stdio.h>

typedef struct {
    unsigned calls;  /**< Requests made by the operation. */
    unsigned failAt; /**< One-based request that returns a short response, or zero. */
    int repeater;    /**< Exercise the demodulator rather than the USB FIFO. */
    int mismatch;    /**< Unexpected request fields. */
} TNgRtlControlFixture;

/** @brief Check each request and optionally simulate an incomplete USB exchange. */
static int Transfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                    unsigned char *data, uint16_t length)
{
    TNgRtlControlFixture *fixture = context;
    unsigned call = ++fixture->calls;
    if (fixture->repeater) {
        fixture->mismatch |= value != 0x0120 || length != 1 ||
                             (call == 1 ? direction != 0x40 || index != 0x11 || data[0] != 0x18
                                        : direction != 0xc0 || index != 0x0a);
    } else {
        fixture->mismatch |= direction != 0x40 || value != 0x2148 || index != 0x110 ||
                             length != 2 || data[0] != (call == 1 ? 0x10 : 0) ||
                             data[1] != (call == 1 ? 0x02 : 0);
    }
    return call == fixture->failAt ? length - 1 : length;
}

/** @brief Check the four rate writes and their commit reads. */
static int RateTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                        unsigned char *data, uint16_t length)
{
    static const uint16_t addresses[] = {0x9f20, 0xa120, 0x0120, 0x0120};
    static const unsigned char expected[] = {3, 0, 0x14, 0x10};
    TNgRtlControlFixture *fixture = context;
    unsigned call = fixture->calls++;
    if (call >= 8) {
        fixture->mismatch = 1;
        return -1;
    }
    unsigned step = call / 2;
    if (call % 2 == 0) {
        fixture->mismatch |= direction != 0x40 || value != addresses[step] || index != 0x11 ||
                             length != (step < 2 ? 2 : 1) || data[0] != expected[step] ||
                             (length == 2 && data[1] != 0);
    } else {
        fixture->mismatch |= direction != 0xc0 || value != 0x0120 || index != 0x0a || length != 1;
    }
    return call + 1 == fixture->failAt ? length - 1 : length;
}

typedef struct {
    uint16_t address; /**< Vendor request value. */
    uint16_t index;   /**< Vendor request index. */
    uint8_t bytes;    /**< Expected data-stage length. */
    uint8_t first;    /**< Expected first output byte. */
    uint8_t second;   /**< Expected second output byte. */
} TNgRtlRequest;

/** @brief Check cold power-on order, including both demodulator commit reads. */
static int PowerTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                         unsigned char *data, uint16_t length)
{
    static const TNgRtlRequest requests[] = {
        {0x2000, 0x110, 1, 0x09, 0}, {0x2158, 0x110, 2, 0x00, 0x02}, {0x2148, 0x110, 2, 0x10, 0x02},
        {0x300b, 0x210, 1, 0x22, 0}, {0x3000, 0x210, 1, 0xe8, 0},    {0x0120, 0x11, 1, 0x14, 0},
        {0x0120, 0x0a, 1, 0, 0},     {0x0120, 0x11, 1, 0x10, 0},     {0x0120, 0x0a, 1, 0, 0}};
    TNgRtlControlFixture *fixture = context;
    unsigned call = fixture->calls++;
    if (call >= sizeof(requests) / sizeof(requests[0])) {
        fixture->mismatch = 1;
        return -1;
    }
    const TNgRtlRequest *request = &requests[call];
    uint8_t expectedDirection = request->index == 0x0a ? 0xc0 : 0x40;
    fixture->mismatch |= direction != expectedDirection || value != request->address ||
                         index != request->index || length != request->bytes ||
                         (direction == 0x40 && data[0] != request->first) ||
                         (length == 2 && data[1] != request->second);
    return call + 1 == fixture->failAt ? -1 : length;
}

/** @brief Simulate an R82xx ID and optionally fail the I2C read or gate close. */
static int TunerTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                         unsigned char *data, uint16_t length)
{
    TNgRtlControlFixture *fixture = context;
    unsigned call = ++fixture->calls;
    const uint16_t indices[] = {0x11, 0x0a, 0x610, 0x600, 0x11, 0x0a};
    if (call > 6) {
        fixture->mismatch = 1;
        return -1;
    }
    fixture->mismatch |= length != 1 || index != indices[call - 1] ||
                         value != (call == 3 || call == 4 ? 0x34 : 0x0120) ||
                         direction != (call % 2 ? 0x40 : 0xc0);
    if (call % 2) {
        fixture->mismatch |= data[0] != (call == 1 ? 0x18 : call == 5 ? 0x10 : 0);
    } else {
        data[0] = 0x69;
    }
    return call == fixture->failAt ? -1 : length;
}

/** @brief Check the low-IF and clock-correction wire values for the reference clock. */
static int IfTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                      unsigned char *data, uint16_t length)
{
    static const TNgRtlRequest writes[] = {{0xb120, 0x11, 1, 0x1a, 0}, {0x0820, 0x10, 1, 0x4d, 0},
                                           {0x1920, 0x11, 1, 0x38, 0}, {0x1a20, 0x11, 1, 0x11, 0},
                                           {0x1b20, 0x11, 1, 0x12, 0}, {0x1520, 0x11, 1, 1, 0},
                                           {0x3f20, 0x11, 1, 0x5d, 0}, {0x3e20, 0x11, 1, 0x3e, 0}};
    TNgRtlControlFixture *fixture = context;
    unsigned call = fixture->calls++;
    if (call >= 16) {
        fixture->mismatch = 1;
        return -1;
    }
    const TNgRtlRequest *write = &writes[call / 2];
    fixture->mismatch |=
        length != 1 || (call % 2 ? direction != 0xc0 || value != 0x0120 || index != 0x0a
                                 : direction != 0x40 || value != write->address ||
                                       index != write->index || data[0] != write->first);
    return length;
}

/** @brief Validate FIR endpoints, phase order and all write/commit pairs. */
static int BasebandTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                            unsigned char *data, uint16_t length)
{
    TNgRtlControlFixture *fixture = context;
    unsigned call = fixture->calls++;
    unsigned step = call / 2;
    fixture->mismatch |= length != 1 || step >= 36;
    if (call % 2) {
        fixture->mismatch |= direction != 0xc0 || value != 0x0120 || index != 0x0a;
    } else {
        fixture->mismatch |= direction != 0x40;
        if (step < 27) {
            fixture->mismatch |= value != (uint16_t)(((0x15 + step) << 8) | 0x20) || index != 0x11;
        }
        if (step == 7 || step == 26) {
            fixture->mismatch |= data[0] != (step == 7 ? 0xca : 0xa5);
        }
        if (step == 27) {
            fixture->mismatch |= value != 0x1920 || index != 0x10 || data[0] != 0x05;
        }
    }
    return call + 1 == fixture->failAt ? -1 : length;
}

/** @brief Check the four tuner writes and verify gate close after a short message. */
static int TunerWriteTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                              unsigned char *data, uint16_t length)
{
    TNgRtlControlFixture *fixture = context;
    unsigned call = ++fixture->calls;
    unsigned closeCall = fixture->failAt ? fixture->failAt + 1 : 7;
    if (call >= 3 && call < closeCall) {
        static const uint8_t starts[] = {0x83, 0xf5, 0x00, 0x60};
        unsigned block = call - 3;
        fixture->mismatch |= direction != 0x40 || value != 0x34 || index != 0x610 ||
                             length != (block == 3 ? 7 : 8) || data[0] != 5 + block * 7 ||
                             data[1] != starts[block];
    } else {
        int commit = call == 2 || call == closeCall + 1;
        fixture->mismatch |= direction != (commit ? 0xc0 : 0x40) || value != 0x0120 ||
                             index != (commit ? 0x0a : 0x11) || length != 1 ||
                             (!commit && data[0] != (call == 1 ? 0x18 : 0x10));
    }
    return call == fixture->failAt ? length - 1 : length;
}

/** @brief Exercise raw R820T status order and propagate short reads. */
static int PllStatusTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                             unsigned char *data, uint16_t length)
{
    TNgRtlControlFixture *fixture = context;
    if (fixture->calls == 3 && length == 5 && value == 0x34 && index == 0x600 &&
        direction == 0xc0) {
        ++fixture->calls;
        data[0] = 0;
        data[1] = 0;
        data[2] = 0x02;
        data[3] = 0;
        data[4] = 0x04;
        return fixture->failAt == 4 ? 4 : 5;
    }
    return TunerTransfer(context, direction, value, index, data, length);
}

typedef struct {
    unsigned reads;  /**< Number of five-byte status requests. */
    unsigned writes; /**< Number of tuner register writes. */
    unsigned lockAt; /**< First status read reporting lock, or zero. */
    int mismatch;    /**< Unexpected programmed GPS L1 PLL payload. */
} TNgR820TuneFixture;

/** @brief Verify the programmed values and simulate two lock-check outcomes. */
static int TuneTransfer(void *context, uint8_t direction, uint16_t value, uint16_t index,
                        unsigned char *data, uint16_t length)
{
    TNgR820TuneFixture *fixture = context;
    if (value == 0x34 && direction == 0xc0 && index == 0x600 && length == 5) {
        ++fixture->reads;
        data[2] = fixture->lockAt && fixture->reads >= fixture->lockAt ? 2 : 0;
        data[4] = 4;
    } else if (value == 0x34 && direction == 0x40 && index == 0x610 && length > 1) {
        ++fixture->writes;
        if (data[0] == 0x10) {
            fixture->mismatch |= length != 8 || data[1] != 0x0c || data[3] != 0x80 ||
                                 data[5] != 0x4a || data[6] != 0x77 || data[7] != 0xd3;
        }
    }
    return length;
}

/** @brief Verify the transaction order, error propagation and sample rate encoding. */
int main(void)
{
    uint32_t word;
    double rate;
    for (int repeater = 0; repeater <= 1; ++repeater) {
        for (unsigned failAt = 0; failAt <= 2; ++failAt) {
            TNgRtlControlFixture fixture = {0, failAt, repeater, 0};
            TNgRtl2832u device = {Transfer, &fixture};
            int result =
                repeater ? NgRtl2832uSetRepeater(&device, 1) : NgRtl2832uResetFifo(&device);
            if (fixture.mismatch || fixture.calls != (failAt == 1 ? 1u : 2u) ||
                result != (failAt == 0 ? 0 : -1)) {
                fprintf(stderr, "Unexpected RTL2832U transaction (repeater=%d, failAt=%u)\n",
                        repeater, failAt);
                return 1;
            }
        }
    }
    if (NgRtl2832uRate(28800000, 2400000, &word, &rate) || word != 0x03000000 || rate != 2400000 ||
        NgRtl2832uRate(28800000, 250000, &word, &rate) || word != 0x0ccccccc || rate < 250000 ||
        rate > 250001 || NgRtl2832uRate(28800000, 500000, &word, &rate) != -1) {
        fputs("Unexpected RTL2832U rate encoding\n", stderr);
        return 1;
    }
    for (unsigned failAt = 0; failAt <= 8; ++failAt) {
        TNgRtlControlFixture fixture = {0, failAt, 0, 0};
        TNgRtl2832u device = {RateTransfer, &fixture};
        rate = 0;
        int result = NgRtl2832uSetRate(&device, 28800000, 2400000, &rate);
        if (fixture.mismatch || fixture.calls != (failAt ? failAt : 8) ||
            result != (failAt ? -1 : 0) || rate != (failAt ? 0 : 2400000)) {
            return 1;
        }
    }
    for (unsigned failAt = 0; failAt <= 9; ++failAt) {
        TNgRtlControlFixture fixture = {0, failAt, 0, 0};
        TNgRtl2832u device = {PowerTransfer, &fixture};
        if (NgRtl2832uPowerOn(&device) != (failAt ? -1 : 0) || fixture.mismatch ||
            fixture.calls != (failAt ? failAt : 9)) {
            fputs("Unexpected RTL2832U cold power-on sequence\n", stderr);
            return 1;
        }
    }
    const unsigned tunerFailures[] = {0, 4, 6};
    for (unsigned index = 0; index < sizeof(tunerFailures) / sizeof(tunerFailures[0]); ++index) {
        unsigned failAt = tunerFailures[index];
        TNgRtlControlFixture fixture = {0, failAt, 0, 0};
        TNgRtl2832u device = {TunerTransfer, &fixture};
        uint8_t identity = 0;
        if (NgRtl2832uReadTunerId(&device, 0x34, 0, &identity) != (failAt ? -1 : 0) ||
            fixture.mismatch || fixture.calls != 6 || identity != (failAt ? 0 : 0x69)) {
            fputs("Unexpected RTL2832U tuner ID sequence\n", stderr);
            return 1;
        }
    }
    TNgRtlControlFixture configFixture = {0};
    TNgRtl2832u device = {IfTransfer, &configFixture};
    if (NgRtl2832uSetLowIf(&device, 28800000, 3570000) != 0 ||
        NgRtl2832uSetClockCorrection(&device, 25) != 0 ||
        NgRtl2832uSetClockCorrection(&device, 1000) != -1 ||
        NgRtl2832uSetLowIf(&device, 28800000, 14400000) != -1 || configFixture.calls != 16 ||
        configFixture.mismatch) {
        fputs("Unexpected RTL2832U IF or clock correction sequence\n", stderr);
        return 1;
    }
    for (unsigned failAt = 0; failAt <= 72; ++failAt) {
        TNgRtlControlFixture fixture = {0, failAt, 0, 0};
        TNgRtl2832u baseband = {BasebandTransfer, &fixture};
        if (NgRtl2832uInitBaseband(&baseband) != (failAt ? -1 : 0) || fixture.mismatch ||
            fixture.calls != (failAt ? failAt : 72)) {
            return 1;
        }
    }
    const unsigned writeFailures[] = {0, 3, 4, 5, 6};
    for (size_t index = 0; index < sizeof(writeFailures) / sizeof(writeFailures[0]); ++index) {
        unsigned failAt = writeFailures[index];
        TNgRtlControlFixture fixture = {0, failAt, 0, 0};
        TNgRtl2832u tuner = {TunerWriteTransfer, &fixture};
        uint8_t shadow[27];
        if (NgRtl2832uInitR820Registers(&tuner, shadow) != (failAt ? -1 : 0) || fixture.mismatch ||
            fixture.calls != (failAt ? failAt + 2 : 8)) {
            fputs("Unexpected R820T register block sequence\n", stderr);
            return 1;
        }
    }
    TNgR820Pll pll = {0};
    if (NgRtl2832uR820Pll(1575420000, 3570000, 28800000, 2, &pll) != 0 || pll.dividerBits != 0 ||
        pll.integerBits != 0x4a || pll.fraction != 0xd377 ||
        NgRtl2832uR820Pll(1575420000, 3570000, 0, 2, &pll) != -1 ||
        NgRtl2832uR820Pll(2000000000, 3570000, 28800000, 2, &pll) != -1 || pll.fraction != 0xd377) {
        return 1;
    }
    for (unsigned failAt = 0; failAt <= 4; failAt += 4) {
        TNgRtlControlFixture fixture = {0, failAt, 0, 0};
        TNgRtl2832u tuner = {PllStatusTransfer, &fixture};
        int locked = -1;
        unsigned vcoFine = 0;
        if (NgRtl2832uReadR820Pll(&tuner, &locked, &vcoFine) != (failAt ? -1 : 0) ||
            fixture.mismatch || fixture.calls != 6 || locked != (failAt ? -1 : 1) ||
            vcoFine != (failAt ? 0u : 2u)) {
            return 1;
        }
    }
    for (unsigned lockAt = 0; lockAt <= 3; lockAt += 3) {
        TNgR820TuneFixture fixture = {0, 0, lockAt, 0};
        TNgRtl2832u tuner = {TuneTransfer, &fixture};
        uint8_t shadow[11] = {0x6c, 0x83, 0x80, 0, 0x0f, 0, 0xc0, 0x30, 0x48, 0xcc, 0x60};
        if (NgRtl2832uTuneR820Pll(&tuner, 1575420000, 3570000, 28800000, shadow) !=
                (lockAt ? 0 : -1) ||
            fixture.mismatch || fixture.reads != 3 || fixture.writes != (lockAt ? 4u : 3u) ||
            shadow[2] != (lockAt ? 0x60 : 0x80) || shadow[10] != (lockAt ? 0x68 : 0x60)) {
            return 1;
        }
    }
    return 0;
}
