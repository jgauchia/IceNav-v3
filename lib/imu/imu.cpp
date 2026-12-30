/**
 * @file imu.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  IMU definition and functions - Native ESP-IDF driver
 * @version 0.4.0
 * @date 2026-12
 */

#include "imu.hpp"

#ifdef MPU6050

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>

static const char* TAG = "IMU";

MPU6050_Driver mpu = MPU6050_Driver();

/**
 * @brief Constructs MPU6050 driver with default configuration.
 *
 * @details Initializes with default I2C address 0x68 and default scale factors
 *          for ±2g accelerometer and ±250°/s gyroscope ranges.
 */
MPU6050_Driver::MPU6050_Driver()
    : I2CDriverBase(MPU6050_ADDRESS), accelScale(16384.0f), gyroScale(131.0f) {}

/**
 * @brief Initializes the MPU6050 sensor.
 *
 * @details Verifies device identity via WHO_AM_I register, wakes sensor from sleep,
 *          and configures default accelerometer (±2g) and gyroscope (±250°/s) ranges.
 *
 * @param addr I2C address (default 0x68).
 * @return true if initialization successful, false otherwise.
 */
bool MPU6050_Driver::begin(uint8_t addr)
{
    i2cAddr = addr;

    uint8_t whoAmI = read8(0x75);
    if (whoAmI != 0x68)
        return false;

    write8(0x6B, 0x00);
    vTaskDelay(pdMS_TO_TICKS(100));

    setAccelRange(0);
    setGyroRange(0);

    return true;
}

#ifdef TOUCH_CAPACITIVE
/**
 * @brief Initializes the MPU6050 sensor over an I2C bus already owned by LovyanGFX.
 *
 * @details For boards where the touch panel is I2C (TOUCH_CAPACITIVE), shares
 *          the bus already brought up for the touch controller instead of
 *          opening a second bus — the new i2c_master driver forbids a second
 *          owner of the same port. Same bring-up sequence as begin().
 *
 * @param i2cPort I2C port already initialized by LovyanGFX (touch bus).
 * @param addr    I2C address (default 0x68).
 * @return true if initialization successful, false otherwise.
 */
bool MPU6050_Driver::beginShared(int i2cPort, uint8_t addr)
{
    I2CDriverBase::beginShared(i2cPort);
    i2cAddr = addr;

    uint8_t whoAmI = read8(0x75);
    if (whoAmI != 0x68)
        return false;

    write8(0x6B, 0x00);
    vTaskDelay(pdMS_TO_TICKS(100));

    setAccelRange(0);
    setGyroRange(0);

    return true;
}
#endif

/**
 * @brief Sets the accelerometer full-scale range.
 *
 * @details Updates ACCEL_CONFIG register and internal scale factor.
 *
 * @param range 0=±2g, 1=±4g, 2=±8g, 3=±16g.
 */
void MPU6050_Driver::setAccelRange(uint8_t range)
{
    write8(0x1C, range << 3);
    switch (range)
    {
        case 0: 
            accelScale = 16384.0f; 
            break;
        case 1: 
            accelScale = 8192.0f; 
            break;
        case 2: 
            accelScale = 4096.0f; 
            break;
        case 3: 
            accelScale = 2048.0f; 
            break;
    }
}

/**
 * @brief Sets the gyroscope full-scale range.
 *
 * @details Updates GYRO_CONFIG register and internal scale factor.
 *
 * @param range 0=±250°/s, 1=±500°/s, 2=±1000°/s, 3=±2000°/s.
 */
void MPU6050_Driver::setGyroRange(uint8_t range)
{
    write8(0x1B, range << 3);
    switch (range)
    {
        case 0: 
            gyroScale = 131.0f;
            break;
        case 1: 
            gyroScale = 65.5f; 
            break;
        case 2: 
            gyroScale = 32.8f; 
            break;
        case 3: 
            gyroScale = 16.4f; 
            break;
    }
}

/**
 * @brief Reads accelerometer data.
 *
 * @details Reads the three axes in a single I2C transaction and converts to g units
 *          using current scale factor.
 *
 * @param x Reference for X-axis acceleration in g.
 * @param y Reference for Y-axis acceleration in g.
 * @param z Reference for Z-axis acceleration in g.
 * @return False when the read failed or all the axes are 0, which gravity makes impossible.
 */
bool MPU6050_Driver::getAccel(float &x, float &y, float &z)
{
    uint8_t buffer[6];
    if (!readBytes(0x3B, buffer, 6))
        return false;

    x = (int16_t)((buffer[0] << 8) | buffer[1]) / accelScale;
    y = (int16_t)((buffer[2] << 8) | buffer[3]) / accelScale;
    z = (int16_t)((buffer[4] << 8) | buffer[5]) / accelScale;
    return x != 0.0f || y != 0.0f || z != 0.0f;
}

/**
 * @brief Reads all sensor data in a single I2C transaction.
 *
 * @details Performs burst read of 14 bytes starting from ACCEL_XOUT_H register,
 *          which includes accelerometer, temperature, and gyroscope data.
 *          More efficient than reading each sensor separately.
 *
 * @param ax Reference for X-axis acceleration in g.
 * @param ay Reference for Y-axis acceleration in g.
 * @param az Reference for Z-axis acceleration in g.
 * @param gx Reference for X-axis angular velocity in °/s.
 * @param gy Reference for Y-axis angular velocity in °/s.
 * @param gz Reference for Z-axis angular velocity in °/s.
 * @param temp Reference for temperature in °C.
 * @return False when the read failed; the references are left untouched.
 */
bool MPU6050_Driver::readAll(float &ax, float &ay, float &az,
                              float &gx, float &gy, float &gz, float &temp)
{
    uint8_t buffer[14];
    if (!readBytes(0x3B, buffer, 14))
        return false;

    ax = (int16_t)((buffer[0] << 8) | buffer[1]) / accelScale;
    ay = (int16_t)((buffer[2] << 8) | buffer[3]) / accelScale;
    az = (int16_t)((buffer[4] << 8) | buffer[5]) / accelScale;
    int16_t rawTemp = (buffer[6] << 8) | buffer[7];
    temp = (rawTemp / 340.0f) + 36.53f;
    gx = (int16_t)((buffer[8] << 8) | buffer[9]) / gyroScale;
    gy = (int16_t)((buffer[10] << 8) | buffer[11]) / gyroScale;
    gz = (int16_t)((buffer[12] << 8) | buffer[13]) / gyroScale;
    return true;
}

/**
 * @brief Initializes the IMU sensor.
 *
 * @details Calls mpu.begin() to initialize hardware and logs result.
 */
void initIMU()
{
    if (!mpu.begin())
    {
        ESP_LOGE(TAG, "Failed to init IMU");
        return;
    }

    ESP_LOGI(TAG, "IMU init OK");
}

#endif
