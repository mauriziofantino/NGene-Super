/** @file rtl_r820t.c @brief Reference R820T RF/IF register configuration.
 * @details Register behavior and measured gain steps use the Osmocom rtl-sdr v2.0.2
 * R820T reference. R828D and E4000 use different hardware paths.
 */
#include "common/frontend/rtl_r820t.h"
#include <string.h>

enum {
    NG_R820T_ADDRESS = 0x34,
    NG_R820T_SHADOW_START = 5,
    NG_R820T_REFERENCE_HZ = 28800000,
    NG_R820T_MIN_RF_HZ = 24000000,
    NG_R820T_MAX_RF_HZ = 1766000000,
    NG_R820T_MAX_FILTER_HZ = 8000000
};

/** @brief One masked update relative to the most recently written tuner image. */
typedef struct {
    uint8_t address; /**< Tuner register address. */
    uint8_t mask;    /**< Bits owned by this control. */
    uint8_t value;   /**< New value under mask. */
} TNgR820tSetting;

/** @brief Discrete manual gain values advertised by the reference R820T backend. */
static const int gains[] = {0,   9,   14,  27,  37,  77,  87,  125, 144, 157,
                            166, 197, 207, 229, 254, 280, 297, 328, 338, 364,
                            372, 386, 402, 421, 434, 439, 445, 480, 496};

/** @brief Publish the controls that apply to the identified R820T. */
void NgR820tCapabilities(TNgFrontendCaps *caps)
{
    caps->gainPolicy = NG_GAIN_POLICY_RTL_R82XX;
    strcpy(caps->deviceModel, "RTL-SDR / R820T");
    caps->format = NG_FORMAT_CU8;
    caps->sampleRateMinHz = 225001u;
    caps->sampleRateMaxHz = 3200000u;
    caps->frequencyMinHz = NG_R820T_MIN_RF_HZ;
    caps->frequencyMaxHz = NG_R820T_MAX_RF_HZ;
    caps->tunerGainCount = sizeof(gains) / sizeof(gains[0]);
    memcpy(caps->tunerGains, gains, sizeof(gains));
}

/** @brief Validate exact discrete gains and the reference hardware's supported range. */
int NgR820tValidate(const TNgConfig *config, TNgError *error)
{
    if (config->centerFrequencyHz < NG_R820T_MIN_RF_HZ ||
        config->centerFrequencyHz > NG_R820T_MAX_RF_HZ ||
        config->bandwidthHz > NG_R820T_MAX_FILTER_HZ) {
        return NgFail(error, "R820T requires 24..1766 MHz tuning and bandwidth up to 8 MHz");
    }
    if (config->rtlPpm < -488 || config->rtlPpm > 488) {
        return NgFail(error, "R820T PPM correction must fit the signed sample clock register");
    }
    uint32_t rateWord;
    double rateHz;
    if (NgRtl2832uRate(NG_R820T_REFERENCE_HZ, config->sampleRateHz, &rateWord, &rateHz) != 0) {
        return NgFail(error, "Unsupported RTL2832U sample rate");
    }
    if (config->rtlAutoGain) {
        return NG_OK;
    }
    if (config->rtlIfGainDb != -1) {
        return NgFail(error, "Independent IF gain requires the E4000 SDK backend");
    }
    for (size_t index = 0; index < sizeof(gains) / sizeof(gains[0]); ++index) {
        if (config->rtlGainTenthsDb == gains[index]) {
            return NG_OK;
        }
    }
    return NgFail(error, "R820T manual gain must match a supported discrete setting");
}

/** @brief Write only the requested bits and update the shadow after a complete transaction. */
static int Apply(const TNgRtl2832u *device, uint8_t *shadow, const TNgR820tSetting *settings,
                 size_t count)
{
    for (size_t index = 0; index < count; ++index) {
        const TNgR820tSetting *setting = &settings[index];
        uint8_t *current = &shadow[setting->address - NG_R820T_SHADOW_START];
        uint8_t next = (*current & (uint8_t)~setting->mask) | (setting->value & setting->mask);
        if (NgRtl2832uWriteTuner(device, NG_R820T_ADDRESS, setting->address, &next, 1) != 0) {
            return -1;
        }
        *current = next;
    }
    return 0;
}

/** @brief Trigger channel-filter calibration at 56 MHz and obtain the 4-bit result.
 * @details The first usable code is accepted. A second invalid code is an explicit failure.
 */
static int CalibrateFilter(const TNgRtl2832u *device, uint8_t *shadow, uint32_t crystalHz)
{
    const TNgR820tSetting prepare[] = {{0x0b, 0x60, 0x60}, {0x0f, 0x04, 0x04}, {0x10, 0x03, 0x00}};
    const TNgR820tSetting trigger[] = {{0x0b, 0x10, 0x10}, {0x0b, 0x10, 0x00}, {0x0f, 0x04, 0x00}};
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        uint8_t status[5];
        if (Apply(device, shadow, prepare, sizeof(prepare) / sizeof(prepare[0])) != 0 ||
            NgRtl2832uTuneR820Pll(device, 56000000, 0, crystalHz, shadow + 0x0b) != 0 ||
            Apply(device, shadow, trigger, sizeof(trigger) / sizeof(trigger[0])) != 0 ||
            NgRtl2832uReadTuner(device, NG_R820T_ADDRESS, 0, status, sizeof(status)) != 0) {
            return -1;
        }
        /* Status bits are received in reverse order. Decode bits 3:0 of register 4. */
        const unsigned upper = status[4] >> 4;
        const uint8_t code = (uint8_t)(((upper & 8u) >> 3) | ((upper & 4u) >> 1) |
                                       ((upper & 2u) << 1) | ((upper & 1u) << 3));
        if (code != 0 && code != 15) {
            const TNgR820tSetting calibration = {0x0a, 0x1f, 0x10u | code};
            return Apply(device, shadow, &calibration, 1);
        }
    }
    return -1;
}

/** @brief Select IF filter poles and return the positive tuner IF in Hz. */
static uint32_t Filter(uint32_t bandwidthHz, uint8_t *mode, uint8_t *selection)
{
    static const uint32_t lowPassHz[] = {1700000, 1600000, 1550000, 1450000, 1200000,
                                         900000,  700000,  550000,  450000,  350000};
    if (bandwidthHz > 2430000u) {
        *mode = 0x10;
        *selection = bandwidthHz > 7000000u ? 0x0b : bandwidthHz > 6000000u ? 0x2a : 0x6b;
        return bandwidthHz > 6000000u ? 4570000u : 3570000u;
    }

    *mode = 0;
    *selection = 0x80;
    uint32_t highPassContributionHz = 0;
    if (bandwidthHz > 2050000u) {
        highPassContributionHz = 380000u;
    } else {
        *selection |= 0x20;
    }
    if (bandwidthHz - highPassContributionHz > lowPassHz[0]) {
        highPassContributionHz += 350000u;
    } else {
        *selection |= 0x40;
    }
    const uint32_t remainingHz = bandwidthHz - highPassContributionHz;
    size_t index = 0;
    while (index + 1 < sizeof(lowPassHz) / sizeof(lowPassHz[0]) &&
           lowPassHz[index + 1] >= remainingHz) {
        ++index;
    }
    *selection |= (uint8_t)(15u - index);
    return 2300000u + highPassContributionHz - (highPassContributionHz + lowPassHz[index]) / 2u;
}

/** @brief Select the RF filter and input by local oscillator frequency. */
static int RouteRf(const TNgRtl2832u *device, uint8_t *shadow, uint32_t loHz)
{
    /** @brief Start frequency and tracking filter register value. */
    typedef struct {
        unsigned startMhz; /**< Inclusive RF-path boundary in MHz of LO. */
        uint8_t filter;    /**< Tracking filter capacitors. */
    } TNgR820tBand;

    static const TNgR820tBand bands[] = {
        {0, 0xdf},  {50, 0xbe},  {55, 0x8b},  {60, 0x7b},  {65, 0x69},  {70, 0x58}, {75, 0x44},
        {90, 0x34}, {110, 0x24}, {140, 0x14}, {180, 0x13}, {250, 0x11}, {280, 0x00}};
    unsigned loMhz = loHz / 1000000u;
    size_t band = 0;
    while (band + 1 < sizeof(bands) / sizeof(bands[0]) && loMhz >= bands[band + 1].startMhz) {
        ++band;
    }
    const TNgR820tSetting routing[] = {{0x17, 0x08, loMhz < 75 ? 0x08 : 0x00},
                                       {0x1a, 0xc3,
                                        loMhz < 310   ? 0x02
                                        : loMhz < 588 ? 0x41
                                                      : 0x40},
                                       {0x1b, 0xff, bands[band].filter},
                                       {0x10, 0x0b, 0},
                                       {0x08, 0x3f, 0},
                                       {0x09, 0x3f, 0}};
    return Apply(device, shadow, routing, sizeof(routing) / sizeof(routing[0]));
}

/** @brief Allocate manual gain across alternating LNA and mixer steps or enable tuner AGC. */
static int Gain(const TNgRtl2832u *device, uint8_t *shadow, const TNgConfig *config)
{
    static const int lnaSteps[] = {9, 13, 40, 38, 13, 31, 22, 26, 31, 26, 14, 19, 5, 35, 13};
    static const int mixerSteps[] = {5, 10, 10, 19, 9, 10, 25, 17, 10, 8, 16, 13, 6, 3};
    uint8_t lna = 0;
    uint8_t mixer = 0;
    TNgR820tSetting settings[] = {{0x05, 0x10, 0}, {0x07, 0x10, 0x10}, {0x0c, 0x9f, 0x0b}};
    if (!config->rtlAutoGain) {
        int total = 0;
        while (total < config->rtlGainTenthsDb && lna < sizeof(lnaSteps) / sizeof(lnaSteps[0])) {
            total += lnaSteps[lna++];
            if (total < config->rtlGainTenthsDb &&
                mixer < sizeof(mixerSteps) / sizeof(mixerSteps[0])) {
                total += mixerSteps[mixer++];
            }
        }
        settings[0] = (TNgR820tSetting){0x05, 0x1f, 0x10u | lna};
        settings[1] = (TNgR820tSetting){0x07, 0x1f, mixer};
        settings[2].value = 0x08;
    }
    return Apply(device, shadow, settings, sizeof(settings) / sizeof(settings[0]));
}

/** @brief Complete tuning while the FIFO remains in reset. */
int NgR820tConfigure(const TNgRtl2832u *device, const TNgConfig *config, uint32_t *actualRateHz,
                     TNgError *error)
{
    if (NgR820tValidate(config, error) != NG_OK) {
        return NG_ERROR;
    }
    const uint32_t crystalHz =
        (uint32_t)((int64_t)NG_R820T_REFERENCE_HZ * (1000000 + config->rtlPpm) / 1000000);
    uint8_t shadow[27];
    static const TNgR820tSetting prepare[] = {{0x0c, 0x0f, 0}, {0x13, 0x3f, 49}, {0x1d, 0x38, 0}};
    if (NgRtl2832uInitR820Registers(device, shadow) != 0 ||
        Apply(device, shadow, prepare, sizeof(prepare) / sizeof(prepare[0])) != 0 ||
        CalibrateFilter(device, shadow, crystalHz) != 0) {
        return NgFail(error, "R820T initialization or IF filter calibration failed");
    }

    double rateHz;
    if (NgRtl2832uSetRate(device, NG_R820T_REFERENCE_HZ, config->sampleRateHz, &rateHz) != 0 ||
        NgRtl2832uSetClockCorrection(device, config->rtlPpm) != 0) {
        return NgFail(error, "RTL2832U sample rate or PPM programming failed");
    }
    uint8_t filterMode;
    uint8_t filterSelection;
    uint32_t ifHz = Filter(config->bandwidthHz ? config->bandwidthHz : (uint32_t)rateHz,
                           &filterMode, &filterSelection);
    const TNgR820tSetting receive[] = {{0x0a, 0x70, 0x40u | filterMode},
                                       {0x0b, 0xef, filterSelection},
                                       {0x07, 0x80, 0},
                                       {0x06, 0x78, 0x10},
                                       {0x1e, 0x7f, 0x6e},
                                       {0x05, 0xe0, 0},
                                       {0x1f, 0x80, 0},
                                       {0x0f, 0x80, 0},
                                       {0x19, 0x60, 0x60},
                                       {0x1d, 0xff, 0xfd},
                                       {0x1c, 0xfc, 0x24},
                                       {0x0d, 0xff, 0x53},
                                       {0x0e, 0xff, 0x75},
                                       {0x11, 0x38, 0x38},
                                       {0x17, 0x30, 0x30},
                                       {0x1a, 0x30, 0x20}};
    if (Apply(device, shadow, receive, sizeof(receive) / sizeof(receive[0])) != 0 ||
        RouteRf(device, shadow, (uint32_t)config->centerFrequencyHz + ifHz) != 0 ||
        NgRtl2832uTuneR820Pll(device, (uint32_t)config->centerFrequencyHz, ifHz, crystalHz,
                              shadow + 0x0b) != 0 ||
        NgRtl2832uSetLowIf(device, crystalHz, ifHz) != 0) {
        return NgFail(error, "R820T RF routing, PLL lock or demodulator low IF failed");
    }
    if (Gain(device, shadow, config) != 0) {
        return NgFail(error, "R820T tuner rejected gain settings");
    }
    *actualRateHz = (uint32_t)rateHz;
    return NG_OK;
}

/** @brief Disable the RF, IF and synthesizer stages after stopping bulk RX. */
int NgR820tStandby(const TNgRtl2832u *device)
{
    static const TNgR820tSetting standby[] = {
        {0x06, 0xff, 0xb1}, {0x05, 0xff, 0xa0}, {0x07, 0xff, 0x3a}, {0x08, 0xff, 0x40},
        {0x09, 0xff, 0xc0}, {0x0a, 0xff, 0x36}, {0x0c, 0xff, 0x35}, {0x0f, 0xff, 0x68},
        {0x11, 0xff, 0x03}, {0x17, 0xff, 0xf4}, {0x19, 0xff, 0x0c}};
    uint8_t shadow[27] = {0};
    return Apply(device, shadow, standby, sizeof(standby) / sizeof(standby[0]));
}
