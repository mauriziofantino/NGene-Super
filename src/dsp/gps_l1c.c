/** @file gps_l1c.c @brief IS-GPS-800J ranging codes and sine-phased modulation. */
#include "ngene/dsp/gps_l1c.h"
#include "ngene/channel.h"

#define WEIL_LENGTH 10223u

typedef struct {
    uint16_t pilotWeil, pilotInsert;
    uint16_t dataWeil, dataInsert;
    uint16_t overlayPolynomial, overlayInitial;
} TNgL1cParameters;

/* IS-GPS-800J Tables 3.2-2 and 3.2-3, in ascending GPS PRN order. */
static const TNgL1cParameters parameters[] = {
    {5111, 412, 5097, 181, 05111, 03266},   {5109, 161, 5110, 359, 05421, 02040},
    {5108, 1, 5079, 72, 05501, 01527},      {5106, 303, 4403, 1110, 05403, 03307},
    {5103, 207, 4121, 1480, 06417, 03756},  {5101, 4971, 5043, 5034, 06141, 03026},
    {5100, 4496, 5042, 4622, 06351, 00562}, {5098, 5, 5104, 1, 06501, 00420},
    {5095, 4557, 4940, 4547, 06205, 03415}, {5094, 485, 5035, 826, 06235, 00337},
    {5093, 253, 4372, 6284, 07751, 00265},  {5091, 4676, 5064, 4195, 06623, 01230},
    {5090, 1, 5084, 368, 06733, 02204},     {5081, 66, 5048, 1, 07627, 01440},
    {5080, 4485, 4950, 4796, 05667, 02412}, {5069, 282, 5019, 523, 05051, 03516},
    {5068, 193, 5076, 151, 07665, 02761},   {5054, 5211, 3736, 713, 06325, 03750},
    {5044, 729, 4993, 9850, 04365, 02701},  {5027, 4848, 5060, 5734, 04745, 01206},
    {5026, 982, 5061, 34, 07633, 01544},    {5014, 5955, 5096, 6142, 06747, 01774},
    {5004, 9805, 4983, 190, 04475, 00546},  {4980, 670, 4783, 644, 04225, 02213},
    {4915, 464, 4991, 467, 07063, 03707},   {4909, 29, 4815, 5384, 04423, 02051},
    {4893, 429, 4443, 801, 06651, 03650},   {4885, 394, 4769, 594, 04161, 01777},
    {4832, 616, 4879, 4450, 07237, 03203},  {4824, 9457, 4894, 9437, 04473, 01762},
    {4591, 4429, 4985, 4307, 05477, 02100}, {3706, 4771, 5056, 5906, 06163, 00571},
};

_Static_assert(sizeof(parameters) / sizeof(parameters[0]) == NG_LEGACY_MAX_PRN,
               "L1C code parameters must cover the supported GPS PRNs");

static void Primary(const uint8_t legendre[WEIL_LENGTH], unsigned weil, unsigned insertion,
                    int8_t chips[NG_GPS_L1C_PRIMARY_LENGTH])
{
    static const int8_t expansion[] = {1, -1, -1, 1, -1, 1, 1};
    const unsigned offset = insertion - 1;
    for (unsigned index = 0; index < WEIL_LENGTH; ++index) {
        const unsigned chip = index < offset ? index : index + sizeof(expansion);
        chips[chip] = legendre[index] == legendre[(index + weil) % WEIL_LENGTH] ? 1 : -1;
    }
    for (unsigned index = 0; index < sizeof(expansion); ++index) {
        chips[offset + index] = expansion[index];
    }
}

int NgGpsL1cGenerate(unsigned prn, int8_t pilot[NG_GPS_L1C_PRIMARY_LENGTH],
                     int8_t data[NG_GPS_L1C_PRIMARY_LENGTH],
                     int8_t overlay[NG_GPS_L1C_OVERLAY_LENGTH], TNgError *error)
{
    if (!pilot || !data || !overlay || !NgSatellitePrnValid(NG_CONSTELLATION_GPS, prn)) {
        return NgFail(error, "L1C codes require three buffers and GPS PRN 1..32");
    }

    uint8_t legendre[WEIL_LENGTH] = {0};
    for (uint32_t root = 1; root <= WEIL_LENGTH / 2; ++root) {
        legendre[root * root % WEIL_LENGTH] = 1;
    }

    const TNgL1cParameters *code = &parameters[prn - 1];
    Primary(legendre, code->pilotWeil, code->pilotInsert, pilot);
    Primary(legendre, code->dataWeil, code->dataInsert, data);
    unsigned state = code->overlayInitial;
    const unsigned taps = code->overlayPolynomial >> 1;
    for (unsigned index = 0; index < NG_GPS_L1C_OVERLAY_LENGTH; ++index) {
        overlay[index] = state & 1024u ? -1 : 1;
        unsigned feedback = state & taps;
        feedback ^= feedback >> 8;
        feedback ^= feedback >> 4;
        feedback ^= feedback >> 2;
        feedback ^= feedback >> 1;
        state = ((state << 1) | (feedback & 1u)) & 2047u;
    }
    return NG_OK;
}

int8_t NgGpsL1cDataAt(const int8_t chips[NG_GPS_L1C_PRIMARY_LENGTH], uint64_t phase)
{
    const unsigned chip = (unsigned)(phase / NG_GPS_L1C_SUBCHIPS % NG_GPS_L1C_PRIMARY_LENGTH);
    return phase % NG_GPS_L1C_SUBCHIPS < NG_GPS_L1C_SUBCHIPS / 2 ? chips[chip] : -chips[chip];
}

int8_t NgGpsL1cPilotAt(const int8_t chips[NG_GPS_L1C_PRIMARY_LENGTH], uint64_t phase)
{
    const unsigned chip = (unsigned)(phase / NG_GPS_L1C_SUBCHIPS % NG_GPS_L1C_PRIMARY_LENGTH);
    const unsigned pattern = chip % 33u;
    if (pattern == 0 || pattern == 4 || pattern == 6 || pattern == 29) {
        return phase % 2 ? -chips[chip] : chips[chip];
    }
    return NgGpsL1cDataAt(chips, phase);
}
