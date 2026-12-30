/**
 * @file sensorsP4.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief ESP32-P4 sensors facade implementation
 * @version 0.4.0
 * @date 2026-12
 */

#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32P4

#include "sensors.hpp"

#ifdef WAVESHARE_P4_35
    // AXP2101 PMIC battery monitor: specific to this board, not a trait of
    // the ESP32-P4 target in general (other P4 boards may not carry it).
    #include "axp2101.hpp"
    extern Axp2101 axp2101;
#endif

#ifdef BATT_ADC_UNIT
    #include "battery.hpp"
    extern Battery battery;
#endif

#ifdef BME280
    #include "bme.hpp"
    extern BME280_Driver bme;
#endif

#ifdef DPS310
    #include "dps310.hpp"
    extern DPS310_Driver dps310;
#endif

#ifdef COMPASS_AUTO
    #include "compass.hpp"
    extern Compass compass;
#endif

/**
 * @class SensorsP4
 * @brief Layer-0 sensors facade for ESP32-P4 boards.
 *
 * @details Battery readings are delegated to the AXP2101 PMIC driver on
 *          boards that carry it (WAVESHARE_P4_35). Ambient readings are
 *          delegated to the BME280 or DPS310 barometer driver, and compass
 *          readings to the auto-detected QMC5883L/HMC5883L driver, both
 *          shared with the touch I2C bus.
 */
class SensorsP4 : public ISensors
{
public:
    /**
     * @brief Reports whether a compass is available.
     *
     * @return true when available.
     */
    bool hasCompass() const override
    {
        #ifdef COMPASS_AUTO
            return compass.isDetected();
        #else
            return false;
        #endif
    }

    /**
     * @brief Reports whether an ambient sensor is available.
     *
     * @return true when available.
     */
    bool hasAmbient() const override
    {
        #if defined(BME280)
            return true;
        #elif defined(DPS310)
            return dps310.isDetected();
        #else
            return false;
        #endif
    }

    /**
     * @brief Reports whether battery monitoring is available.
     *
     * @return true when available.
     */
    bool hasBattery() const override
    {
        #if defined(WAVESHARE_P4_35) || defined(BATT_ADC_UNIT)
            return true;
        #else
            return false;
        #endif
    }

    /**
     * @brief Current compass heading.
     *
     * @return Heading in degrees, 0 without compass.
     */
    int heading() override
    {
        #ifdef COMPASS_AUTO
            return compass.isDetected() ? compass.getHeading() : 0;
        #else
            return 0;
        #endif
    }

    /**
     * @brief Reports whether the last heading can be trusted.
     *
     * @return False without compass, or while it is saturated or does not answer.
     */
    bool headingValid() const override
    {
        #ifdef COMPASS_AUTO
            return compass.isHeadingValid();
        #else
            return false;
        #endif
    }

    /**
     * @brief Reads the ambient sensor.
     *
     * @param data Output readings.
     * @return true when the data is valid.
     */
    bool readAmbient(AmbientData &data) override
    {
        #if defined(BME280)
            float t = 0.0f;
            float p = 0.0f;
            float h = 0.0f;
            if (!bme.readAll(t, p, h))
            {
                data = {};
                return false;
            }
            data.temperature = t;
            data.pressure    = p;
            data.humidity    = h;
            data.altitude    = bme.readAltitude(p);
            return true;
        #elif defined(DPS310)
            float t = 0.0f;
            float p = 0.0f;
            float h = 0.0f;
            if (!dps310.isDetected())
            {
                data.temperature = 0.0f;
                data.pressure    = 0.0f;
                data.humidity    = 0.0f;
                data.altitude    = 0.0f;
                return false;
            }
            dps310.readAll(t, p, h);
            // Sanity check: reject grossly out-of-range readings so a bus
            // glitch can't publish nonsense (plausible range 100..1200 hPa)
            if (p < 10000.0f || p > 120000.0f)
            {
                data.temperature = 0.0f;
                data.pressure    = 0.0f;
                data.humidity    = 0.0f;
                data.altitude    = 0.0f;
                return false;
            }
            data.temperature = t;
            data.pressure    = p;
            data.humidity    = h;
            data.altitude    = dps310.readAltitude(p);
            return true;
        #else
            data.temperature = 0.0f;
            data.pressure    = 0.0f;
            data.humidity    = 0.0f;
            data.altitude    = 0.0f;
            return false;
        #endif
    }

    /**
     * @brief Reads the battery charge level.
     *
     * @return Value from the battery driver, 0 without monitoring.
     */
    float batteryLevel() override
    {
        #ifdef WAVESHARE_P4_35
            return axp2101.readBattery();
        #elif defined(BATT_ADC_UNIT)
            return battery.readBattery();
        #else
            return 0.0f;
        #endif
    }

    /**
     * @brief Last measured battery voltage.
     *
     * @return Voltage, 0 without monitoring.
     */
    float batteryVoltage() override
    {
        #ifdef WAVESHARE_P4_35
            return axp2101.lastVoltage();
        #elif defined(BATT_ADC_UNIT)
            return battery.lastVoltage();
        #else
            return 0.0f;
        #endif
    }

    /**
     * @brief Reports whether the battery is charging.
     *
     * @return true when charging.
     */
    bool isCharging() override
    {
        #ifdef WAVESHARE_P4_35
            return axp2101.isCharging();
        #else
            return battery.isChargingInferred();
        #endif
    }
};

/**
 * @brief Provides the P4 sensors facade as the Layer-1 .
 *
 * @return The P4 sensors facade.
 */
ISensors &sensors()
{
    static SensorsP4 instance;
    return instance;
}

#endif // CONFIG_IDF_TARGET_ESP32P4
