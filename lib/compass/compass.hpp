/**
 * @file compass.hpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief Compass definition and functions - Native ESP-IDF drivers
 * @version 0.4.0
 * @date 2026-12
 */

#pragma once

#include <algorithm>
#include <EasyPreferences.hpp>
#include "i2c_espidf.hpp"
#include "i2c_driver_base.hpp"

#ifdef MPU6050
    #include "imu.hpp"
#endif

// QMC5883L Register definitions
#define QMC5883L_ADDRESS      0x0D
#define QMC5883L_REG_DATA     0x00
#define QMC5883L_REG_STATUS   0x06
#define QMC5883L_REG_CTRL1    0x09
#define QMC5883L_REG_CTRL2    0x0A
#define QMC5883L_REG_SET_RST  0x0B
#define QMC5883L_REG_CHIP_ID  0x0D
#define QMC5883L_STATUS_OVL   0x02
#define QMC5883L_LSB_PER_UT   120.0f

// QMC5883L Configuration values
// Data Rate: 0=10Hz, 1=50Hz, 2=100Hz, 3=200Hz
// Oversampling: 0=512, 1=256, 2=128, 3=64

// HMC5883L Register definitions
#define HMC5883L_ADDRESS      0x1E
#define HMC5883L_REG_CONFIG_A 0x00
#define HMC5883L_REG_CONFIG_B 0x01
#define HMC5883L_REG_MODE     0x02
#define HMC5883L_REG_DATA     0x03
#define HMC5883L_REG_STATUS   0x09
#define HMC5883L_REG_ID_A     0x0A
#define HMC5883L_OVERFLOW     (-4096)
#define HMC5883L_LSB_PER_UT   10.9f

// HMC5883L Configuration values
// Data Rate: 0=0.75Hz, 1=1.5Hz, 2=3Hz, 3=7.5Hz, 4=15Hz, 5=30Hz, 6=75Hz
// Samples: 0=1, 1=2, 2=4, 3=8

// MPU9250/AK8963 Register definitions
#define MPU9250_ADDRESS         0x68
#define MPU9250_REG_WHO_AM_I    0x75
#define MPU9250_REG_PWR_MGMT1   0x6B
#define MPU9250_REG_INT_PIN     0x37
#define MPU9250_REG_ACCEL_XOUT  0x3B
#define MPU9250_REG_ACCEL_CFG   0x1C

#define AK8963_ADDRESS        0x0C
#define AK8963_REG_WIA        0x00
#define AK8963_REG_ST1        0x02
#define AK8963_REG_DATA       0x03
#define AK8963_REG_CNTL1      0x0A
#define AK8963_REG_CNTL2      0x0B
#define AK8963_REG_ASAX       0x10
#define AK8963_ST2_HOFL       0x08

// AK8963 Configuration values
// Mode: 0=PowerDown, 1=Single, 2=Continuous8Hz, 6=Continuous100Hz
// Resolution: 0=14bit, 1=16bit (bit 4)

#ifdef COMPASS_AUTO
    #define ENABLE_COMPASS
#endif

#ifdef IMU_MPU9250
    #define ENABLE_COMPASS
    #define ENABLE_IMU
#endif

#ifdef ENABLE_IMU
    #ifndef IMU_ACCEL_X_SIGN
        #define IMU_ACCEL_X_SIGN 1
    #endif
    #ifndef IMU_ACCEL_Y_SIGN
        #define IMU_ACCEL_Y_SIGN 1
    #endif
    #ifndef IMU_ACCEL_Z_SIGN
        #define IMU_ACCEL_Z_SIGN 1
    #endif
#endif

/**
 * @class QMC5883L_Driver
 * @brief Native ESP-IDF driver for QMC5883L magnetometer.
 *
 */
class QMC5883L_Driver : public I2CDriverBase
{
public:
    QMC5883L_Driver();
    bool begin(uint8_t addr = QMC5883L_ADDRESS);
    bool setDataRate(uint8_t rate);
    bool setSamples(uint8_t samples);
    bool readRaw(float &x, float &y, float &z);

    #ifdef TOUCH_CAPACITIVE
        bool beginShared(int i2cPort, uint8_t addr = QMC5883L_ADDRESS);
    #endif

private:
    uint8_t ctrl1Value;
};

/**
 * @class HMC5883L_Driver
 * @brief Native ESP-IDF driver for HMC5883L magnetometer.
 *
 */
class HMC5883L_Driver : public I2CDriverBase
{
public:
    HMC5883L_Driver();
    bool begin(uint8_t addr = HMC5883L_ADDRESS);
    void setDataRate(uint8_t rate);
    void setSamples(uint8_t samples);
    bool readRaw(float &x, float &y, float &z);

    #ifdef TOUCH_CAPACITIVE
        bool beginShared(int i2cPort, uint8_t addr = HMC5883L_ADDRESS);
    #endif

private:
    uint8_t configAValue;
};

/**
 * @class MPU9250_Driver
 * @brief Native ESP-IDF driver for MPU9250 with AK8963 magnetometer.
 *
 */
class MPU9250_Driver
{
public:
    MPU9250_Driver();
    bool begin(uint8_t addr = MPU9250_ADDRESS);
    #ifdef TOUCH_CAPACITIVE
        bool beginShared(int i2cPort, uint8_t addr = MPU9250_ADDRESS);
    #endif
    bool readSensor();
    bool readAccel(float &ax, float &ay, float &az);
    float getMagX_uT();
    float getMagY_uT();
    float getMagZ_uT();

private:
    uint8_t mpuAddr;
    uint8_t akAddr;
    float magX;
    float magY;
    float magZ;
    float asaX;
    float asaY;
    float asaZ;
    float accelScale;
    #ifdef TOUCH_CAPACITIVE
        int i2cPort = -1;
    #endif

    uint8_t read8(uint8_t addr, uint8_t reg);
    void write8(uint8_t addr, uint8_t reg, uint8_t value);
    bool readBytes(uint8_t addr, uint8_t reg, uint8_t *buffer, size_t len);
    int16_t read16LE(uint8_t addr, uint8_t reg);
    bool bringUp(uint8_t addr);
};

inline constexpr uint8_t COMPASS_BAD_READINGS = 50; /**< Bad readings over the good ones that void the heading, about 1 s. */
inline constexpr int COMPASS_CAL_TIME = 16000; /**< Compass calibration duration in milliseconds. */
inline constexpr float COMPASS_CAL_MIN_RADIUS = 8.0f; /**< Smallest circle of a real turn, in microtesla: a still device stays under 6. */
inline constexpr float COMPASS_CAL_MIN_SPAN = 1.7f; /**< Travel that both axes need in the calibration, in radii: a full turn gives 2. */

/**
 * @class KalmanFilter
 * @brief Implements a simple 1D Kalman filter for angle estimation.
 *
 */
class KalmanFilter
{
    public:
        KalmanFilter(float processNoise, float measurementNoise, float estimateError, float initialEstimate)
            : q(processNoise), r(measurementNoise), p(estimateError), x(initialEstimate) 
        {
            k = 0.0f;
        }

        float update(float measurement)
        {
            measurement = wrapToPi(measurement);
            float y = measurement - x;
            y = wrapToPi(y);

            p = p + q;
            k = p / (p + r);
            x = x + k * y;

            x = wrapToPi(x);

            p = (1 - k) * p;
            return x;
        }

        /**
        * @brief Sets the process and measurement noise constants for the Kalman filter.
        *
        * @details Updates the internal parameters for process noise covariance (q) and measurement noise covariance (r).
        *
        * @param processNoise Value for the process noise covariance.
        * @param measurementNoise Value for the measurement noise covariance.
        */
        void setConstants(float processNoise, float measurementNoise)
        {
            q = processNoise;
            r = measurementNoise;
        }

    private:
        float q; /**< Process noise covariance (Q), representing the process variance. */
        float r; /**< Measurement noise covariance (R), representing the sensor variance. */
        float p; /**< Estimate error covariance (P), representing the estimated error. */
        float k; /**< Kalman gain (K), used to update the state estimate. */
        float x; /**< Value (X), the current state estimate. */

        float wrapToPi(float angle)
        {
            while (angle < -M_PI)
                angle += 2 * M_PI;
            while (angle > M_PI)
                angle -= 2 * M_PI;
            return angle;
        }
};

/**
 * @class MedianFilter
 * @brief Median of the last readings.
 *
 * @details Drops the short spikes that interference leaves in the magnetometer.
 */
class MedianFilter
{
    public:
        /**
        * @brief Adds a reading.
        *
        * @param value New reading.
        * @return Median of the readings kept.
        */
        float update(float value)
        {
            values[next] = value;
            next = (next + 1) % SIZE;
            if (count < SIZE)
                count++;

            float sorted[SIZE];
            std::copy(values, values + count, sorted);
            std::nth_element(sorted, sorted + count / 2, sorted + count);
            return sorted[count / 2];
        }

    private:
        static constexpr uint8_t SIZE = 9;
        float values[SIZE] = {};
        uint8_t next = 0;
        uint8_t count = 0;
};

/**
 * @class CircleFit
 * @brief Least squares circle through the readings of a turn.
 *
 * @details Every reading counts the same, so a few spikes hardly move the center.
 */
class CircleFit
{
    public:
        void add(float x, float y);
        bool hasReadings() const { return count >= 3; }
        bool getCenter(float minRadius, float &x, float &y) const;

    private:
        uint32_t count = 0;
        MedianFilter filterX;   /**< Keeps the spikes out of the travel of the X axis. */
        MedianFilter filterY;   /**< Keeps the spikes out of the travel of the Y axis. */
        float minX = 0.0f;
        float maxX = 0.0f;
        float minY = 0.0f;
        float maxY = 0.0f;
        double originX = 0.0;   /**< First reading: the sums are relative to it. */
        double originY = 0.0;
        double sumX = 0.0;
        double sumY = 0.0;
        double sumXX = 0.0;
        double sumXY = 0.0;
        double sumYY = 0.0;
        double sumXR = 0.0;     /**< Sum of x by its squared distance to the origin. */
        double sumYR = 0.0;     /**< Sum of y by its squared distance to the origin. */
};

/**
 * @class Compass
 * @brief Provides high-level interface for compass (magnetometer) sensor management and heading calculation.
 *
 */
class Compass
{
    public:
        Compass();
        void init();
        #ifdef COMPASS_AUTO
            bool initShared(int i2cPort = -1);
            bool isDetected() const { return sharedChip != SharedChip::NONE; }
        #endif
        bool read(float &x, float &y, float &z);
        int getHeading();
        bool isHeadingValid() const { return headingValid; }
        void calibrate();
        void setDeclinationAngle(float angle);
        void setOffsets(float offsetX, float offsetY);
        void enableKalmanFilter(bool enabled);
        void setKalmanFilterConst(float processNoise, float measureNoise);
        #ifdef ENABLE_IMU
            void setImuAxisSigns(int signX, int signY, int signZ);

            /**
             * @brief Sign in use for an accelerometer axis.
             *
             * @param axis 0 = X, 1 = Y, 2 = Z.
             * @return -1, 0 or 1.
             */
            int8_t getImuAxisSign(uint8_t axis) const { return imuSigns[axis]; }
        #endif

    private:
        #ifdef COMPASS_AUTO
            enum class SharedChip { NONE, QMC5883L, HMC5883L };
            SharedChip sharedChip = SharedChip::NONE;
        #endif
        float declinationAngle;       /**< Magnetic declination angle (in radians or degrees, depending on use). */
        float offX;                   /**< Magnetometer offset for X axis. */
        float offY;                   /**< Magnetometer offset for Y axis. */
        float headingSmooth;          /**< Smoothed heading value. */
        float headingPrevious;        /**< Previous heading value (for smoothing or change detection). */
        MedianFilter filterX;         /**< Spike filter for X axis. */
        MedianFilter filterY;         /**< Spike filter for Y axis. */
        MedianFilter filterZ;         /**< Spike filter for Z axis. */
        uint8_t badReadings = 0;      /**< Bad readings not yet made up for by good ones. */
        bool headingValid = false;    /**< False without a chip, or while its readings are not usable. */
        bool kalmanFilterEnabled;     /**< True if the Kalman filter is enabled for heading smoothing. */
        KalmanFilter kalmanFilter;    /**< Kalman filter instance used for heading estimation. */
        #ifdef ENABLE_IMU
            int8_t imuSigns[3] = {IMU_ACCEL_X_SIGN, IMU_ACCEL_Y_SIGN, IMU_ACCEL_Z_SIGN}; /**< Sign of each accelerometer axis. */
        #endif
        void updateValidity(bool good);
        float countsPerMicrotesla() const;
        float wrapToPi(float angle);
        float unwrapFromPi(float angle, float previousAngle);
};
