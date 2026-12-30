/**
 * @file sensorsS3.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief ESP32-S3 sensors facade implementation (native ESP-IDF drivers)
 * @version 0.4.0
 * @date 2026-12
 */

#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32S3

#include "sensors.hpp"
#include "battery.hpp"

// compass.hpp derives ENABLE_COMPASS from the board magnetometer/IMU macros,
// so it must be included before that macro is queried below.
#if defined(COMPASS_AUTO) || defined(IMU_MPU9250)
    #include "compass.hpp"
    extern Compass compass;
#endif

#ifdef BME280
    #include "bme.hpp"
    extern BME280_Driver bme;
#endif

#ifdef DPS310
    #include "dps310.hpp"
    extern DPS310_Driver dps310;
#endif

extern Battery battery;

/**
 * @class SensorsS3
 * @brief Layer-0 sensors facade for ESP32-S3 boards.
 *
 * @details Delegates each reading to the existing native driver present on the
 *          board. Absent sensors are resolved at compile time through the board
 *          capability macros and reported via the has*() queries, returning
 *          neutral values so the logic can stay branch-free at runtime.
 */
class SensorsS3 : public ISensors
{
public:
    /**
     * @brief Reports whether a compass is available.
     *
     * @return true when available.
     */
    bool hasCompass() const override
    {
        #ifdef ENABLE_COMPASS
            return true;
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
        #ifdef BATT_ADC_UNIT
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
        #ifdef ENABLE_COMPASS
            return compass.getHeading();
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
        #ifdef ENABLE_COMPASS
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
        #ifdef BATT_ADC_UNIT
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
        #ifdef BATT_ADC_UNIT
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
        return battery.isChargingInferred();
    }
};

/**
 * @brief Provides the S3 sensors facade as the Layer-1 .
 *
 * @return The S3 sensors facade.
 */
ISensors &sensors()
{
    static SensorsS3 instance;
    return instance;
}

#endif // CONFIG_IDF_TARGET_ESP32S3
