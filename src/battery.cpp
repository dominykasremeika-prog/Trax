#include <Arduino.h>
#include <median.h>
#include "target.h"
#include "globals.h"
#include "battery.h"
#include "config.h"

static struct
{
    uint32_t lastVbatRead;
    MedianAvgFilter<unsigned int, VBAT_SMOOTH> vbatSmooth;
    unsigned int vbatValue;
} s_Battery;

// The reading is computed in a uint32_t, so the resolution and the divider
// are not independent: 330 * (2^bits - 1) * (R1 + R2) has to fit. That
// product is where config.h's "R1+R2 must be less than 3178" comes from --
// at the 12 bits this has always used, 330 * 4095 * 3178 is just under the
// 32-bit ceiling. Raising VBAT_ADC_BITS lowers that limit in proportion, and
// silently overflowing would report a plausible-looking wrong voltage rather
// than failing, so it is checked here instead.
static_assert(330ULL * ((1ULL << VBAT_ADC_BITS) - 1ULL) * (VBAT_R1 + VBAT_R2) <= 0xFFFFFFFFULL,
    "VBAT_ADC_BITS and the VBAT_R1/VBAT_R2 divider (config.h section 10) "
    "overflow the 32-bit voltage calculation. Lower VBAT_ADC_BITS, or use a "
    "divider with a smaller R1+R2.");

void batterySetup()
{
    analogReadResolution(VBAT_ADC_BITS);
}

void checkVbatt()
{
    if (millis() - s_Battery.lastVbatRead < (VBAT_INTERVAL_MS / VBAT_SMOOTH))
        return;
    s_Battery.lastVbatRead = millis();

    unsigned int idx = s_Battery.vbatSmooth.add(analogRead(APIN_VBAT));
    if (idx != 0)
        return;

    unsigned int adc = s_Battery.vbatSmooth;
    s_Battery.vbatValue = 330U * adc * (VBAT_R1 + VBAT_R2) / VBAT_R2 / ((1U << VBAT_ADC_BITS) - 1U);

    crsf_sensor_battery_t crsfbatt = { 0 };
    uint16_t scaledVoltage = s_Battery.vbatValue * VBAT_SCALE;
    // Values are MSB first (BigEndian)
    crsfbatt.voltage = htobe16(scaledVoltage);
    crsf.queuePacket(CRSF_SYNC_BYTE, CRSF_FRAMETYPE_BATTERY_SENSOR, &crsfbatt, sizeof(crsfbatt));

    //Serial.print("ADC="); Serial.print(adc, DEC);
    //Serial.print(" "); Serial.print(s_Battery.vbatValue, DEC); Serial.println("V");
}
