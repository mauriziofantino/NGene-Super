/** @file rtl2832u_control.h @brief Private RTL2832U USB control protocol. */
#ifndef NGENE_RTL2832U_CONTROL_H
#define NGENE_RTL2832U_CONTROL_H

#include <stddef.h>
#include <stdint.h>

/** @brief Synchronous vendor request 0. Return bytes transferred or a negative USB error. */
typedef int (*TNgRtl2832uControl)(void *context, uint8_t direction, uint16_t value, uint16_t index,
                                  unsigned char *data, uint16_t length);

/** @brief Borrowed control pipe. The caller serializes control operations on the device. */
typedef struct {
    TNgRtl2832uControl transfer; /**< USB transport operation. */
    void *context;               /**< Borrowed device context. */
} TNgRtl2832u;

/** @brief Stop and clear the bulk endpoint FIFO before queuing RX. Return zero or -1. */
int NgRtl2832uResetFifo(const TNgRtl2832u *device);

/** @brief Enable or disable the tuner I2C repeater. Return zero or -1. */
int NgRtl2832uSetRepeater(const TNgRtl2832u *device, int enabled);

/** @brief Calculate the hardware resampler word and realized rate in Hz.
 * @param crystalHz Effective demodulator reference in Hz, including any clock correction.
 * @param requestedHz Requested complex pairs per second.
 * @param word Destination for the 28-bit, four-sample-aligned register word.
 * @param actualHz Destination for the realized rate in pairs per second.
 * @return Zero on success or -1 for an unsupported or unrepresentable rate.
 */
int NgRtl2832uRate(uint32_t crystalHz, uint32_t requestedHz, uint32_t *word, double *actualHz);

/** @brief Program the resampler on a powered demodulator before starting bulk RX.
 * @param device Borrowed control pipe. A failed write requires reinitialization before RX.
 * @param crystalHz Effective demodulator clock in Hz.
 * @param requestedHz Requested complex pairs per second.
 * @param actualHz Receives the calculated rate only after all transactions succeed.
 * @return Zero on success or -1 on invalid input or incomplete USB exchange.
 */
int NgRtl2832uSetRate(const TNgRtl2832u *device, uint32_t crystalHz, uint32_t requestedHz,
                      double *actualHz);

/** @brief Power the demodulator for tuner detection and hold the FIFO in reset.
 * @details This prepares register access. Tuner and baseband setup precede bulk RX.
 * @return Zero on success or -1. On failure the owner must attempt power-off.
 */
int NgRtl2832uPowerOn(const TNgRtl2832u *device);

/** @brief Hold the FIFO in reset and power down after cancellation of any bulk requests.
 * @return Zero if both commands complete, or -1 after attempting both commands.
 */
int NgRtl2832uPowerOff(const TNgRtl2832u *device);

/** @brief Read a known tuner identification register using a temporary I2C repeater.
 * @param device Powered demodulator with bulk RX stopped.
 * @param address Tuner address in the bridge's 8-bit write-address encoding.
 * @param registerAddress Tuner register to read.
 * @param identity Receives the byte only after the repeater closes successfully.
 * @return Zero on success or -1. Reinitialize if repeater state cannot be established.
 */
int NgRtl2832uReadTunerId(const TNgRtl2832u *device, uint8_t address, uint8_t registerAddress,
                          uint8_t *identity);

/** @brief Select the in-phase ADC, program the low IF and enable demodulator inversion.
 * @param device Powered device with bulk RX stopped.
 * @param crystalHz Effective demodulator clock in Hz.
 * @param ifHz Positive tuner IF in Hz, below half the clock.
 * @return Zero on success or -1. Reinitialize after a partial write.
 */
int NgRtl2832uSetLowIf(const TNgRtl2832u *device, uint32_t crystalHz, uint32_t ifHz);

/** @brief Apply representable signed clock correction before bulk RX.
 * @param device Powered demodulator.
 * @param ppm Correction in parts per million.
 * @return Zero on success or -1 for register overflow or USB failure.
 */
int NgRtl2832uSetClockCorrection(const TNgRtl2832u *device, int ppm);

/** @brief Initialize the reference FIR and the SDR data path after power-on.
 * @param device Powered demodulator with bulk disabled. Apply tuner-specific IF afterwards.
 * @return Zero on success or -1 on the first failed transaction.
 */
int NgRtl2832uInitBaseband(const TNgRtl2832u *device);

/** @brief Write sequential tuner registers before starting RX.
 * @param device Powered demodulator. The caller serializes control operations.
 * @param address Tuner address in 8-bit write-address encoding.
 * @param firstRegister First register to write.
 * @param registers Borrowed register values.
 * @param count Number of values, without wrapping past register 255.
 * @return Zero on success or -1. On error the caller must reinitialize before RX.
 */
int NgRtl2832uWriteTuner(const TNgRtl2832u *device, uint8_t address, uint8_t firstRegister,
                         const uint8_t *registers, size_t count);

/** @brief Read consecutive raw tuner bytes within a single repeater interval.
 * @param device Powered demodulator. The caller serializes control operations.
 * @param address Tuner address in 8-bit write-address encoding.
 * @param registerAddress First register to read.
 * @param bytes Destination invalid on error.
 * @param length Number of bytes requested.
 * @return Zero for a full read and successful repeater close, or -1.
 */
int NgRtl2832uReadTuner(const TNgRtl2832u *device, uint8_t address, uint8_t registerAddress,
                        uint8_t *bytes, uint16_t length);

/** @brief Set GPIO 0 to drive the bias tee, preserving other pins.
 * @param device Powered demodulator on a board using the reference GPIO assignment.
 * @param enabled Nonzero enables the external supply.
 * @return Zero on success, or -1 after a partial or failed transaction.
 */
int NgRtl2832uSetBiasTee(const TNgRtl2832u *device, int enabled);

/** @brief Load the initial R820T register image after identifying a tuner at 0x34.
 * @param device Powered demodulator with bulk RX disabled.
 * @param shadow Receives registers 0x05 through 0x1f after a successful write.
 * @return Zero on success or -1 on incomplete initialization.
 */
int NgRtl2832uInitR820Registers(const TNgRtl2832u *device, uint8_t shadow[27]);

/** @brief R820T PLL fields ready for masked register writes. */
typedef struct {
    uint8_t dividerBits; /**< Register 0x10, bits 7:5, after VCO fine adjustment. */
    uint8_t integerBits; /**< Register 0x14 integer divider encoding. */
    uint16_t fraction;   /**< Registers 0x15 and 0x16, low byte first. */
} TNgR820Pll;

/** @brief Read lock indication and VCO fine adjustment without changing tuner registers.
 * @param device Powered RTL2832U with an R820T at address 0x34.
 * @param locked Receives 1 when the hardware PLL is locked, 0 otherwise.
 * @param vcoFine Receives the two-bit VCO fine adjustment.
 * @return Zero on success or -1. Outputs are assigned only after repeater close.
 */
int NgRtl2832uReadR820Pll(const TNgRtl2832u *device, int *locked, unsigned *vcoFine);

/** @brief Calculate R820T PLL settings with f_LO = f_center + f_IF, in Hz.
 * @param centerHz Requested RF center frequency.
 * @param ifHz Positive tuner IF.
 * @param crystalHz Effective tuner reference clock.
 * @param vcoFine Current VCO fine reading returned by the tuner.
 * @param pll Writable register fields. Unchanged when no setting is representable.
 * @return Zero on success or -1 for an invalid divider or reference.
 */
int NgRtl2832uR820Pll(uint32_t centerHz, uint32_t ifHz, uint32_t crystalHz, unsigned vcoFine,
                      TNgR820Pll *pll);

/** @brief Program the R820T PLL and require its hardware lock indication.
 * @param device Powered radio with initialized tuner and bulk RX disabled.
 * @param centerHz Requested RF center frequency in Hz.
 * @param ifHz Positive tuner IF in Hz.
 * @param crystalHz Effective tuner reference clock in Hz.
 * @param shadow Current tuner register image from 0x10 through 0x1a inclusive.
 *               Updated only on success. Reinitialize after a partial or unlocked result.
 * @return Zero on verified lock or -1 on invalid parameters, USB failure or no lock.
 * @details The caller also configures the frequency-dependent RF input path and filters.
 */
int NgRtl2832uTuneR820Pll(const TNgRtl2832u *device, uint32_t centerHz, uint32_t ifHz,
                          uint32_t crystalHz, uint8_t shadow[11]);

#endif
