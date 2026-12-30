![Static Badge](https://img.shields.io/badge/PlatformIO-PlatformIO?logo=platformio&labelColor=auto&color=white)
[![master](https://img.shields.io/github/actions/workflow/status/jgauchia/IceNav-v3/platformio.yml?label=master)](https://github.com/jgauchia/IceNav-v3/actions/workflows/platformio.yml) [![devel](https://img.shields.io/github/actions/workflow/status/jgauchia/IceNav-v3/devel.yml?label=devel)](https://github.com/jgauchia/IceNav-v3/actions/workflows/devel.yml) ![ViewCount](https://views.whatilearened.today/views/github/jgauchia/IceNav-v3.svg)

<div align="center">
<img src="images/icenav_logo.png" alt="IceNav logo">
<h3>ESP32 Based GPS Navigator (LVGL - LovyanGFX).</h3>
<img src="images/concept_design.jpg" alt="IceNav concept design" width="342">
<br>
<em>Conceptual design — not final hardware.<br></em>
<br>
</div>

* Note: Under development (experimental features under devel branch)
* Recommended to use an ESP32-S3 or ESP32-P4 with PSRAM and a screen with a parallel bus for optimal performance, although SPI screens also yield good results.

<div align="center">
  Don't forget to star ⭐️ this repository
  <br>
  <a href="https://www.buymeacoffee.com/jgauchia" target="_blank" title="buymeacoffee"><img src="https://iili.io/JIYMmUN.gif" alt="buymeacoffee-animated-badge" width="160"></a>
</div>

## Features

* **Offline maps** read from the SD card, in three formats: rendered tiles (large files), vector maps (small files) and PMTiles basemaps (one archive per zoom level). Vector maps and PMTiles also have a 3D view.
* **Offline routes** to a waypoint on foot, by bike or by car, calculated on the device and recalculated if you leave them.
* **Tracks**: record your activity as GPX with auto-pause, or follow a GPX file with its climb profile.
* **Waypoints**: add them at your position or by marking a place on the map, edit, delete and navigate to them.
* **Compass, satellite and sensor screens**, depending on the modules of your board.
* **Web file server** and **CLI** to manage the files and the settings without taking the SD card out.
* **Crash reports** saved to the SD card.

## Screenshots

|<img src="images/dev/splash2.png">|<img src="images/dev/compass.png">|<img src="images/dev/mapnav.png">|<img src="images/dev/satelliteinfo.png">|
|:-:|:-:|:-:|:-:|

<details><summary>See more...</summary>
  
|<img src="images/dev/splash.png">|<img src="images/dev/searchsat.jpg">|<img src="images/dev/compass.png">|<img src="images/dev/options.png">|<img src="images/dev/wptopt.png">|
|:-:|:-:|:-:|:-:|:-:|
| Splash Screen | Search Satellite | Compass[^5] | Main Options | Waypoint/Track Options |

|<img src="images/dev/rendermap.png">|<img src="images/dev/vectormap.png">|<img src="images/dev/navscreen.png">|<img src="images/dev/navscreen2.png">|<img src="images/dev/satelliteinfo.png">|
|:-:|:-:|:-:|:-:|:-:|
| Rendered Map | Vectorized Map | Navigation Screen | Navigation Screen | Satellite Info |

|<img src="images/dev/nmeadebug.png">|<img src="images/dev/addwpt_n.jpg">|<img src="images/dev/wptlist.jpg">|<img src="images/dev/tracklist.png">|<img src="images/dev/3dMap.png">|
|:-:|:-:|:-:|:-:|:-:|
| NMEA Debug | Add Waypoint | Waypoint List | Track List | 3D Map view |

|<img src="images/dev/gpslogger1.png">|<img src="images/dev/gpslogger2.png">|<img src="images/dev/climb.png">|
|:-:|:-:|:-:|
| GPS Logger | GPS Logger | Climb Analyzer |

|<img src="images/dev/settings.png">|<img src="images/dev/compasscal.jpg">|<img src="images/dev/touchcal.jpg">|<img src="images/dev/mapsettings.png">|
|:-:|:-:|:-:|:-:|
| Settings | Compass Calibration | Touch Calibration | Map Settings |

|<img src="images/dev/devicesettings.png" width="320">|<img src="images/dev/sensorinfo.png">|
|:-:|:-:|
| Device Settings | Sensor Info | 

### LilyGo T-DECK

|<img src="images/dev/tdeck/main.png">|<img src="images/dev/tdeck/map.png">|<img src="images/dev/tdeck/map_waypoint.png">|
|:-:|:-:|:-:|
| Compass | Rendered Map | Waypoint on Map |

|<img src="images/dev/tdeck/waypointnav.png">|<img src="images/dev/tdeck/waypoint_edit.png">|<img src="images/dev/tdeck/satellites03.png">|
|:-:|:-:|:-:|
| Navigation Screen | Edit Waypoint | Satellite Info |

### CLI Settings
<img src="images/dev/cli.png">

### Web File Server 
<img src="images/dev/webfile.png">

</details>

## Specifications

Currently, IceNav works with the following hardware setups and specs

**An ESP32S3 or ESP32P4 with PSRAM and a 320x480 screen is highly recommended**
 
> [!IMPORTANT]
> Please review the platformio.ini file to choose the appropriate environment as well as the different build flags for your correct setup.
> Support for ESP32-S2 is discontinued due to IRAM issues.

### Boards

|                        | FLASH | PSRAM | Environment [^2]             | Full Support |
|:-----------------------|:-----:|:-----:|:-----------------------------|--------------|
| ICENAV (Custom ESP32S3) |  16M  |  8M   | ``` [env:ICENAV_BOARD] ```   |    ✔️ YES      |
| ESP32S3                |  16M  |  8M   | ``` [env:ESP32S3_N16R8] ```  |    ✔️ YES      |
| [ELECROW ESP32 Terminal](https://www.elecrow.com/esp-terminal-with-esp32-3-5-inch-parallel-480x320-tft-capacitive-touch-display-rgb-by-chip-ili9488.html) |  16M  |  8M   | ``` [env:ELECROW_ESP32] ```  | ✔️ YES [^1] |
| [MAKERFABS ESP32S3](https://www.makerfabs.com/esp32-s3-parallel-tft-with-touch-ili9488.html) |  16M  |  2M   | ``` [env:MAKERF_ESP32S3] ``` |  🚧 TESTING    |
| [MAKERFABS MA028IPST](https://www.makerfabs.com/matouch-esp32-s3-parallel-ips-with-touch-2-8.html) |  16M  |  8M   | ``` [env:MAKERF_MA028IPST] ``` |  🚧 TESTING    |
| [LILYGO T-DECK](https://www.lilygo.cc/products/t-deck) |  16M  |  8M   | ``` [env:TDECK_ESP32S3] ``` |  ✔️ YES    |
| [LILYGO T-DECK PLUS](https://lilygo.cc/en-us/products/t-deck-plus-1) | 16M | 8M | ``` [env:TDECK_ESP32S3] ``` |  🚧 TESTING    |
| [LILYGO T4-S3](https://lilygo.cc/products/t4-s3) | 16M | 8M | ``` [env:T4_S3] ``` | ✔️ YES    |
| [WAVESHARE ESP32-P4-WIFI6 3.5inch Smart Vision ](https://www.waveshare.com/product/esp32-related/esp32-p4-wifi6-touch-lcd-3.5.htm) | 16M | 32M | ``` [env:WAVESHARE_P4_35] ``` | ✔️ YES    |
| [WAVESHARE ESP32-P4-WIFI6 4.3inch Development Board](https://www.waveshare.com/product/esp32-related/displays/lcd-mipi/esp32-p4-wifi6-touch-lcd-4.3.htm) | 32M | 32M | ``` [env:WAVESHARE_P4_43] ``` | ✔️ YES   |


If the board has a BOOT button it is possible to use power saving functions.
To do this, simply include the following Build Flags in the required env in platformio.ini

```-DPOWER_SAVE``` <br>
```-DINVERT_BOOT_PIN``` (if the button signal is inverted, e.g. Waveshare P4 boards) <br>

> [!IMPORTANT]
> Currently, this project can run on any board with an ESP32S3 or ESP32P4, PSRAM and at least a 320x240 TFT screen. The idea is to support all existing boards on the market that I can get to work, so if you don't want to use the specific IceNav board, please feel free to create an issue, and I will look into providing support.
> Any help or contribution is always welcome



### Screens

| Driver [^2] | Resolution | SPI | 8bit | 16bit | Touch     | Build Flags [^3]                 |
|:------------|:----------:|:---:|:----:|:-----:|:---------:|:---------------------------------|
| ILI9488 [^4]| 320x480    | ✔️ |  ➖  |  ➖  | XPT2046   | ```-DILI9488_XPT2046_SPI```      |
| ILI9488     | 320x480    | ✔️ |  ➖  |  ➖  | FT5x06    | ```-DILI9488_FT5x06_SPI```       |
| ILI9488     | 320x480    | ➖ |  ✔️  |  ➖  |    ➖    | ```-DILI9488_NOTOUCH_8B```       |
| ILI9488     | 320x480    | ➖ |   ➖ |  ✔️  | FT5x06    | ```-DILI9488_FT5x06_16B```       |
| ILI9341     | 320x240    | ✔️ |  ➖  |  ➖  | XPT2046   | ```-DILI9341_XPT2046_SPI```      |
| ILI9341     | 320x240    | ✔️ |  ➖  |  ➖  |   ➖   | ```-DILI9341_NOTOUCH_SPI```      |

> [!IMPORTANT]
> If you are using a TFT with SPI shared bus, for example with an SD card, you need to add the following buildflag:
> ```-DSPI_SHARED```

### SD Card Interface

| Interface   | Boards                                          | Build Flags [^3]                                                 | Pins [^2]                               |
|:------------|:------------------------------------------------|:-----------------------------------------------------------------|:----------------------------------------|
| SPI         | All the ESP32-S3 boards except the MA028IPST    | None, or `-DSPI_SHARED` if the card shares the bus of the screen | `SD_CS`, `SD_MISO`, `SD_MOSI`, `SD_CLK` |
| SDMMC 1-bit | MAKERFABS MA028IPST, or your own ESP32-S3 board | `-DSDMMC_1BIT`                                                   | `SD_CLK`, `SD_CMD`, `SD_D0`             |
| SDMMC 4-bit | Only the two Waveshare ESP32-P4 boards          | None                                                             | Fixed, nothing to define                |

To use 1-bit SDMMC on another ESP32-S3 board:

1. Add `-DSDMMC_1BIT` to the build flags of your environment, and remove `-DSPI_SHARED` if it is there. They cannot be used together.
2. Define `SD_CLK`, `SD_CMD` and `SD_D0` for your board in **hal.hpp**. On the card they are the same lines as CLK, MOSI and MISO in SPI. Any free GPIO works, but avoid 0, 45 and 46.
3. Check that the CMD, D0 and D3 lines of the card have 10 kΩ pull-ups. D3 (CS in SPI) needs it even if it is not connected to the ESP32; without it, the card can start in SPI mode.

> [!IMPORTANT]
> `-DSDMMC_1BIT` is only for the ESP32-S3, and 4-bit SDMMC only works on the Waveshare ESP32-P4 boards.
> The 1-bit mode is not faster than SPI: both use one data line at 20 MHz.

### Modules

|             | Type          | Build Flags [^3]                   | 
|:------------|:--------------|:-----------------------------------|
|             | 🔋 Batt. Monitor | ```-DBATT_ADC_UNIT=n``` (1 or 2) <br> ```-DBATT_ADC_CHANNEL=x``` <br> ```-DBATT_DIVIDER_R1=n``` (default 100000) <br> ```-DBATT_DIVIDER_R2=n``` (default 100000) |  
| AT6558D     | 🛰️ GPS        | ```-DAT6558D_GPS```                |
| HMC5883L / QMC5883 | 🧭 Compass (auto-detected) | ```-DCOMPASS_AUTO```        |
| MPU9250     | 🧭 IMU (Compass) | ```-DIMU_MPU9250```                | 
| BME280      | 🌡️ Temp <br> ☁️ Pres <br> 💧 Hum | ```-DBME280```                     |
| DPS310      | 🌡️ Temp <br> ☁️ Pres             | ```-DDPS310```                     |
| MPU6050     | 📳 IMU | ```-DMPU6050```                     |

> The MAKERFABS MA028IPST board has no compass on it. If you connect a module to its I2C connector, enable `-DCOMPASS_AUTO` in its section of **platformio.ini**.

[^1]: On the ELECROW board the UART port is shared with the USB connection, so the GPS pins are mapped to IO19 and IO40 (Analog and Digital Port). If you don't use the CLI, you can attach the GPS module to the UART port (change the pinout in **hal.hpp**), but it must be disconnected to upload the firmware.
[^2]: See **hal.hpp** for the pinout configuration
[^3]: **platformio.ini** file under the build_flags section
[^4]: If the touch controller is wired to the same SPI bus as the ILI9488, make sure that the TFT MISO line has a 3-state output, or leave it unconnected. Screenshots do not need it.
[^5]: Widgets are draggable

Other setups, such as sensor types not listed in the specs, **are not included** for now.

If you wish to add any other type of sensor, module, etc., feel free to create a PR, and we will try to include it. Thank you!

### Compass and WiFi

This applies to every board with a compass: the current that WiFi uses deflects it. In our tests, with WiFi on, the heading was wrong by more than 5° about 20% of the time, and sometimes by more than 20°. With WiFi off, it was steady.

**Turn WiFi off outdoors, and turn it on at home** when you need the [web file server](#web-file-server) or Telnet:

```bash
nmcli auto disable    # WiFi stays off from the next restart
nmcli auto enable     # WiFi connects again from the next restart
```

Restart the device after each one. The saved network is not deleted.

IceNav also turns WiFi off by itself, on every board:

* **After 2 minutes without a network**, until the next restart. This also saves battery.
* **During the compass calibration**. It connects again at the end.

### Magnetic declination

A compass points to the magnetic north, and the map uses the true north. The angle between them is the magnetic declination. It depends on where you are, so **set the value of your area once**, or the heading will be wrong by the same angle in every direction. The default is the one for Barcelona, 2.1° east.

1. Look up the declination of your area in the [NOAA calculator](https://www.ngdc.noaa.gov/geomag/calculators/magcalc.shtml). It gives degrees, east or west.
2. Convert it to radians: multiply the degrees by 0.01745. **East is positive and west is negative.**
3. Save it with the [CLI](#cli) and restart. For New York, 12.4° west:

   ```bash
   kset defDecAng -0.217
   reboot
   ```

4. Check it with `klist`. `defDecAng` shows `default` if you have never set it, or `custom` and your value.

| Place | Declination, end of 2026 | `defDecAng` |
|:------|:-------------------------|:------------|
| Barcelona | 2.1° E | 0.037 |
| Berlin | 5.2° E | 0.091 |
| London | 1.2° E | 0.022 |
| Madrid | 0.7° E | 0.012 |
| New York | 12.4° W | -0.217 |
| San Francisco | 12.8° E | 0.224 |
| São Paulo | 21.9° W | -0.382 |
| Sydney | 12.8° E | 0.224 |

> Up to version 0.3.3 the default was 0.22, which is 12.6° east. A value that you saved with `kset` is kept when you update, so check it if it is 0.22.

It changes slowly, about 0.1° a year in Barcelona, so there is no need to update it often. You do not have to calibrate the compass again after changing it.

### IMU Accelerometer Axis Configuration

When using an IMU for tilt-compensated heading (`-DMPU6050` or `-DIMU_MPU9250`), the firmware has to know how the sensor is mounted.

| Flag | Default | Description |
|:-----|:--------|:------------|
| `-DIMU_ACCEL_X_SIGN` | `1` | Sign applied to raw ax (+1 or -1) |
| `-DIMU_ACCEL_Y_SIGN` | `1` | Sign applied to raw ay (+1 or -1) |
| `-DIMU_ACCEL_Z_SIGN` | `1` | Sign applied to raw az (+1 or -1) |

The correct value for each axis depends on how the IMU is physically mounted. The flags can be set either in the board definition JSON (`boards/*.json`) under `extra_flags`, or in `platformio.ini` under `build_flags` for the target environment.

#### Changing the axes on the device

You can also change the signs without building the firmware again. A value saved on the device takes precedence over the build flag.

* **On the screen**: go to **Settings → Device Settings → IMU Axes**, at the end of the list, and choose the value of each axis. Tap **Back** and the device restarts to apply it.
* **From the [console](docs/cli.md#kset)**: `kset imuAxisX -1`, for example, and then `reboot`. The keys are `imuAxisX`, `imuAxisY` and `imuAxisZ`.

`-1` and `+1` are the two directions of the axis. X and Y also accept `0`, which ignores the tilt on that axis.

To find the right values:

1. Calibrate the compass in **Settings → Compass Calibration**, away from metal objects.
2. Open **Settings → Sensor Info**, which shows the heading and the accelerometer. The `Accel` values are always the raw ones: they do not change with the signs.
3. Leave the device flat and compare the heading with another compass. If east and west are swapped, change Z.
4. Tilt the device about 30° to each side, until `Accel X` shows around ±0.50 g, without turning it. Repeat it facing north, east, south and west, and keep the X value with which the heading moves the least.
5. Do the same with `Accel Y` and the Y value.

Some movement is normal even with the right values, because the calibration does not correct the vertical axis of the compass. If that error is large, steps 4 and 5 can point to the wrong value: unless the difference is clear, keep the value of the board.

## Wiring

See **hal.hpp** for the pinout configuration

## SD Card File Structure

IceNav reads every map, route, track and waypoint from the SD card. The [SD Card File Structure](docs/sd-card-file-structure.md) document describes the folder layout of each data type — rendered tiles, vectorized maps, PMTiles basemaps, A* routes, GPX tracks and waypoints — and how to generate the map and route files.

## PMTiles Extracts

IceNav can also read [PMTiles](https://docs.protomaps.com/pmtiles/) archives of [Protomaps](https://protomaps.com/) basemaps, one archive per zoom level, with no conversion on a computer. The [tools/pmtiles-extract.py](tools/pmtiles-extract.py) script downloads only the tiles around your area. The board needs at least **8 MB of PSRAM**.

See [how to create the files and copy them to the SD card](docs/sd-card-file-structure.md#sd-pmtiles-map-file-structure).

## Mass Copy Script for Map Tiles

For efficient transfer of millions of map tiles to SD cards or external storage devices, IceNav includes a high-performance mass copy script. This script is optimized for copying large numbers of small files (such as map tiles) and can reduce transfer time from hours to minutes.

**Key features:**
- ✅ **Optimized for millions of small files** - Much faster than traditional copy methods
- ✅ **Real-time progress monitoring** - See exactly what's being copied
- ✅ **Resumable transfers** - Continue interrupted copies
- ✅ **Built-in integrity verification** - Sample file verification
- ✅ **Performance metrics** - Speed and time statistics

For detailed instructions on how to use the mass copy script, please refer to the [Mass Copy Tools Documentation](docs/mass-copy.md).

Download link: [tools/mass_copy/rsync_copy.sh](tools/mass_copy/rsync_copy.sh)

## Firmware install


> [!IMPORTANT]
>Please install first [PlatformIO](http://platformio.org/) open source ecosystem for IoT development compatible with **Arduino** IDE and its command line tools (Windows, macOS and Linux). Also, you may need to install [git](http://git-scm.com/) in your system.
>
>PlatformIO Core **6.2.0 or later** is required (check it with `pio --version`). With an older one the build stops with `PlatformIO toolchain mismatch`.
>
>For the ICENAV board run:
> 
>```bash
>pio run --target upload
>```
>
>For the ESP32S3 Makerfabs board:
> 
>```bash
>pio run -e MAKERF_ESP32S3 --target upload
>```
>
>For Makerfabs MA028IPST (flash via the USB-UART / CH340 port):
>
>```bash
>pio run -e MAKERF_MA028IPST --target upload
>```
>
> For other boards:
>
> ```bash
> pio run -e environment --target upload
> ```
> 
> After this, load the icons and assets with:
> 
> ```bash
> pio run -e environment --target uploadfs
> ```

### From the SD card

Once IceNav is installed, you can update it without a cable:

1. Build the firmware with `pio run -e environment` and copy `.pio/build/environment/firmware.bin` to the root of the SD card.
2. On the device, open **Settings → Device → Firmware Upgrade** and press **UPGRADE**. The device restarts when it finishes.
   If the file is not valid, it shows an error and keeps the firmware it had.

On the Waveshare ESP32-P4 4.3 the screen can flash blue during the upgrade. Do not turn the device off.

This only replaces the firmware. If a version also changes the icons and assets, its entry in the [changelog](CHANGELOG.md) asks for `uploadfs`.

### Via Docker

First, build the Docker image for your system, using the following command line:

```bash
docker build --build-arg DOCKER_USER=$USER --build-arg DOCKER_USERID=$UID -t platformio-core:master .
```

(don't forget the dot at the end of the line)

This builds a basic compiler image with everything that PlatformIO (pioarduino) needs. You only have to do this step **once**.

Then, each time you want to build the firmware, run a command like this one:

```bash
./docker_build run -e TDECK_ESP32S3
```

To build and upload to your device, specify the port, for instance:

```bash
PORT=/dev/ttyACM0 ./docker_build run -e TDECK_ESP32S3 --target upload
```

Afterwards, if you want, you can remove the hidden directories `.platformio` and `.cache` to free up disk space.

## Default coordinates

Optionally, for map debugging at a specific position, or when you are indoors, you can set the default coordinates in two ways.

>
> **Using the builtin CLI**, for instance:
>
> ```bash
> klist
> kset defLAT 52.5200
> kset defLON 13.4049
> ```
> 
> **Using environment variables**:
>
> Export your coordinates before building and uploading, for instance:
> 
> ```bash
> export ICENAV3_LAT=52.5200
> export ICENAV3_LON=13.4049
> pio run --target upload
> ```

## Crash diagnostics

On every boot IceNav logs the reset reason (power-on, panic, watchdog, brownout...) to the serial monitor and appends it to `DIAG.log` in the SD card root, along with the firmware version.

If the previous session ended in a crash, the ESP32 automatically stores a core dump in a dedicated flash partition. On the next boot with an SD card present, IceNav:

- Appends a crash summary to `DIAG.log` (faulting task, program counter, exception cause and backtrace).
- Copies the full core dump to `COREDUMP.elf` in the SD card root.
- Erases the flash partition, ready for the next crash.

To get a full decoded report (source file and line for each backtrace frame), analyze `COREDUMP.elf` on your PC with the `espcoredump.py` tool included with ESP-IDF/PlatformIO, using the ELF of the same firmware build (`.pio/build/<environment>/firmware.elf`):

```bash
espcoredump.py info_corefile -c COREDUMP.elf -t raw .pio/build/ICENAV_BOARD/firmware.elf
```

The format is `raw`, not `elf`, because the file is an exact copy of the flash partition, with its header.

> [!TIP]
> If there is no SD card inserted, the core dump is kept in flash (the serial monitor shows `coredump stored` at boot) and will be recovered on the first boot with an SD card. Alternatively it can be extracted over USB without SD card:
>
> ```bash
> espcoredump.py --port /dev/ttyACM0 info_corefile .pio/build/ICENAV_BOARD/firmware.elf
> ```

## CLI

IceNav has a basic CLI accessible via Serial and optionally via Telnet if enabled (port 11000). When you access the CLI and type `help`, you should see the following commands:

```bash
clear:          clear shell
info:           get device information
klist:          list of user preferences. ('all' param show all)
kset:           set an user extra preference
mem:            memory snapshot (heap, LVGL, stacks)
nmcli:          network manager CLI. Type nmcli help for more info
outnmea:        toggle GPS NMEA output (or Ctrl+C to stop)
poweroff:       perform a ESP32 deep sleep
reboot:         perform a ESP32 reboot
scshot:         screenshot to SD or sending a PC
webfile:        enable/disable Web file server
wipe:           wipe preferences to factory default
```

For more details about these commands and the list of preferences, see the [CLI documentation](docs/cli.md).

## Web File Server

IceNav has a small web file server to manage the files on the SD card from the browser of a computer or a phone
([video of an earlier version](https://youtu.be/IYLcdP40cU4)). With it you can:

* **Upload** files with the button, or drop files and folders anywhere on the page. If a file with that name already exists, it is replaced only when the new one has arrived complete.
* **Download** a file, or a whole folder as a ZIP.
* **Delete** files and folders. The page asks first, and the track being recorded is protected.
* **Restart** the device, which is needed to use new maps and routes.

To open it:

1. Connect the device to your WiFi network with the CLI, `nmcli connect your_ssid password "your_password"`, and restart it. The server only starts if the WiFi is connected during start-up, so keep the automatic connection enabled (`nmcli auto enable`).
2. Open http://icenav.local in a browser on the same network. If the name is not found, use the IP address shown by `nmcli status`.

The server is enabled by default. `webfile disable` and `webfile enable` turn it off and on from the next restart.

## Special thanks to...
* [@hpsaturn](https://github.com/hpsaturn) Thanks to him and his knowledge, this project is no longer sitting in a drawer :smirk:.
* [@Xinyuan-LilyGO](https://github.com/Xinyuan-LilyGO) for providing me with hardware to test it.
* [@waveshareteam](https://github.com/waveshareteam) for providing me with the latest ESP32P4 hardware to test it.
* [@Elecrow-RD](https://github.com/Elecrow-RD) for your interest in my project and for providing me with hardware to test it.
* [@pcbway](https://github.com/pcbway) for bringing a first prototype of the IceNav PCB to reality :muscle:
* [@lovyan03](https://github.com/lovyan03/LovyanGFX) for his library; I still have a lot to learn from it.
* [@lvgl](https://github.com/lvgl/lvgl) for creating an amazing UI
* And of course, to my family, who supports me through all this development and doesn’t understand why. :kissing_heart: I will never be able to thank you enough for the time I've dedicated.


## Credits

* Added support to [Makerfabs ESP32-S3 Parallel TFT with Touch 3.5" ILI9488](https://www.makerfabs.com/esp32-s3-parallel-tft-with-touch-ili9488.html) from [@makerfabs](https://github.com/makerfabs) thanks to [@hpsaturn](https://github.com/hpsaturn) for testing it!
* Improved documentation thanks to [@hpsaturn](https://github.com/hpsaturn)
* Improved auto mainScreen selection from env variable preset thanks to [@hpsaturn](https://github.com/hpsaturn)
* Improved getLat getLon from environment variables thanks to [@hpsaturn](https://github.com/hpsaturn)
* 3DPrint case for an ESP32S3 Makerfabs Parallel board thanks to [@hpsaturn](https://github.com/hpsaturn)
* Preferences Library [Easy Preferences](https://github.com/hpsaturn/easy-preferences) thanks to [@hpsaturn](https://github.com/hpsaturn)
* Wifi CLI manager [esp32-wifi-cli](https://github.com/hpsaturn/esp32-wifi-cli) thanks to [@hpsaturn](https://github.com/hpsaturn)
* ZIP downloads of the web file server made with [JSZip](https://github.com/Stuk/jszip) thanks to [@Stuk](https://github.com/Stuk)
* Solar sunset and sunrise [SolarCalculator](https://github.com/jpb10/SolarCalculator) thanks to [@jpb10](https://github.com/jpb10)


## License

IceNav-v3 is released under the [GNU General Public License v3.0](LICENSE).

---
Map data is available thanks to the great OpenStreetMap project and contributors. The map data is available under the Open Database License.

[© OpenStreetMap contributors](https://www.openstreetmap.org/copyright)
