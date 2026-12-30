/**
 * @file gps.cpp
 * @author Jordi Gauchía (jgauchia@jgauchia.com)
 * @brief  GPS definition and functions
 * @version 0.4.0
 * @date 2026-12
 */

#include "gps.hpp"
#include "../../include/hal.hpp"
#include "lvgl.h"
#include "../lvgl/src/lvglSubjects.hpp"
#include "widgets.hpp"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esp_timer.h"
#include "driver/gpio.h"
#include <SolarCalculator.h>
#include <time.h>
#include "gpsMath.hpp"
#include <cmath>

extern RTC_DATA_ATTR time_t rtcSavedTime;
extern RTC_DATA_ATTR bool   rtcTimeValid;

/**
 * @brief Measure pulse width on a GPIO pin (ESP-IDF native)
 *
 * @param pin GPIO pin number
 * @param state State to measure (0=LOW, 1=HIGH)
 * @param timeout Timeout in microseconds
 * @return Pulse width in microseconds, or 0 if timeout
 */
static unsigned long pulseIn_idf(int pin, int state, unsigned long timeout)
{
    gpio_num_t gpio = (gpio_num_t)pin;
    int64_t start = esp_timer_get_time();
    int64_t timeout_us = timeout;

    // Wait for any previous pulse to end
    while (gpio_get_level(gpio) == state)
    {
        if ((esp_timer_get_time() - start) > timeout_us)
            return 0;
    }

    // Wait for pulse to start
    while (gpio_get_level(gpio) != state)
    {
        if ((esp_timer_get_time() - start) > timeout_us)
            return 0;
    }
    int64_t pulseStart = esp_timer_get_time();

    // Wait for pulse to end
    while (gpio_get_level(gpio) == state)
    {
        if ((esp_timer_get_time() - start) > timeout_us)
            return 0;
    }

    return (unsigned long)(esp_timer_get_time() - pulseStart);
}

uint8_t GPS_TX = GPS_TX_DEFAULT;
uint8_t GPS_RX = GPS_RX_DEFAULT;

bool setTime = true;        	   /**< Indicates if the system time should be set from GPS. */
bool isGpsFixed = false;           /**< Indicates whether a valid GPS fix has been acquired. */
long gpsBaudDetected = 0;   	   /**< Detected GPS baud rate. */
bool nmea_output_enable = false;   /**< Enables or disables NMEA output. */
gps_fix fix;             	       /**< Latest parsed GPS fix data. */
NMEAGPS GPS;              	       /**< NMEAGPS parser instance. */
Gps gps;                           /**< Global GPS instance */

static const char* TAG = "GPS";

/**
 * @brief Default constructor for Gps class.
 *
 */
Gps::Gps()
{
    memset(&gpsData, 0, sizeof(GPSDATA));
    memset(&satTracker, 0, sizeof(satTracker));
}

/**
 * @brief Build a $PCAS03 command string with adaptive sentence rates.
 *
 * @details At 9600 baud the link cannot carry the full sentence set (GGA + GSA*3 +
 * 			GSV*3 + RMC, ~595 bytes with fix) faster than ~1Hz. To keep position
 * 			(GGA/RMC) fluid at the selected rate while still delivering DOP and the
 * 			satellite constellation, GSA and GSV are decimated to roughly 1Hz by
 * 			emitting them once every N fixes, where N equals the rate in Hz. The NMEA
 * 			checksum is computed over the payload and appended.
 *
 * @param out     Output buffer for the full "$PCAS03,...*CC\r\n" string.
 * @param outSize Size of the output buffer.
 * @param rateIdx Update rate index into GPS_RATE_HZ.
 */
void buildPcas03(char *out, size_t outSize, uint8_t rateIdx)
{
    uint8_t n = GPS_RATE_HZ[rateIdx];

    char payload[40];
    snprintf(payload, sizeof(payload), "PCAS03,1,0,%u,%u,1,0,0,0,0,0,0", n, n);

    uint8_t crc = 0;
    for (const char *p = payload; *p; ++p)
        crc ^= (uint8_t)*p;

    snprintf(out, outSize, "$%s*%02X\r\n", payload, crc);
}

/**
 * @brief Init GPS and custom NMEA parsing.
 *
 * @details Initializes the GPS port with the appropriate baud rate and buffer size.
 * 			If a specific baud rate is not set (gpsBaud != GPS_BAUD_AUTO), it uses the predefined baud rate array.
 *			Otherwise, it probes the supported rates and opens the first one that delivers
 *			valid NMEA, so a silent module at boot never leaves the port closed.
 */
void Gps::init()
{
    if (rtcTimeValid && rtcSavedTime > 0)
    {
        struct timeval tv = { .tv_sec = rtcSavedTime, .tv_usec = 0 };
        settimeofday(&tv, NULL);
        setTime = true;
        rtcTimeValid = false;
        ESP_LOGI("GPS", "Time restored from RTC: %lld", (long long)rtcSavedTime);
    }

    gpsPort.setRxBufferSize(2048);

    if (gpsBaud != GPS_BAUD_AUTO)
        gpsPort.begin(GPS_BAUD[gpsBaud], SERIAL_8N1, GPS_RX, GPS_TX);
    else
        openAutoBaud();

    #ifdef AT6558D_GPS
        // FACTORY RESET
        // gpsPort.println("$PCAS10,3*1F\r\n");
        // gpsPort.flush();
        // delay(100);

        // GPS
        // gpsPort.println("$PCAS04,1*18\r\n")

        // GPS+GLONASS
        // gpsPort.println("$PCAS04,5*1C\r\n");

        // GPS+BDS+GLONASS
        gpsPort.println("$PCAS04,7*1E\r\n");
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(100));

        // Update Rate
        gpsPort.println(GPS_RATE_PCAS[gpsUpdate]);
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(100));

        // Active sentences: GGA + RMC at full rate, GSA + GSV decimated to ~1Hz
        // (disable GLL, VTG, ZDA, TXT). Keeps the 9600 link within budget at >1Hz.
        char pcas03[40];
        buildPcas03(pcas03, sizeof(pcas03), gpsUpdate);
        gpsPort.println(pcas03);
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(100));

        // Set NMEA 4.1
        gpsPort.println("$PCAS05,2*1A\r\n");
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(100));

        // Save config to flash
        gpsPort.println("$PCAS00*01\r\n");
        gpsPort.flush();
        vTaskDelay(pdMS_TO_TICKS(200));
    #endif
}

/**
 * @brief Return latitude from GPS or system environment pre-built variable.
 *
 * @details Returns the current latitude using the GPS fix if available, otherwise uses the system configuration
 * 			or a predefined default value. Returns 0.0 if latitude is not defined.
 *
 * @return Latitude value or 0.0 if not defined.
 */
float Gps::getLat()
{
    if (fix.valid.location)
        return fix.latitude();
    else if (cfg.getFloat(PKEYS::KLAT_DFL, 0.0f) != 0.0f)
        return cfg.getFloat(PKEYS::KLAT_DFL, 0.0f);
    else
    {
        #ifdef DEFAULT_LAT
            return DEFAULT_LAT;
        #else
            return 0.0f;
        #endif
    }
}

/**
 * @brief Return longitude from GPS or system environment pre-built variable.
 *
 * @details Returns the current longitude using the GPS fix if available, otherwise uses the system configuration
 * 			or a predefined default value. Returns 0.0 if longitude is not defined.
 *
 * @return Longitude value or 0.0 if not defined.
 */
float Gps::getLon()
{
    if (fix.valid.location)
        return fix.longitude();
    else if (cfg.getFloat(PKEYS::KLON_DFL, 0.0f) != 0.0f)
        return cfg.getFloat(PKEYS::KLON_DFL, 0.0f);
    else
    {
        #ifdef DEFAULT_LON
            return DEFAULT_LON;
        #else
            return 0.0f;
        #endif
    }
}

/**
 * @brief Get GPS parsed data.
 *
 * @details Updates the GPS data structure with the latest parsed values from the GPS fix.
 * 			Handles fix status, satellite information, time/date updates, position, altitude, speed,
 * 			heading, dilution of precision values, and updates satellite tracker positions and status.
 */
void Gps::getGPSData()
{
    // GPS Fix
    if (fix.status != gps_fix::STATUS_NONE)
        isGpsFixed = true;

    // GPS Not fixed
    if (fix.status == gps_fix::STATUS_NONE)
        isGpsFixed = false;

    // Satellite Count
    gpsData.satellites = fix.satellites;

    // Fix Mode
    gpsData.fixMode = fix.status;

    // Latitude and Longitude: before the time block, calculateSun() needs the position of this fix
    if (fix.valid.location)
    {
        gpsData.latitude = getLat();
        gpsData.longitude = getLon();
    }
    gpsData.fixed = fix.valid.location && fix.status >= gps_fix::STATUS_STD;

    // Time and Date
    if (fix.valid.time && fix.valid.date)
    {
        static uint8_t lastSunDay = 0xFF;
        static bool sunFromGps = false; // Sun times already calculated with a GPS position
        if (!setTime)
        {
            ESP_LOGV(TAG, "Get date, time, Sunrise and Sunset");
            String TZ = cfg.isKey(CONFKEYS::KDEF_TZ) ? cfg.getString(CONFKEYS::KDEF_TZ, "") : "UTC";
            setLocalTime(fix.dateTime, getPosixTZ(TZ.c_str()));
            calculateSun();
            sunFromGps = fix.valid.location;
            lastSunDay = fix.dateTime.date;
            setTime = true;
            // timeout 0: gpsTask (core 0) never waits on the GUI task (core 1).
            lvglSetSubjectInt(&subject_sunrise, lv_subject_get_int(&subject_sunrise) + 1, 0);
        }
        else if (fix.dateTime.date != lastSunDay || (fix.valid.location && !sunFromGps))
        {
            calculateSun();
            sunFromGps = sunFromGps || fix.valid.location;
            lastSunDay = fix.dateTime.date;
            lvglSetSubjectInt(&subject_sunrise, lv_subject_get_int(&subject_sunrise) + 1, 0);
        }
    }

    // Altitude
    if (fix.valid.altitude)
        gpsData.altitude = fix.alt.whole;

    // Speed
    if (fix.valid.speed)
        gpsData.speed = (uint16_t)fix.speed_kph();

    // Heading
    if (fix.valid.heading)
        gpsData.heading = (uint16_t)fix.heading();

    // HDOP , PDOP , VDOP
    if (fix.valid.hdop)
        gpsData.hdop = fix.hdop / 1000.0f;
    if (fix.valid.pdop)
        gpsData.pdop = fix.pdop / 1000.0f;
    if (fix.valid.vdop)
        gpsData.vdop = fix.vdop / 1000.0f;

    // Satellite info: GSV may be decimated (emitted at ~1Hz while GGA/RMC run
    // at the full rate), so cycles without GSV report sat_count == 0. Keep the
    // last known constellation in those cycles instead of clearing it, so the
    // SNR bars and sky radar stay populated between GSV updates.
    if (GPS.sat_count > 0)
    {
        gpsData.satInView = (uint8_t)GPS.sat_count;
        for (uint8_t i = 0; i < gpsData.satInView; i++)
        {
            satTracker[i].satNum = (uint8_t)GPS.satellites[i].id;
            satTracker[i].elev = (uint8_t)GPS.satellites[i].elevation;
            satTracker[i].azim = (uint16_t)GPS.satellites[i].azimuth;
            // Without a signal NeoGPS keeps the one of the satellite that was in this place
            satTracker[i].snr = GPS.satellites[i].tracked ? (uint8_t)GPS.satellites[i].snr : 0;
            satTracker[i].active = GPS.satellites[i].tracked;
            strncpy(satTracker[i].talker_id, GPS.satellites[i].talker_id, 3);

            // Clamp elevation between 0 and 90 degrees
            int8_t clampedElev = std::max((int8_t)0, std::min((int8_t)90, (int8_t)satTracker[i].elev));
            int H = canvasRadius * (90 - clampedElev) / 90;

            float azimRad = DEG2RAD((float)satTracker[i].azim);
            float sinAzim = lutInit ? sinLUT(azimRad) : sinf(azimRad);
            float cosAzim = lutInit ? cosLUT(azimRad) : cosf(azimRad);

            satTracker[i].posX = canvasCenter_X + H * sinAzim;
            satTracker[i].posY = canvasCenter_Y - H * cosAzim;
        }
    }

    publishSnapshot();
}

/**
 * @brief Publish a coherent snapshot of the shared position fields.
 *
 * @details Copies {latitude, longitude, heading, speed} from gpsData into the
 *          snapshot under a spinlock so cross-core consumers never observe a
 *          half-written pair (e.g. new latitude with stale longitude). Called by
 *          the producers (real fix in getGPSData, simulation in simFakeGPS) right
 *          after they finish updating gpsData.
 */
void Gps::publishSnapshot()
{
    taskENTER_CRITICAL(&snapshotMux);
    snapshot.latitude  = gpsData.latitude;
    snapshot.longitude = gpsData.longitude;
    snapshot.heading   = gpsData.heading;
    snapshot.speed     = gpsData.speed;
    snapshot.fixed     = gpsData.fixed;
    taskEXIT_CRITICAL(&snapshotMux);
}

/**
 * @brief Read a coherent snapshot of the shared position fields.
 *
 * @details Returns an atomic copy of {latitude, longitude, heading, speed} taken
 *          under the spinlock. Consumers on any core work on the returned local
 *          copy instead of reading gpsData directly.
 *
 * @return Coherent copy of the current position fields.
 */
Gps::GpsSnapshot Gps::getSnapshot()
{
    GpsSnapshot copy;
    taskENTER_CRITICAL(&snapshotMux);
    copy = snapshot;
    taskEXIT_CRITICAL(&snapshotMux);
    return copy;
}

/**
 * @brief Detect the baud rate of the incoming GPS signal on a given RX pin.
 *
 * @details Measures the duration of low pulses on the RX line to estimate the baud rate of the connected GPS device.
 * 			Returns the shortest measured pulse width as the likely bit duration.
 *
 * @param rxPin The GPIO pin number used for receiving GPS data.
 * @return long The estimated baud rate (bit duration in microseconds).
 */
long Gps::detectRate(int rxPin)
{
    long rate = 10000;
    long x = 2000;
    gpio_set_direction((gpio_num_t)rxPin, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)rxPin, GPIO_PULLUP_ONLY);

    for (int i = 0; i < 5; i++)
    {
        x = pulseIn_idf(rxPin, 0, 125000); // measure the next zero bit width
        if (x < 1)
            continue;
        rate = x < rate ? x : rate;
    }
    return rate;
}

/**
 * @brief Detect GPS Baudrate.
 *
 * @details Measures the pulse width on the GPS RX pin multiple times to estimate the baud rate.
 * 			Maps the measured pulse width to the nearest standard baud rate value.
 *
 * @return long Detected baud rate, or 0 if detection failed.
 */
long Gps::autoBaud()
{
    long rate = detectRate(GPS_RX) + detectRate(GPS_RX) + detectRate(GPS_RX);
    rate = rate / 3;
    long baud = 0;
    /*
        Time	Baud Rate
        3333µs (3.3ms)300
        833µs 	1200
        416µs 	2400
        208µs 	4800
        104µs 	9600
        69µs 	14400
        52µs 	19200
        34µs 	28800
        26µs 	38400
        17.3µs 	57600
        8µs 	115200
        Megas min is about 10uS? so there may be some inaccuracy
    */
    if (rate < 12)
        baud = 115200;
    else if (rate < 20)
        baud = 57600;
    else if (rate < 30)
        baud = 38400;
    else if (rate < 40)
        baud = 28800;
    else if (rate < 60)
        baud = 19200;
    else if (rate < 80)
        baud = 14400;
    else if (rate < 150)
        baud = 9600;
    else if (rate < 300)
        baud = 4800;
    else if (rate < 600)
        baud = 2400;
    else if (rate < 1200)
        baud = 1200;
    else
        baud = 0;

    return baud;
}

/**
 * @brief Reopen the GPS port at a fixed baud rate.
 *
 * @details Resets the port and opens it again with the full receive buffer at the
 * 			requested rate.
 *
 * @param baud Baud rate to open the port with.
 */
void Gps::openPort(unsigned long baud)
{
    gpsPort.end();
    vTaskDelay(pdMS_TO_TICKS(100));
    gpsPort.setRxBufferSize(2048);
    gpsPort.begin(baud, SERIAL_8N1, GPS_RX, GPS_TX);
}

/**
 * @brief Wait for a complete NMEA sentence on the open port.
 *
 * @details Drains whatever arrives and succeeds only on a well-formed line: a '$',
 * 			at least eight printable characters, and a carriage return or line feed.
 * 			At a wrong baud rate the bytes are random, where that shape is far too
 * 			unlikely to appear, so it reliably tells a good rate from a bad one. The
 * 			window must span more than one burst: at 1 Hz the module talks for ~250 ms
 * 			and then stays quiet until the next second.
 *
 * @param timeoutMs Time to wait for the sentence, in milliseconds.
 * @return true if a complete sentence arrived within the timeout.
 */
bool Gps::receivesNmea(uint16_t timeoutMs)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeoutMs * 1000;
    uint8_t sentenceLen = 0;

    while (esp_timer_get_time() < deadline)
    {
        while (gpsPort.available())
        {
            char c = (char)gpsPort.read();
            if (c == '$')
                sentenceLen = 1;
            else if (sentenceLen == 0)
                continue;
            else if (c >= 0x20 && c <= 0x7E)
                sentenceLen++;
            else if ((c == '\r' || c == '\n') && sentenceLen > 8)
                return true;
            else
                sentenceLen = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return false;
}

/**
 * @brief Open the GPS port at the first baud rate that delivers valid NMEA.
 *
 * @details Probes every rate in GPS_BAUD[] until one delivers a complete NMEA
 * 			sentence. The pulse measurement from autoBaud() is kept only as a first
 * 			candidate, and only when it matches a supported rate: it often lands on a
 * 			rate this module cannot use. The port is always left open: if no rate is
 * 			confirmed it stays at the last candidate, so the NMEA dump shows the
 * 			mismatch instead of going silent.
 *
 * @return Baud rate confirmed by a valid sentence, or 0 if none responded.
 */
long Gps::openAutoBaud()
{
    long measured = autoBaud();
    long hint = 0;

    for (uint8_t i = 0; GPS_BAUD[i] != 0; i++)
        if (GPS_BAUD[i] == (unsigned long)measured)
            hint = measured;

    if (hint != 0)
    {
        openPort(hint);
        if (receivesNmea(GPS_PROBE_MS))
        {
            gpsBaudDetected = hint;
            return hint;
        }
    }

    for (uint8_t i = 0; GPS_BAUD[i] != 0; i++)
    {
        if (GPS_BAUD[i] == (unsigned long)hint)
            continue;
        openPort(GPS_BAUD[i]);
        if (receivesNmea(GPS_PROBE_MS))
        {
            gpsBaudDetected = GPS_BAUD[i];
            return GPS_BAUD[i];
        }
    }

    gpsBaudDetected = 0;
    return 0;
}

/**
 * @brief Set system local time from GPS time and timezone.
 *
 * @details Converts the provided GPS time to a struct tm, sets the system time, applies the timezone,
 * 			and logs both the local and UTC time.
 *
 * @param gpsTime The GPS time (NeoGPS::time_t) to set as system time.
 * @param tz The timezone string (POSIX TZ format).
 */
void Gps::setLocalTime(NeoGPS::time_t gpsTime, const char* tz)
{
    struct tm timeinfo;
    timeinfo.tm_year = (2000 + gpsTime.year) - 1900;
    timeinfo.tm_mon = gpsTime.month - 1;
    timeinfo.tm_mday = gpsTime.date;
    timeinfo.tm_hour = gpsTime.hours;
    timeinfo.tm_min = gpsTime.minutes;
    timeinfo.tm_sec = gpsTime.seconds;
    struct timeval now = { .tv_sec = mktime(&timeinfo) };
    settimeofday(&now, NULL);

    setenv("TZ",tz,1);
    tzset();

    time_t tLocal = time(NULL);
    time_t tUTC = time(NULL);
    struct tm local_tm;
    struct tm UTC_tm;
    struct tm *tmLocal = localtime_r(&tLocal, &local_tm);
    struct tm *tmUTC = gmtime_r(&tUTC, &UTC_tm);

    char buffer[100];
    strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S %Z", tmLocal);
    ESP_LOGI(TAG, "Current local time: %s",buffer);
    strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S %Z", tmUTC);
    ESP_LOGI(TAG, "Current UTC time: %s", buffer);
}

/**
 * @brief Simulates a GPS signal over a preloaded track.
 *
 * @details Moves a virtual position along the track by interpolating within the current segment,
 *          advancing the covered distance per refresh according to the requested speed. Heading
 *          follows the current segment direction. Track gaps (segment cuts) are stepped over
 *          without being traversed, so density of trackpoints does not affect smoothness.
 *
 * @param trackData Vector of wayPoints representing the preloaded GPX track.
 * @param speed Simulated speed in km/h to assign to the GPS data.
 * @param refresh Simulation update rate refresh in ms
 */
void Gps::simFakeGPS(const TrackVector& trackData, uint16_t speed, uint16_t refresh)
{
    if (millisIDF() - lastSimulationTime > refresh)
    {
        lastSimulationTime = millisIDF();

        if (simulationIndex < (int)trackData.size() - 1)
        {
            const float maxSegmentDist = SIM_MAX_SEGMENT_DIST; // Track gap above this is a cut, not travelled

            // Distance to advance this refresh: speed (km/h) over the elapsed refresh window
            float stepDist = (speed * 1000.0f / 3600.0f) * (refresh / 1000.0f);
            segmentProgress += stepDist;

            // Walk forward over segments consuming the covered distance, interpolating inside
            while (simulationIndex < (int)trackData.size() - 1)
            {
                int nextIndex = simulationIndex + 1;
                float segLen = calcDist(trackData[simulationIndex].lat, trackData[simulationIndex].lon,
                                        trackData[nextIndex].lat, trackData[nextIndex].lon);

                // Coincident points: collapse with no travel
                if (segLen < 0.1f)
                {
                    simulationIndex = nextIndex;
                    continue;
                }

                // Track cut (segment gap): jump to next point without traversing the gap
                if (segLen > maxSegmentDist)
                {
                    simulationIndex = nextIndex;
                    segmentProgress = 0.0f;
                    continue;
                }

                // Still inside the current segment: interpolate and stop
                if (segmentProgress < segLen)
                    break;

                // Segment fully covered: move on, keep the remainder for the next one
                segmentProgress -= segLen;
                simulationIndex = nextIndex;
            }

            // --- Interpolated position along the current segment ---
            int nextIndex = min(simulationIndex + 1, (int)trackData.size() - 1);
            float segLen = calcDist(trackData[simulationIndex].lat, trackData[simulationIndex].lon,
                                    trackData[nextIndex].lat, trackData[nextIndex].lon);
            float t = (segLen > 0.1f) ? (segmentProgress / segLen) : 0.0f;
            if (t > 1.0f) t = 1.0f;

            smoothedLat = trackData[simulationIndex].lat +
                          t * (trackData[nextIndex].lat - trackData[simulationIndex].lat);
            smoothedLon = trackData[simulationIndex].lon +
                          t * (trackData[nextIndex].lon - trackData[simulationIndex].lon);

            // --- Heading follows the current segment direction (smoothed) ---
            if (nextIndex != simulationIndex)
            {
                float targetHeading = calcCourse(trackData[simulationIndex].lat, trackData[simulationIndex].lon,
                                                 trackData[nextIndex].lat, trackData[nextIndex].lon);
                float headingDiff = calcAngleDiff(targetHeading, filteredHeading);
                filteredHeading += headAlpha * headingDiff;

                if (filteredHeading < 0.0f)
                    filteredHeading += 360.0f;
                if (filteredHeading >= 360.0f)
                    filteredHeading -= 360.0f;
            }

            // --- Final output ---
            gpsData.latitude = smoothedLat;
            gpsData.longitude = smoothedLon;
            gpsData.heading = filteredHeading;
            gpsData.speed = speed;
        }
        else
        {
            gpsData.latitude  = trackData.back().lat;
            gpsData.longitude = trackData.back().lon;
            gpsData.speed     = 0;
        }

        publishSnapshot();
    }
}

/**
 * @brief Writes a sun event as local time (HH:MM), using the system time zone.
 *
 * @param utcMidnight 0h UTC of the day of the event, in Unix time.
 * @param utcHours Hours from utcMidnight. It can be negative or above 24, and NaN if the event does not happen.
 * @param out Output buffer.
 * @param outSize Size of the output buffer.
 */
static void formatSunTime(time_t utcMidnight, double utcHours, char *out, size_t outSize)
{
    if (std::isnan(utcHours))
    {
        snprintf(out, outSize, "--:--");
        return;
    }

    time_t eventTime = utcMidnight + (time_t)lround(utcHours * 60.0) * 60;
    struct tm localEvent;
    localtime_r(&eventTime, &localEvent);
    strftime(out, outSize, "%H:%M", &localEvent);
}

/**
 * @brief Calculate Sunrise and Sunset based on current GPS position and date.
 *
 * @details The times are stored as local time. "--:--" means that the sun does not rise or set that day.
 */
void calculateSun()
{
    constexpr double UNIX_EPOCH_JD = 2440587.5; // Julian day of 1970-01-01 at 0h UTC
    const JulianDay day(2000 + fix.dateTime.year, fix.dateTime.month, fix.dateTime.date);
    const time_t utcMidnight = (time_t)((day.JD - UNIX_EPOCH_JD) * 86400.0);
    double transit;
    double sunrise;
    double sunset;
    calcSunriseSunset(day,
                        gps.gpsData.latitude,
                        gps.gpsData.longitude,
                        transit,
                        sunrise,
                        sunset);
    formatSunTime(utcMidnight, sunrise, gps.gpsData.sunriseHour, sizeof(gps.gpsData.sunriseHour));
    formatSunTime(utcMidnight, sunset, gps.gpsData.sunsetHour, sizeof(gps.gpsData.sunsetHour));
    ESP_LOGI(TAG, "Sunrise: %s", gps.gpsData.sunriseHour);
    ESP_LOGI(TAG, "Sunset: %s", gps.gpsData.sunsetHour);
}
