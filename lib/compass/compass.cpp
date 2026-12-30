/**
 * @file compass.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com) 
 * @brief Compass definition and functions - Native ESP-IDF drivers
 * @version 0.4.0
 * @date 2026-12
 */

#include "compass.hpp"
#include "tft.hpp"
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esp_timer.h"
#include "gpsMath.hpp"

static const char* TAG = "COMPASS";


// ============================================================================
// QMC5883L Native Driver Implementation
// ============================================================================

/**
 * @brief Constructs QMC5883L driver with default configuration.
 *
 * @details Initializes with default I2C address and control register value.
 */
QMC5883L_Driver::QMC5883L_Driver() : I2CDriverBase(QMC5883L_ADDRESS), ctrl1Value(0x01) {}

/**
 * @brief Initializes the QMC5883L magnetometer.
 *
 * @details Verifies chip ID, performs soft reset, configures SET/RESET period,
 *          and sets continuous mode with 10Hz ODR, 2G range, 512 oversampling.
 *
 * @param addr I2C address (default 0x0D).
 * @return true if initialization successful, false otherwise.
 */
bool QMC5883L_Driver::begin(uint8_t addr)
{
    i2cAddr = addr;

    // Check Chip ID (QMC5883L ID is usually 0xFF)
    uint8_t chipID = read8(QMC5883L_REG_CHIP_ID);
    if (chipID != 0xFF)
    {
        ESP_LOGE(TAG, "QMC5883L not found at 0x%02X, Chip ID: 0x%02X (expected 0xFF)", addr, chipID);
        return false;
    }

    // Soft reset
    if (!write8(QMC5883L_REG_CTRL2, 0x80))
    {
        ESP_LOGE(TAG, "QMC5883L soft reset failed");
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(20));

    // Set/Reset period
    if (!write8(QMC5883L_REG_SET_RST, 0x01))
    {
        ESP_LOGE(TAG, "QMC5883L SET/RST config failed");
        return false;
    }

    // Control register 1: Continuous mode, 10Hz ODR, 2G range, 512x oversampling
    // Bits: OSR[7:6]=00(512), RNG[5:4]=00(2G), ODR[3:2]=00(10Hz), MODE[1:0]=01(Continuous)
    ctrl1Value = 0x01;  // Continuous mode, 10Hz, 2G, 512 OSR
    if (!write8(QMC5883L_REG_CTRL1, ctrl1Value))
    {
        ESP_LOGE(TAG, "QMC5883L CTRL1 config failed");
        return false;
    }

    vTaskDelay(pdMS_TO_TICKS(10));

    return true;
}

/**
 * @brief Sets the output data rate.
 *
 * @param rate 0=10Hz, 1=50Hz, 2=100Hz, 3=200Hz.
 * @return true if successful, false on error.
 */
bool QMC5883L_Driver::setDataRate(uint8_t rate)
{
    ctrl1Value = (ctrl1Value & 0xF3) | ((rate & 0x03) << 2);
    return write8(QMC5883L_REG_CTRL1, ctrl1Value);
}

/**
 * @brief Sets the oversampling rate.
 *
 * @param samples 0=512, 1=256, 2=128, 3=64.
 * @return true if successful, false on error.
 */
bool QMC5883L_Driver::setSamples(uint8_t samples)
{
    ctrl1Value = (ctrl1Value & 0x3F) | ((samples & 0x03) << 6);
    return write8(QMC5883L_REG_CTRL1, ctrl1Value);
}

/**
 * @brief Reads raw magnetometer data.
 *
 * @param x Reference for X-axis raw value.
 * @param y Reference for Y-axis raw value.
 * @param z Reference for Z-axis raw value.
 *
 * @return True when the data is new and no axis is saturated.
 */
bool QMC5883L_Driver::readRaw(float &x, float &y, float &z)
{
    // 1. Check Data Ready (Bit 0 of Status Register 0x06)
    uint8_t status = read8(QMC5883L_REG_STATUS);
    if ((status & 0x01) == 0)
        return false;

    uint8_t buffer[6];
    if (!readBytes(QMC5883L_REG_DATA, buffer, 6))
        return false;

    x = (int16_t)(buffer[0] | (buffer[1] << 8));  // LSB first (little-endian)
    y = (int16_t)(buffer[2] | (buffer[3] << 8));
    z = (int16_t)(buffer[4] | (buffer[5] << 8));
    return (status & QMC5883L_STATUS_OVL) == 0;
}

#ifdef TOUCH_CAPACITIVE
/**
 * @brief Initializes the QMC5883L over an I2C bus already owned by LovyanGFX.
 *
 * @details For boards where the touch panel is I2C (TOUCH_CAPACITIVE), shares
 *          the bus already brought up for the touch controller instead of
 *          opening a second bus. Same bring-up sequence as begin().
 *
 * @param i2cPort I2C port already initialized by LovyanGFX (touch bus).
 * @param addr    I2C address (default 0x0D).
 * @return true if initialization successful, false otherwise.
 */
bool QMC5883L_Driver::beginShared(int i2cPort, uint8_t addr)
{
    I2CDriverBase::beginShared(i2cPort);
    i2cAddr = addr;

    uint8_t chipId = read8(QMC5883L_REG_CHIP_ID);
    if (chipId != 0xFF)
        return false;

    write8(QMC5883L_REG_CTRL2, 0x80);
    vTaskDelay(pdMS_TO_TICKS(20));

    write8(QMC5883L_REG_SET_RST, 0x01);

    ctrl1Value = 0x01;
    write8(QMC5883L_REG_CTRL1, ctrl1Value);

    vTaskDelay(pdMS_TO_TICKS(10));

    return true;
}
#endif

// ============================================================================
// HMC5883L Native Driver Implementation
// ============================================================================

/**
 * @brief Constructs HMC5883L driver with default configuration.
 *
 * @details Initializes with default I2C address and config register value.
 */
HMC5883L_Driver::HMC5883L_Driver() : I2CDriverBase(HMC5883L_ADDRESS), configAValue(0x70) {}

/**
 * @brief Initializes the HMC5883L magnetometer.
 *
 * @details Verifies device identity, configures 8 samples average at 15Hz,
 *          and sets continuous measurement mode with default gain.
 *
 * @param addr I2C address (default 0x1E).
 * @return true if initialization successful, false otherwise.
 */
bool HMC5883L_Driver::begin(uint8_t addr)
{
    i2cAddr = addr;

    // Check identification registers (should read 'H', '4', '3')
    uint8_t idA = read8(HMC5883L_REG_ID_A);
    if (idA != 'H')
    {
        ESP_LOGE(TAG, "HMC5883L not found, ID: 0x%02X", idA);
        return false;
    }

    // Config A: 8 samples average, 15Hz, normal measurement
    // Bits: MA[6:5]=11(8 samples), DO[4:2]=100(15Hz), MS[1:0]=00(normal)
    configAValue = 0x70;  // 8 samples, 15Hz
    write8(HMC5883L_REG_CONFIG_A, configAValue);

    // Config B: Gain = 1.3Ga (default)
    write8(HMC5883L_REG_CONFIG_B, 0x20);

    // Mode: Continuous measurement
    write8(HMC5883L_REG_MODE, 0x00);

    vTaskDelay(pdMS_TO_TICKS(20));

    return true;
}

/**
 * @brief Sets the output data rate.
 *
 * @param rate 0=0.75Hz, 1=1.5Hz, 2=3Hz, 3=7.5Hz, 4=15Hz, 5=30Hz, 6=75Hz.
 */
void HMC5883L_Driver::setDataRate(uint8_t rate)
{
    configAValue = (configAValue & 0xE3) | ((rate & 0x07) << 2);
    write8(HMC5883L_REG_CONFIG_A, configAValue);
}

/**
 * @brief Sets the samples average.
 *
 * @param samples 0=1, 1=2, 2=4, 3=8.
 */
void HMC5883L_Driver::setSamples(uint8_t samples)
{
    configAValue = (configAValue & 0x9F) | ((samples & 0x03) << 5);
    write8(HMC5883L_REG_CONFIG_A, configAValue);
}

/**
 * @brief Reads raw magnetometer data.
 *
 * @details Note: HMC5883L data order is X, Z, Y (not X, Y, Z).
 *
 * @param x Reference for X-axis raw value.
 * @param y Reference for Y-axis raw value.
 * @param z Reference for Z-axis raw value.
 *
 * @return True when the data is new and no axis is saturated.
 */
bool HMC5883L_Driver::readRaw(float &x, float &y, float &z)
{
    // Check Data Ready (Bit 0 of Status Register 0x09)
    uint8_t status = read8(HMC5883L_REG_STATUS);
    if ((status & 0x01) == 0)
        return false;

    uint8_t buffer[6];
    if (!readBytes(HMC5883L_REG_DATA, buffer, 6))
        return false;

    // HMC5883L order: X MSB, X LSB, Z MSB, Z LSB, Y MSB, Y LSB (big-endian)
    x = (int16_t)((buffer[0] << 8) | buffer[1]);
    z = (int16_t)((buffer[2] << 8) | buffer[3]);
    y = (int16_t)((buffer[4] << 8) | buffer[5]);
    return x != HMC5883L_OVERFLOW && y != HMC5883L_OVERFLOW && z != HMC5883L_OVERFLOW;
}

#ifdef TOUCH_CAPACITIVE
/**
 * @brief Initializes the HMC5883L over an I2C bus already owned by LovyanGFX.
 *
 * @details For boards where the touch panel is I2C (TOUCH_CAPACITIVE), shares
 *          the bus already brought up for the touch controller instead of
 *          opening a second bus. Same bring-up sequence as begin().
 *
 * @param i2cPort I2C port already initialized by LovyanGFX (touch bus).
 * @param addr    I2C address (default 0x1E).
 * @return true if initialization successful, false otherwise.
 */
bool HMC5883L_Driver::beginShared(int i2cPort, uint8_t addr)
{
    I2CDriverBase::beginShared(i2cPort);
    i2cAddr = addr;

    uint8_t idA = read8(HMC5883L_REG_ID_A);
    if (idA != 'H')
        return false;

    configAValue = 0x70;
    write8(HMC5883L_REG_CONFIG_A, configAValue);
    write8(HMC5883L_REG_CONFIG_B, 0x20);
    write8(HMC5883L_REG_MODE, 0x00);

    vTaskDelay(pdMS_TO_TICKS(20));

    return true;
}
#endif

// ============================================================================
// MPU9250/AK8963 Native Driver Implementation
// ============================================================================

/**
 * @brief Constructs MPU9250 driver with default configuration.
 *
 * @details Initializes with default I2C addresses for MPU9250 and AK8963.
 */
MPU9250_Driver::MPU9250_Driver()
    : mpuAddr(MPU9250_ADDRESS), akAddr(AK8963_ADDRESS),
      magX(0), magY(0), magZ(0), asaX(1), asaY(1), asaZ(1),
      accelScale(16384.0f) {}

/**
 * @brief Reads a single byte from a register.
 *
 * @details Dispatches to the I2C bus already owned by LovyanGFX (touch panel
 *          bus) once beginShared() has been called, otherwise falls back to
 *          the standalone I2CNative bus.
 *
 * @param addr I2C device address.
 * @param reg Register address.
 * @return Register value.
 */
uint8_t MPU9250_Driver::read8(uint8_t addr, uint8_t reg)
{
    #ifdef TOUCH_CAPACITIVE
        if (i2cPort >= 0)
        {
            auto result = lgfx::i2c::readRegister8(i2cPort, addr, reg);
            return result.has_value() ? result.value() : 0;
        }
    #endif
    return i2c.read8(addr, reg);
}

/**
 * @brief Writes a single byte to a register.
 *
 * @param addr I2C device address.
 * @param reg Register address.
 * @param value Value to write.
 */
void MPU9250_Driver::write8(uint8_t addr, uint8_t reg, uint8_t value)
{
    #ifdef TOUCH_CAPACITIVE
        if (i2cPort >= 0)
        {
            lgfx::i2c::writeRegister8(i2cPort, addr, reg, value);
            return;
        }
    #endif
    i2c.write8(addr, reg, value);
}

/**
 * @brief Reads a burst of bytes starting at a register.
 *
 * @param addr   I2C device address.
 * @param reg    Starting register address.
 * @param buffer Destination buffer.
 * @param len    Number of bytes to read.
 * @return true if all bytes were read.
 */
bool MPU9250_Driver::readBytes(uint8_t addr, uint8_t reg, uint8_t *buffer, size_t len)
{
    #ifdef TOUCH_CAPACITIVE
        if (i2cPort >= 0)
            return lgfx::i2c::readRegister(i2cPort, addr, reg, buffer, len).has_value();
    #endif
    return i2c.readBytes(addr, reg, buffer, len) == len;
}

/**
 * @brief Reads a 16-bit value from two consecutive registers (LSB first).
 *
 * @param addr I2C device address.
 * @param reg Starting register address.
 * @return 16-bit signed value.
 */
int16_t MPU9250_Driver::read16LE(uint8_t addr, uint8_t reg)
{
    uint8_t buffer[2];
    readBytes(addr, reg, buffer, 2);
    return (int16_t)(buffer[0] | (buffer[1] << 8));
}


/**
 * @brief Reads accelerometer data from the MPU9250.
 *
 * @details Reads 6 bytes starting at ACCEL_XOUT_H and converts to g units.
 *
 * @param ax X-axis acceleration in g.
 * @param ay Y-axis acceleration in g.
 * @param az Z-axis acceleration in g.
 * @return False when the read failed or all the axes are 0, which gravity makes impossible.
 */
bool MPU9250_Driver::readAccel(float &ax, float &ay, float &az)
{
    uint8_t buffer[6];
    if (!readBytes(mpuAddr, MPU9250_REG_ACCEL_XOUT, buffer, 6))
        return false;
    ax = (int16_t)((buffer[0] << 8) | buffer[1]) / accelScale;
    ay = (int16_t)((buffer[2] << 8) | buffer[3]) / accelScale;
    az = (int16_t)((buffer[4] << 8) | buffer[5]) / accelScale;
    return ax != 0.0f || ay != 0.0f || az != 0.0f;
}

/**
 * @brief Initializes the MPU9250 and AK8963 magnetometer.
 *
 * @param addr MPU9250 I2C address (default 0x68).
 * @return true if initialization successful, false otherwise.
 */
bool MPU9250_Driver::begin(uint8_t addr)
{
    return bringUp(addr);
}

#ifdef TOUCH_CAPACITIVE
/**
 * @brief Initializes the MPU9250/AK8963 over an I2C bus already owned by LovyanGFX.
 *
 * @details Shares the bus already brought up for the touch controller instead
 *          of opening a second bus — the new i2c_master driver forbids a
 *          second owner of the same port. Same bring-up sequence as begin().
 *
 * @param i2cPort I2C port already initialized by LovyanGFX (touch bus).
 * @param addr    MPU9250 I2C address (default 0x68).
 * @return true if initialization successful, false otherwise.
 */
bool MPU9250_Driver::beginShared(int i2cPort, uint8_t addr)
{
    this->i2cPort = i2cPort;
    return bringUp(addr);
}
#endif

/**
 * @brief Wakes up MPU9250, enables I2C bypass to access AK8963 directly,
 *        reads sensitivity adjustment values, and configures continuous mode.
 *
 * @param addr MPU9250 I2C address (default 0x68).
 * @return true if initialization successful, false otherwise.
 */
bool MPU9250_Driver::bringUp(uint8_t addr)
{
    mpuAddr = addr;

    // Check MPU9250 WHO_AM_I
    uint8_t whoAmI = read8(mpuAddr, MPU9250_REG_WHO_AM_I);
    if (whoAmI != 0x71 && whoAmI != 0x73)
    {
        ESP_LOGE(TAG, "MPU9250 not found, WHO_AM_I: 0x%02X", whoAmI);
        return false;
    }

    // Wake up MPU9250
    write8(mpuAddr, MPU9250_REG_PWR_MGMT1, 0x00);
    vTaskDelay(pdMS_TO_TICKS(100));

    // Enable I2C bypass to access AK8963 directly
    write8(mpuAddr, MPU9250_REG_INT_PIN, 0x02);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Check AK8963 WHO_AM_I
    uint8_t akId = read8(akAddr, AK8963_REG_WIA);
    if (akId != 0x48)
    {
        ESP_LOGE(TAG, "AK8963 not found, WIA: 0x%02X", akId);
        return false;
    }

    // Power down AK8963 before changing mode
    write8(akAddr, AK8963_REG_CNTL1, 0x00);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Enter Fuse ROM access mode to read sensitivity adjustment values
    write8(akAddr, AK8963_REG_CNTL1, 0x0F);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Read sensitivity adjustment values
    uint8_t rawAsaX = read8(akAddr, AK8963_REG_ASAX);
    uint8_t rawAsaY = read8(akAddr, AK8963_REG_ASAX + 1);
    uint8_t rawAsaZ = read8(akAddr, AK8963_REG_ASAX + 2);

    // Calculate adjustment factors: Hadj = H * ((ASA - 128) * 0.5 / 128 + 1)
    asaX = ((rawAsaX - 128) * 0.5f / 128.0f) + 1.0f;
    asaY = ((rawAsaY - 128) * 0.5f / 128.0f) + 1.0f;
    asaZ = ((rawAsaZ - 128) * 0.5f / 128.0f) + 1.0f;

    // Power down again
    write8(akAddr, AK8963_REG_CNTL1, 0x00);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Set continuous measurement mode 2 (100Hz) with 16-bit resolution
    write8(akAddr, AK8963_REG_CNTL1, 0x16);
    vTaskDelay(pdMS_TO_TICKS(10));

    // Configure accelerometer: ±2g range (accelScale = 16384)
    write8(mpuAddr, MPU9250_REG_ACCEL_CFG, 0x00);
    accelScale = 16384.0f;

    return true;
}

/**
 * @brief Reads magnetometer data from AK8963.
 *
 * @details Checks data ready status and reads 6 bytes of magnetometer data.
 *          Applies sensitivity adjustment to raw values.
 *
 * @return True when the data is new and the sensor is not saturated.
 */
bool MPU9250_Driver::readSensor()
{
    // Check if data is ready
    uint8_t st1 = read8(akAddr, AK8963_REG_ST1);
    if (!(st1 & 0x01))
        return false;

    // Read magnetometer data (6 bytes) + ST2 to complete read cycle
    uint8_t buffer[7];
    if (!readBytes(akAddr, AK8963_REG_DATA, buffer, 7))
        return false;

    int16_t rawX = buffer[0] | (buffer[1] << 8);
    int16_t rawY = buffer[2] | (buffer[3] << 8);
    int16_t rawZ = buffer[4] | (buffer[5] << 8);
    // buffer[6] is ST2 register (required to complete read), with the overflow flag
    if (buffer[6] & AK8963_ST2_HOFL)
        return false;

    // Apply sensitivity adjustment and convert to microtesla
    // AK8963 scale: 4912 uT for 16-bit mode (32760 counts)
    const float scale = 4912.0f / 32760.0f;
    magX = rawX * asaX * scale;
    magY = rawY * asaY * scale;
    magZ = rawZ * asaZ * scale;
    return true;
}

/**
 * @brief Gets X-axis magnetic field in microtesla.
 *
 * @return Magnetic field in microtesla (uT).
 */
float MPU9250_Driver::getMagX_uT() { return magX; }

/**
 * @brief Gets Y-axis magnetic field in microtesla.
 *
 * @return Magnetic field in microtesla (uT).
 */
float MPU9250_Driver::getMagY_uT() { return magY; }

/**
 * @brief Gets Z-axis magnetic field in microtesla.
 *
 * @return Magnetic field in microtesla (uT).
 */
float MPU9250_Driver::getMagZ_uT() { return magZ; }

// ============================================================================
// Global Compass Instances
// ============================================================================

#ifdef IMU_MPU9250
    MPU9250_Driver IMU = MPU9250_Driver();
#endif

#ifdef COMPASS_AUTO
    // No fixed HMC5883L/QMC5883 compile-time flag: which chip is physically
    // present is auto-detected at runtime in Compass::initShared().
    QMC5883L_Driver compQmcShared = QMC5883L_Driver();
    HMC5883L_Driver compHmcShared = HMC5883L_Driver();
#endif

/**
 * @brief Adds a reading to the circle.
 *
 * @param x X-axis value.
 * @param y Y-axis value.
 */
void CircleFit::add(float x, float y)
{
    float smoothX = filterX.update(x);
    float smoothY = filterY.update(y);

    if (count == 0)
    {
        originX = x;
        originY = y;
        minX = maxX = smoothX;
        minY = maxY = smoothY;
    }

    minX = std::min(minX, smoothX);
    maxX = std::max(maxX, smoothX);
    minY = std::min(minY, smoothY);
    maxY = std::max(maxY, smoothY);

    double dx = x - originX;
    double dy = y - originY;
    double r = dx * dx + dy * dy;

    count++;
    sumX += dx;
    sumY += dy;
    sumXX += dx * dx;
    sumXY += dx * dy;
    sumYY += dy * dy;
    sumXR += dx * r;
    sumYR += dy * r;
}

/**
 * @brief Calculates the center of the circle, if the readings cover enough of it.
 *
 * @param minRadius Smallest circle taken as a turn, in the units of the readings.
 * @param x Receives the X of the center, untouched without a result.
 * @param y Receives the Y of the center, untouched without a result.
 * @return False without readings, or when they are not of a turn: too close together, or only part of the circle.
 */
bool CircleFit::getCenter(float minRadius, float &x, float &y) const
{
    if (!hasReadings())
        return false;

    double meanX = sumX / count;
    double meanY = sumY / count;
    double meanR = (sumXX + sumYY) / count;
    double xx = sumXX - sumX * meanX;
    double xy = sumXY - sumX * meanY;
    double yy = sumYY - sumY * meanY;
    double xr = sumXR - sumX * meanR;
    double yr = sumYR - sumY * meanR;

    double det = xx * yy - xy * xy;
    if (det <= xx * yy * 0.001)
        return false;

    double centerX = (xr * yy - yr * xy) / (2.0 * det);
    double centerY = (yr * xx - xr * xy) / (2.0 * det);
    double radius = sqrt(meanR - 2.0 * (centerX * meanX + centerY * meanY) + centerX * centerX + centerY * centerY);
    double span = std::min(maxX - minX, maxY - minY);
    if (radius < minRadius || span < radius * COMPASS_CAL_MIN_SPAN)
        return false;

    x = (float)(originX + centerX);
    y = (float)(originY + centerY);
    return true;
}

/**
 * @brief Compass class constructor with default filter and calibration values.
 *
 */
Compass::Compass()
        : declinationAngle(0.037f), // Barcelona in 2026, 2.1 deg east (WMM2025), in radians
          offX(0.0f), offY(0.0f),
          headingSmooth(0.0f), headingPrevious(0.0f),
          kalmanFilterEnabled(true),
          kalmanFilter(0.01f, 0.1f, 1.0f, 0.0f)
{
}

/**
 * @brief Initializes the compass/magnetometer sensor hardware and configuration.
 *
 */
void Compass::init()
{
#ifdef IMU_MPU9250
    #ifdef TOUCH_CAPACITIVE
        bool imuOk = IMU.beginShared(I2C_PORT);
    #else
        bool imuOk = IMU.begin();
    #endif
    if (!imuOk)
    {
        ESP_LOGE(TAG, "MPU9250/AK8963 initialization failed");
        ESP_LOGE(TAG, "Check IMU wiring or try cycling power");
        return;
    }
    headingValid = true;
    ESP_LOGI(TAG, "MPU9250/AK8963 init OK");
#endif
}

#ifdef COMPASS_AUTO
/**
 * @brief Initializes the compass, auto-detecting whether the physical chip
 *        is a QMC5883L or HMC5883L.
 *
 * @details No fixed HMC5883L/QMC5883 compile-time flag exists for this board:
 *          tries QMC5883L first (chip ID check), then HMC5883L, and keeps
 *          whichever responds. On boards with an I2C touch panel
 *          (TOUCH_CAPACITIVE), pass the lgfx I2C port already brought up by
 *          LovyanGFX to share that bus (also used by the AXP2101 PMIC /
 *          BME280 where present). On boards without an I2C touch panel,
 *          i2cPort is ignored and a standalone I2CNative bus is used instead.
 *
 * @param i2cPort lgfx I2C port already initialized by LovyanGFX (ignored on
 *                boards without an I2C touch panel).
 * @return true if a compass chip was detected and initialized.
 */
bool Compass::initShared(int i2cPort)
{
    #ifdef TOUCH_CAPACITIVE
        bool qmcOk = (i2cPort >= 0) ? compQmcShared.beginShared(i2cPort) : compQmcShared.begin();
    #else
        bool qmcOk = compQmcShared.begin();
    #endif
    if (qmcOk)
    {
        compQmcShared.setDataRate(3);   // 200Hz
        compQmcShared.setSamples(2);    // 128 oversampling
        sharedChip = SharedChip::QMC5883L;
        headingValid = true;
        ESP_LOGI(TAG, "QMC5883L init OK (auto-detected)");
        return true;
    }

    #ifdef TOUCH_CAPACITIVE
        bool hmcOk = (i2cPort >= 0) ? compHmcShared.beginShared(i2cPort) : compHmcShared.begin();
    #else
        bool hmcOk = compHmcShared.begin();
    #endif
    if (hmcOk)
    {
        compHmcShared.setDataRate(6);   // 75Hz
        compHmcShared.setSamples(0);    // 1 sample
        sharedChip = SharedChip::HMC5883L;
        headingValid = true;
        ESP_LOGI(TAG, "HMC5883L init OK (auto-detected)");
        return true;
    }

    ESP_LOGE(TAG, "No compass detected (tried QMC5883L, HMC5883L)");
    return false;
}
#endif

/**
 * @brief Reads raw X, Y, Z magnetometer data from the compass sensor.
 *
 * @param x Reference variable for X-axis.
 * @param y Reference variable for Y-axis.
 * @param z Reference variable for Z-axis.
 *
 * @return True when the values are new and not saturated.
 */
bool Compass::read(float &x, float &y, float &z)
{
    bool newData = false;

#ifdef COMPASS_AUTO
    if (sharedChip == SharedChip::QMC5883L)
        newData = compQmcShared.readRaw(x, y, z);
    else if (sharedChip == SharedChip::HMC5883L)
        newData = compHmcShared.readRaw(x, y, z);
#endif

#ifdef IMU_MPU9250
    newData = IMU.readSensor();
    if (newData)
    {
        x = IMU.getMagX_uT();
        y = IMU.getMagY_uT();
        z = IMU.getMagZ_uT();
    }
#endif

#if defined(ICENAV_BOARD) || defined(WAVESHARE_P4_43)
    if (newData)
        y = y * -1;
#endif

    return newData;
}

/**
 * @brief Scale of the readings, which each chip gives in its own units.
 *
 * @return Value that read() gives for one microtesla.
 */
float Compass::countsPerMicrotesla() const
{
#if defined(COMPASS_AUTO) && !defined(IMU_MPU9250)
    return sharedChip == SharedChip::HMC5883L ? HMC5883L_LSB_PER_UT : QMC5883L_LSB_PER_UT;
#else
    return 1.0f;
#endif
}

/**
 * @brief Updates the validity of the heading with the result of one reading.
 *
 * @details A good reading makes up for a missed one, so the isolated misses of a healthy chip never count.
 *
 * @param good True when the reading was new and not saturated.
 */
void Compass::updateValidity(bool good)
{
    if (good && badReadings > 0)
        badReadings--;
    else if (!good && badReadings < COMPASS_BAD_READINGS)
        badReadings++;

    if (badReadings == 0)
        headingValid = true;
    else if (badReadings == COMPASS_BAD_READINGS)
        headingValid = false;
}

/**
 * @brief Calculates the heading (in degrees) from the magnetometer data.
 *
 * @details Applies the spike filter, calibration offsets, tilt compensation via
 *          IMU accelerometer (when available), and Kalman filter if enabled.
 *
 * @return Heading in degrees.
 */
int Compass::getHeading()
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    const bool good = read(x, y, z);
    updateValidity(good);
    if (!good)
    {
        int headingDeg = static_cast<int>(headingSmooth * (180.0f / M_PI));
        if (headingDeg < 0)
            headingDeg += 360;
        if (headingDeg >= 360)
            headingDeg -= 360;
        return headingDeg;
    }

    x = filterX.update(x);
    y = filterY.update(y);
    z = filterZ.update(z);

    float hx = x - offX;
    float hy = y - offY;

#ifdef ENABLE_IMU
    float hz = z;
    float ax = 0.0f;
    float ay = 0.0f;
    float az = 1.0f;
    bool tiltKnown = false;

    #ifdef MPU6050
        tiltKnown = mpu.getAccel(ax, ay, az);
    #endif

    #ifdef IMU_MPU9250
        tiltKnown = IMU.readAccel(ax, ay, az);
    #endif

    // Without the accelerometer the flat heading is the best one, whatever the axis signs
    if (tiltKnown)
    {
        ax = ax * imuSigns[0];
        ay = ay * imuSigns[1];
        az = az * imuSigns[2];

        float pitch = atan2f(ay, sqrtf(ax * ax + az * az));
        float roll  = atan2f(ax, az);

        float sinPitch = sinf(pitch);
        float cosPitch = cosf(pitch);
        float sinRoll  = sinf(roll);
        float cosRoll  = cosf(roll);

        float hxc = hx * cosPitch + hz * sinPitch;
        float hyc = hx * sinRoll * sinPitch + hy * cosRoll - hz * sinRoll * cosPitch;
        hx = hxc;
        hy = hyc;
    }

    float heading = atan2f(hy, hx);
#else
    float heading = atan2f(hy, hx);
#endif

    heading += declinationAngle;
    heading = wrapToPi(heading);

    if (kalmanFilterEnabled)
    {
        heading = unwrapFromPi(heading, headingPrevious);
        headingSmooth = kalmanFilter.update(heading);
    }
    else
        headingSmooth = heading;

    headingPrevious = heading;

    int headingDeg = static_cast<int>(headingSmooth * (180.0f / M_PI));
    if (headingDeg < 0)
        headingDeg += 360;

    return headingDeg;
}

/**
 * @brief Performs compass calibration routine.
 *
 * @details Guides the user through a calibration process using the screen and touch input.
 * 			Saves the center of the turn as X and Y offsets to persistent configuration,
 * 			or keeps the previous ones when the sensor gave no valid reading or the turn was too short.
 */
void Compass::calibrate()
{
    bool cal = 1;
    float y = 0.0f;
    float x = 0.0f;
    float z = 0.0f;
    uint16_t touchX;
    uint16_t touchY;

    TFT_eSprite compassCalSprite = TFT_eSprite(&tft);

    static const lgfx::v1::GFXfont *fontSmall;
    static const lgfx::v1::GFXfont *fontLarge;

    #ifdef LARGE_SCREEN
        fontSmall = &fonts::DejaVu18;
        fontLarge = &fonts::DejaVu40;
        static const float scale = 1.0f;
    #else
        fontSmall = &fonts::DejaVu12;
        fontLarge = &fonts::DejaVu24;
        static const float scale = 0.75f;
    #endif

    compassCalSprite.createSprite(tft.width(), tft.height());
    compassCalSprite.fillScreen(TFT_BLACK);

    compassCalSprite.drawCenterString("ROTATE THE DEVICE", tft.width() >> 1, 10 * scale, fontSmall);
    compassCalSprite.drawPngFile(PSTR("/spiffs/gfx/turn.png"), (tft.width() / 2) - 50, 60 * scale);
    compassCalSprite.drawCenterString("TOUCH TO START", tft.width() >> 1, 200 * scale, fontSmall);
    compassCalSprite.drawCenterString("COMPASS CALIBRATION", tft.width() >> 1, 230 * scale, fontSmall);
    compassCalSprite.pushSprite(0,0);

    while (!tft.getTouch(&touchX, &touchY))
    {
    };
    vTaskDelay(pdMS_TO_TICKS(1000));

    unsigned long calTimeWas = millisIDF();
    CircleFit circle;
    int shownSecs = 0;

    while (cal)
    {
        if (read(x, y, z))
            circle.add(x, y);

        int secmillis = millisIDF() - calTimeWas;
        int secs = (int)((COMPASS_CAL_TIME - secmillis + 1000) / 1000);

        // Drawing all the time draws enough current to deflect the compass
        if (secs != shownSecs)
        {
            shownSecs = secs;
            compassCalSprite.setTextColor(TFT_WHITE, TFT_BLACK);
            compassCalSprite.setTextSize(3);
            compassCalSprite.setTextPadding(100);

            char timeString[12];
            snprintf(timeString, sizeof(timeString), "%d", (COMPASS_CAL_TIME - secmillis) / 1000);
            compassCalSprite.drawString(timeString, (tft.width() >> 1), 280 * scale);

            compassCalSprite.pushSprite(0,0);
        }

        if (secs == 0)
            cal = 0;

        vTaskDelay(pdMS_TO_TICKS(20));
    }

    bool calibrated = circle.getCenter(COMPASS_CAL_MIN_RADIUS * countsPerMicrotesla(), offX, offY);
    const char *result = "NO DATA";
    if (calibrated)
        result = "DONE!";
    else if (circle.hasReadings())
        result = "TURN MORE";

    compassCalSprite.setTextSize(1);
    compassCalSprite.drawCenterString(result, tft.width() >> 1, 340 * scale, fontLarge);
    compassCalSprite.drawCenterString("TOUCH TO CONTINUE.", tft.width() >> 1, 380 * scale, fontSmall);

    compassCalSprite.pushSprite(0,0);

    while (!tft.getTouch(&touchX, &touchY))
    {
    };

    compassCalSprite.deleteSprite();

    if (calibrated)
    {
        cfg.saveFloat(PKEYS::KCOMP_OFFSET_X, offX);
        cfg.saveFloat(PKEYS::KCOMP_OFFSET_Y, offY);
    }
}

/**
 * @brief Sets the magnetic declination angle for heading correction.
 *
 * @param angle Declination angle in radians.
 */
void Compass::setDeclinationAngle(float angle)
{
    declinationAngle = angle;
}

/**
 * @brief Sets the calibration offsets for the X and Y axes.
 *
 * @param offsetX X-axis offset.
 * @param offsetY Y-axis offset.
 */
void Compass::setOffsets(float offsetX, float offsetY)
{
    offX = offsetX;
    offY = offsetY;
}

/**
 * @brief Enables or disables the Kalman filter for compass heading smoothing.
 *
 * @param enabled True to enable, false to disable.
 */
void Compass::enableKalmanFilter(bool enabled)
{
    kalmanFilterEnabled = enabled;
}

/**
 * @brief Sets the Kalman filter process and measurement noise constants.
 *
 * @param processNoise Process noise covariance (0-1).
 * @param measureNoise Measurement noise covariance (0-1).
 */
void Compass::setKalmanFilterConst(float processNoise, float measureNoise)
{
    kalmanFilter.setConstants(processNoise, measureNoise);
}

#ifdef ENABLE_IMU
/**
 * @brief Sets the sign of each accelerometer axis for the tilt compensation.
 *
 * @details A value that is not valid is replaced by the one of the board. Z cannot be 0: there is no heading without it.
 *
 * @param signX Sign of the X axis: -1, 1, or 0 to ignore its tilt.
 * @param signY Sign of the Y axis: -1, 1, or 0 to ignore its tilt.
 * @param signZ Sign of the Z axis: -1 or 1.
 */
void Compass::setImuAxisSigns(int signX, int signY, int signZ)
{
    imuSigns[0] = (signX >= -1 && signX <= 1) ? signX : IMU_ACCEL_X_SIGN;
    imuSigns[1] = (signY >= -1 && signY <= 1) ? signY : IMU_ACCEL_Y_SIGN;
    imuSigns[2] = (signZ == -1 || signZ == 1) ? signZ : IMU_ACCEL_Z_SIGN;
}
#endif

/**
 * @brief Wraps an angle to the range [-pi, pi].
 *
 * @param angle Angle in radians.
 * @return Wrapped angle in radians.
 */
float Compass::wrapToPi(float angle)
{
    while (angle < -M_PI)
        angle += 2 * M_PI;
    while (angle > M_PI)
        angle -= 2 * M_PI;
    return angle;
}

/**
 * @brief Unwraps an angle to avoid discontinuity across the [-pi, pi] boundary.
 *
 * @param angle Current angle in radians.
 * @param previousAngle Previous angle in radians.
 * @return Unwrapped angle in radians.
 */
float Compass::unwrapFromPi(float angle, float previousAngle)
{
    float delta = angle - previousAngle;
    if (delta > M_PI)
        angle -= 2 * M_PI;
    else if (delta < -M_PI)
        angle += 2 * M_PI;
    return angle;
}
