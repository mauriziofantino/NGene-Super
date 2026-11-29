#include "ngene/dsp/gps_l1c.h"
#include <stdio.h>

/* Initial and final chips, MSB first, from IS-GPS-800J Tables 3.2-2 and 3.2-3. */
static const unsigned endpoints[][6] = {
    {005752067, 020173742, 077001425, 052231646, 03266, 00410},
    {070146401, 035437154, 023342754, 046703351, 02040, 03153},
    {032066222, 000161056, 030523404, 000145161, 01527, 01767},
    {072125121, 071435437, 003777635, 011261273, 03307, 02134},
    {042323273, 015035661, 010505640, 071364603, 03756, 03510},
    {001650642, 032606570, 042134174, 055012662, 03026, 02260},
    {021303446, 003475644, 000471711, 030373701, 00562, 02433},
    {035504263, 011316575, 032237045, 007706523, 00420, 03520},
    {066434311, 023047575, 016004766, 071741157, 03415, 02652},
    {052631623, 007355246, 066234727, 042347523, 00337, 02050},
    {004733076, 015210113, 003755314, 012746122, 00265, 00070},
    {050352603, 072643606, 020604227, 034634113, 01230, 01605},
    {032026612, 063457333, 025477233, 047555063, 02204, 01247},
    {007476042, 046623624, 032025443, 001221116, 01440, 00773},
    {022210746, 035467322, 035503400, 037125437, 02412, 02377},
    {030706376, 070116567, 070504407, 032203664, 03516, 01525},
    {075764610, 062731643, 026163421, 062162634, 02761, 01531},
    {073202225, 014040613, 052176727, 035012616, 03750, 03540},
    {047227426, 007750525, 072557314, 000437232, 02701, 00524},
    {016064126, 037171211, 062043206, 032130365, 01206, 01035},
    {066415734, 001302134, 007151343, 051515733, 01544, 03337},
    {027600270, 037672235, 016027175, 073662313, 01774, 00176},
    {066101627, 032201230, 026267340, 055416712, 00546, 00244},
    {017717055, 037437553, 036272365, 022550142, 02213, 01027},
    {047500232, 023310544, 067707677, 031506062, 03707, 01753},
    {052057615, 007152415, 007760374, 044603344, 02051, 03502},
    {076153566, 002571041, 073633310, 005252052, 03650, 00064},
    {022444670, 052270664, 030401257, 070603616, 01777, 02275},
    {062330044, 061317104, 072606251, 051643216, 03203, 00044},
    {013674337, 043137330, 037370402, 030417163, 01762, 02777},
    {060635146, 020336467, 074255661, 020074570, 02100, 00367},
    {073527653, 040745656, 010171147, 026204176, 00571, 00535},
};

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "GPS L1C contract failed at line %d\n", __LINE__);                     \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static unsigned Pack(const int8_t *chips, unsigned count)
{
    unsigned value = 0;
    for (unsigned index = 0; index < count; ++index) {
        value = (value << 1) | (unsigned)(chips[index] < 0);
    }
    return value;
}

int main(void)
{
    int8_t pilot[NG_GPS_L1C_PRIMARY_LENGTH], data[NG_GPS_L1C_PRIMARY_LENGTH];
    int8_t overlay[NG_GPS_L1C_OVERLAY_LENGTH];
    TNgError error = {{0}};
    for (unsigned prn = 1; prn <= sizeof(endpoints) / sizeof(endpoints[0]); ++prn) {
        const unsigned *expected = endpoints[prn - 1];
        CHECK(NgGpsL1cGenerate(prn, pilot, data, overlay, &error) == NG_OK);
        CHECK(Pack(pilot, 24) == expected[0]);
        CHECK(Pack(pilot + NG_GPS_L1C_PRIMARY_LENGTH - 24, 24) == expected[1]);
        CHECK(Pack(data, 24) == expected[2]);
        CHECK(Pack(data + NG_GPS_L1C_PRIMARY_LENGTH - 24, 24) == expected[3]);
        CHECK(Pack(overlay, 11) == expected[4]);
        CHECK(Pack(overlay + NG_GPS_L1C_OVERLAY_LENGTH - 11, 11) == expected[5]);
    }
    CHECK(NgGpsL1cGenerate(0, pilot, data, overlay, &error) == NG_ERROR);
    CHECK(NgGpsL1cGenerate(33, pilot, data, overlay, &error) == NG_ERROR);
    CHECK(NgGpsL1cGenerate(1, pilot, data, NULL, &error) == NG_ERROR);
    for (unsigned chip = 0; chip < NG_GPS_L1C_PRIMARY_LENGTH; ++chip) {
        const unsigned pattern = chip % 33;
        const int fast = pattern == 0 || pattern == 4 || pattern == 6 || pattern == 29;
        for (unsigned segment = 0; segment < 12; ++segment) {
            const uint64_t phase = 12u * chip + segment;
            const int boc1 = segment < 6 ? 1 : -1;
            const int boc6 = segment % 2 ? -1 : 1;
            CHECK(NgGpsL1cDataAt(data, phase) == data[chip] * boc1);
            CHECK(NgGpsL1cPilotAt(pilot, phase) == pilot[chip] * (fast ? boc6 : boc1));
        }
    }
    CHECK(NgGpsL1cPilotAt(pilot, 12u * NG_GPS_L1C_PRIMARY_LENGTH + 1u) == -pilot[0]);
    puts("GPS L1C primary, overlay and replica contracts passed");
    return 0;
}
