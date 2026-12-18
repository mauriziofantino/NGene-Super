/** @file rtl2832u_control.c @brief RTL2832U control transactions for native RX.
 * @details Wire fields verified against the pinned osmocom rtl-sdr v2.0.2 transport.
 */
#include "common/frontend/rtl2832u_control.h"
#include <stddef.h>
#include <string.h>

enum {
    NG_RTL2832U_VENDOR_OUT = 0x40,
    NG_RTL2832U_VENDOR_IN = 0xc0,
    NG_RTL2832U_USB_WRITE = 0x110,
    NG_RTL2832U_SYSTEM_WRITE = 0x210,
    NG_RTL2832U_I2C_READ = 0x600,
    NG_RTL2832U_I2C_WRITE = 0x610,
    NG_RTL2832U_USB_CONTROL = 0x2000,
    NG_RTL2832U_ENDPOINT_PACKET = 0x2158,
    NG_RTL2832U_DEMOD_POWER = 0x3000,
    NG_RTL2832U_DEMOD_POWER_AUX = 0x300b,
    NG_RTL2832U_FIFO = 0x2148,
    NG_RTL2832U_FIFO_RESET = 0x1002,
    NG_RTL2832U_DEMOD_WRITE = 0x10,
    NG_RTL2832U_DEMOD_FLUSH_VALUE = 0x0120,
    NG_RTL2832U_DEMOD_FLUSH_INDEX = 0x0a
};

/** @brief Write a big-endian USB block word and require both bytes. */
static int WriteUsbWord(const TNgRtl2832u *device, uint16_t address, uint16_t word)
{
    unsigned char payload[2] = {(unsigned char)(word >> 8), (unsigned char)word};
    return device->transfer(device->context, NG_RTL2832U_VENDOR_OUT, address, NG_RTL2832U_USB_WRITE,
                            payload, sizeof(payload)) == sizeof(payload)
               ? 0
               : -1;
}

/** @brief Assert the FIFO reset, then resume endpoint operation. */
int NgRtl2832uResetFifo(const TNgRtl2832u *device)
{
    if (WriteUsbWord(device, NG_RTL2832U_FIFO, NG_RTL2832U_FIFO_RESET) != 0) {
        return -1;
    }
    return WriteUsbWord(device, NG_RTL2832U_FIFO, 0);
}

/** @brief Write one demodulator register followed by the required commit read. */
static int WriteDemod(const TNgRtl2832u *device, uint8_t page, uint8_t address, uint16_t word,
                      uint16_t length)
{
    unsigned char payload[2] = {(unsigned char)(length == 1 ? word : word >> 8),
                                (unsigned char)word};
    uint16_t value = (uint16_t)((address << 8) | 0x20);
    if (device->transfer(device->context, NG_RTL2832U_VENDOR_OUT, value,
                         NG_RTL2832U_DEMOD_WRITE | page, payload, length) != length) {
        return -1;
    }
    return device->transfer(device->context, NG_RTL2832U_VENDOR_IN, NG_RTL2832U_DEMOD_FLUSH_VALUE,
                            NG_RTL2832U_DEMOD_FLUSH_INDEX, payload, 1) == 1
               ? 0
               : -1;
}

/** @brief Control the I2C repeater through demodulator page 1. */
int NgRtl2832uSetRepeater(const TNgRtl2832u *device, int enabled)
{
    return WriteDemod(device, 1, 0x01, enabled ? 0x18 : 0x10, 1);
}

/** @brief Write a one-byte register in the USB or system block. */
static int WriteByte(const TNgRtl2832u *device, uint16_t index, uint16_t address,
                     unsigned char data)
{
    return device->transfer(device->context, NG_RTL2832U_VENDOR_OUT, address, index, &data, 1) == 1
               ? 0
               : -1;
}

/** @brief Preserve the other GPIO pins while controlling the bias tee on GPIO 0. */
int NgRtl2832uSetBiasTee(const TNgRtl2832u *device, int enabled)
{
    static const uint16_t registers[] = {0x3001, 0x3004, 0x3003};
    const uint8_t bits[] = {(uint8_t)(enabled != 0), 0, 1};
    /* Set the output latch before enabling its driver. */
    for (size_t index = 0; index < sizeof(registers) / sizeof(registers[0]); ++index) {
        unsigned char previous;
        if (device->transfer(device->context, NG_RTL2832U_VENDOR_IN, registers[index], 0x200,
                             &previous, 1) != 1 ||
            WriteByte(device, NG_RTL2832U_SYSTEM_WRITE, registers[index],
                      (previous & 0xfeu) | bits[index]) != 0) {
            return -1;
        }
    }
    return 0;
}

/** @brief Prepare tuner register access with the endpoint FIFO held in reset. */
int NgRtl2832uPowerOn(const TNgRtl2832u *device)
{
    if (WriteByte(device, NG_RTL2832U_USB_WRITE, NG_RTL2832U_USB_CONTROL, 0x09) != 0 ||
        WriteUsbWord(device, NG_RTL2832U_ENDPOINT_PACKET, 0x0002) != 0 ||
        WriteUsbWord(device, NG_RTL2832U_FIFO, NG_RTL2832U_FIFO_RESET) != 0 ||
        WriteByte(device, NG_RTL2832U_SYSTEM_WRITE, NG_RTL2832U_DEMOD_POWER_AUX, 0x22) != 0 ||
        WriteByte(device, NG_RTL2832U_SYSTEM_WRITE, NG_RTL2832U_DEMOD_POWER, 0xe8) != 0 ||
        WriteDemod(device, 1, 0x01, 0x14, 1) != 0) {
        return -1;
    }
    return WriteDemod(device, 1, 0x01, 0x10, 1);
}

/** @brief Shut down the demodulator after the caller has retired bulk requests. */
int NgRtl2832uPowerOff(const TNgRtl2832u *device)
{
    int fifo = WriteUsbWord(device, NG_RTL2832U_FIFO, NG_RTL2832U_FIFO_RESET);
    int power = WriteByte(device, NG_RTL2832U_SYSTEM_WRITE, NG_RTL2832U_DEMOD_POWER, 0x20);
    return fifo == 0 && power == 0 ? 0 : -1;
}

/** @brief Read raw tuner bytes within one repeater interval. */
int NgRtl2832uReadTuner(const TNgRtl2832u *device, uint8_t address, uint8_t registerAddress,
                        uint8_t *bytes, uint16_t length)
{
    int result = NgRtl2832uSetRepeater(device, 1);
    if (result == 0 && (WriteByte(device, NG_RTL2832U_I2C_WRITE, address, registerAddress) != 0 ||
                        device->transfer(device->context, NG_RTL2832U_VENDOR_IN, address,
                                         NG_RTL2832U_I2C_READ, bytes, length) != length)) {
        result = -1;
    }
    return NgRtl2832uSetRepeater(device, 0) == 0 ? result : -1;
}

/** @brief Publish the tuner ID after a complete transaction and repeater close. */
int NgRtl2832uReadTunerId(const TNgRtl2832u *device, uint8_t address, uint8_t registerAddress,
                          uint8_t *identity)
{
    uint8_t value;
    if (NgRtl2832uReadTuner(device, address, registerAddress, &value, 1) != 0) {
        return -1;
    }
    *identity = value;
    return 0;
}

/** @brief Read the R820T PLL status, accounting for the tuner status bit order. */
int NgRtl2832uReadR820Pll(const TNgRtl2832u *device, int *locked, unsigned *vcoFine)
{
    uint8_t status[5];
    if (NgRtl2832uReadTuner(device, 0x34, 0, status, sizeof(status)) != 0) {
        return -1;
    }
    /* The tuner sends each status byte most significant bit last. */
    *locked = (status[2] & 0x02u) != 0;
    *vcoFine = ((status[4] & 0x08u) >> 3) | ((status[4] & 0x04u) >> 1);
    return 0;
}

/** @brief Calculate the R820T divider and 16-bit fractional word for high-side injection. */
int NgRtl2832uR820Pll(uint32_t centerHz, uint32_t ifHz, uint32_t crystalHz, unsigned vcoFine,
                      TNgR820Pll *pll)
{
    if (!centerHz || !crystalHz || vcoFine > 3) {
        return -1;
    }
    uint64_t lo = (uint64_t)centerHz + ifHz;
    uint64_t loKhz = (lo + 500u) / 1000u;
    unsigned divider = 2;
    int dividerCode = 0;
    while (divider <= 64 && loKhz * divider < UINT64_C(1770000)) {
        divider *= 2;
        ++dividerCode;
    }
    if (divider > 64 || loKhz * divider >= UINT64_C(3540000)) {
        return -1;
    }
    dividerCode += (vcoFine < 2) - (vcoFine > 2);
    if (dividerCode < 0 || dividerCode > 7) {
        return -1;
    }
    uint64_t scaled = (lo * divider * UINT64_C(65536) + crystalHz) / (UINT64_C(2) * crystalHz);
    uint64_t integer = scaled / UINT64_C(65536);
    if (integer < 13 || integer > 63) {
        return -1;
    }
    unsigned offset = (unsigned)integer - 13u;
    pll->dividerBits = (uint8_t)((unsigned)dividerCode << 5);
    pll->integerBits = (uint8_t)((offset / 4u) | ((offset % 4u) << 6));
    pll->fraction = (uint16_t)scaled;
    return 0;
}

/** @brief Write contiguous tuner registers with one repeater interval and eight-byte messages. */
int NgRtl2832uWriteTuner(const TNgRtl2832u *device, uint8_t address, uint8_t firstRegister,
                         const uint8_t *registers, size_t count)
{
    if (!registers || count == 0 || count > 256u - firstRegister || (address & 1u)) {
        return -1;
    }
    int result = NgRtl2832uSetRepeater(device, 1);
    size_t written = 0;
    while (result == 0 && written < count) {
        unsigned char payload[8];
        size_t chunk = count - written;
        if (chunk > sizeof(payload) - 1) {
            chunk = sizeof(payload) - 1;
        }
        payload[0] = (uint8_t)(firstRegister + written);
        memcpy(payload + 1, registers + written, chunk);
        uint16_t length = (uint16_t)(chunk + 1);
        if (device->transfer(device->context, NG_RTL2832U_VENDOR_OUT, address,
                             NG_RTL2832U_I2C_WRITE, payload, length) != length) {
            result = -1;
        }
        written += chunk;
    }
    return NgRtl2832uSetRepeater(device, 0) == 0 ? result : -1;
}

/** @brief Load the reference R820T starting register image before calibration and tuning. */
int NgRtl2832uInitR820Registers(const TNgRtl2832u *device, uint8_t shadow[27])
{
    static const uint8_t registers[] = {0x83, 0x32, 0x75, 0xc0, 0x40, 0xd6, 0x6c, 0xf5, 0x63,
                                        0x75, 0x68, 0x6c, 0x83, 0x80, 0x00, 0x0f, 0x00, 0xc0,
                                        0x30, 0x48, 0xcc, 0x60, 0x00, 0x54, 0xae, 0x4a, 0xc0};
    if (NgRtl2832uWriteTuner(device, 0x34, 0x05, registers, sizeof(registers)) != 0) {
        return -1;
    }
    memcpy(shadow, registers, sizeof(registers));
    return 0;
}

/** @brief Program the synthesizer while preserving unrelated shadow register bits. */
int NgRtl2832uTuneR820Pll(const TNgRtl2832u *device, uint32_t centerHz, uint32_t ifHz,
                          uint32_t crystalHz, uint8_t shadow[11])
{
    int locked;
    unsigned vcoFine;
    TNgR820Pll pll;
    if (NgRtl2832uReadR820Pll(device, &locked, &vcoFine) != 0 ||
        NgRtl2832uR820Pll(centerHz, ifHz, crystalHz, vcoFine, &pll) != 0) {
        return -1;
    }

    uint8_t registers[7];
    memcpy(registers, shadow, sizeof(registers));
    registers[0] = (registers[0] & 0x0fu) | pll.dividerBits;
    registers[2] = (registers[2] & 0x17u) | 0x80u | (pll.fraction == 0 ? 0x08u : 0u);
    registers[4] = pll.integerBits;
    registers[5] = (uint8_t)pll.fraction;
    registers[6] = (uint8_t)(pll.fraction >> 8);
    uint8_t autotune = shadow[10] & 0xf3u;
    if (NgRtl2832uWriteTuner(device, 0x34, 0x1a, &autotune, 1) != 0 ||
        NgRtl2832uWriteTuner(device, 0x34, 0x10, registers, sizeof(registers)) != 0 ||
        NgRtl2832uReadR820Pll(device, &locked, &vcoFine) != 0) {
        return -1;
    }
    if (!locked) {
        registers[2] = (registers[2] & 0x1fu) | 0x60u;
        if (NgRtl2832uWriteTuner(device, 0x34, 0x12, &registers[2], 1) != 0 ||
            NgRtl2832uReadR820Pll(device, &locked, &vcoFine) != 0 || !locked) {
            return -1;
        }
    }
    autotune |= 0x08u;
    if (NgRtl2832uWriteTuner(device, 0x34, 0x1a, &autotune, 1) != 0) {
        return -1;
    }
    memcpy(shadow, registers, sizeof(registers));
    shadow[10] = autotune;
    return 0;
}

/** @brief Apply the rate divisor and restart the demodulator with the new ratio. */
int NgRtl2832uSetRate(const TNgRtl2832u *device, uint32_t crystalHz, uint32_t requestedHz,
                      double *actualHz)
{
    uint32_t word;
    double appliedHz;
    if (NgRtl2832uRate(crystalHz, requestedHz, &word, &appliedHz) != 0 ||
        WriteDemod(device, 1, 0x9f, (uint16_t)(word >> 16), 2) != 0 ||
        WriteDemod(device, 1, 0xa1, (uint16_t)word, 2) != 0 ||
        WriteDemod(device, 1, 0x01, 0x14, 1) != 0 || WriteDemod(device, 1, 0x01, 0x10, 1) != 0) {
        return -1;
    }
    *actualHz = appliedHz;
    return 0;
}

/** @brief Write the reference baseband FIR and enable the native SDR data path. */
int NgRtl2832uInitBaseband(const TNgRtl2832u *device)
{
    /* Reference response uses eight signed 8-bit taps, then eight signed 12-bit taps
     * encoded as pairs in three bytes. Register order follows the RTL2832U USB ABI. */
    /** @brief One baseband register setting. */
    typedef struct {
        uint8_t page;    /**< Demodulator page. */
        uint8_t address; /**< Register within this page. */
        uint8_t value;   /**< Value written before RX. */
    } TNgRtlDemodSetting;

    static const TNgRtlDemodSetting settings[] = {
        {1, 0x15, 0x00}, {1, 0x16, 0x00}, {1, 0x17, 0x00}, {1, 0x18, 0x00}, {1, 0x19, 0x00},
        {1, 0x1a, 0x00}, {1, 0x1b, 0x00}, {1, 0x1c, 0xca}, {1, 0x1d, 0xdc}, {1, 0x1e, 0xd7},
        {1, 0x1f, 0xd8}, {1, 0x20, 0xe0}, {1, 0x21, 0xf2}, {1, 0x22, 0x0e}, {1, 0x23, 0x35},
        {1, 0x24, 0x06}, {1, 0x25, 0x50}, {1, 0x26, 0x9c}, {1, 0x27, 0x0d}, {1, 0x28, 0x71},
        {1, 0x29, 0x11}, {1, 0x2a, 0x14}, {1, 0x2b, 0x71}, {1, 0x2c, 0x74}, {1, 0x2d, 0x19},
        {1, 0x2e, 0x41}, {1, 0x2f, 0xa5}, {0, 0x19, 0x05}, {1, 0x93, 0xf0}, {1, 0x94, 0x0f},
        {1, 0x11, 0x00}, {1, 0x04, 0x00}, {0, 0x61, 0x60}, {0, 0x06, 0x80}, {1, 0xb1, 0x1b},
        {0, 0x0d, 0x83}};
    for (size_t index = 0; index < sizeof(settings) / sizeof(settings[0]); ++index) {
        if (WriteDemod(device, settings[index].page, settings[index].address, settings[index].value,
                       1) != 0) {
            return -1;
        }
    }
    return 0;
}

/** @brief Configure the low-IF demodulator input for an external R82xx tuner. */
int NgRtl2832uSetLowIf(const TNgRtl2832u *device, uint32_t crystalHz, uint32_t ifHz)
{
    if (crystalHz == 0 || (uint64_t)ifHz * 2 >= crystalHz) {
        return -1;
    }
    uint32_t magnitude = (uint32_t)(((uint64_t)ifHz << 22) / crystalHz);
    uint32_t word = (0u - magnitude) & UINT32_C(0x003fffff);
    if (WriteDemod(device, 1, 0xb1, 0x1a, 1) != 0 || WriteDemod(device, 0, 0x08, 0x4d, 1) != 0 ||
        WriteDemod(device, 1, 0x19, (uint16_t)(word >> 16), 1) != 0 ||
        WriteDemod(device, 1, 0x1a, (uint16_t)(word & 0xff00u) >> 8, 1) != 0 ||
        WriteDemod(device, 1, 0x1b, (uint16_t)(word & 0xffu), 1) != 0) {
        return -1;
    }
    return WriteDemod(device, 1, 0x15, 1, 1);
}

/** @brief Program the signed 14-bit sample clock correction without wraparound. */
int NgRtl2832uSetClockCorrection(const TNgRtl2832u *device, int ppm)
{
    int64_t correction = -(int64_t)ppm * INT64_C(16777216) / INT64_C(1000000);
    if (correction < -8192 || correction > 8191) {
        return -1;
    }
    uint16_t word = (uint16_t)correction & UINT16_C(0x3fff);
    if (WriteDemod(device, 1, 0x3f, word & 0xffu, 1) != 0) {
        return -1;
    }
    return WriteDemod(device, 1, 0x3e, word >> 8, 1);
}

/** @brief Encode floor(crystalHz * 2^22 / requestedHz) in units of four.
 * @details Hardware repeats register bit 27 in bit 28 of the effective divisor.
 */
int NgRtl2832uRate(uint32_t crystalHz, uint32_t requestedHz, uint32_t *word, double *actualHz)
{
    if (requestedHz <= 225000 || requestedHz > 3200000 ||
        (requestedHz > 300000 && requestedHz <= 900000)) {
        return -1;
    }
    uint64_t numerator = (uint64_t)crystalHz << 22;
    uint64_t divisor = (numerator / requestedHz) & ~UINT64_C(3);
    uint32_t encoded = (uint32_t)(divisor & UINT64_C(0x0ffffffc));
    uint32_t decoded = encoded | ((encoded & UINT32_C(0x08000000)) << 1);
    if (decoded == 0 || decoded != divisor) {
        return -1;
    }
    *word = encoded;
    *actualHz = (double)numerator / decoded;
    return 0;
}
