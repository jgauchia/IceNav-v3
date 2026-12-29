# CLI

IceNav has a command line, reachable over the serial port (115200 baud) and, when enabled, over Telnet (port 11000). Type `help` to list the commands. Each line takes up to 70 characters.

## Preferences

### klist

Lists the user preferences. `klist all` also shows the internal ones, such as the position of the widgets.

```
    KEYNAME     DEFINED         VALUE

    =======     =======         =====
    defZoom     custom          17
   mapSpeed     default
     defLAT     custom          52.52000046
```

`custom` means that the value was saved on this device, and `default` that the factory one is in use.

| Key | Default | Description |
|:----|:--------|:------------|
| `defZoom` | 15 | Zoom at start-up. Fitted to the zoom levels of the map type |
| `mapType` | First type found on the SD card | Map type: 0 = PNG, 1 = VECTOR, 2 = PMTILES |
| `vectMap` | Follows `mapType` | Only written for older firmware. Changing it does nothing |
| `pmtiles` | Follows `mapType` | Only written for older firmware. Changing it does nothing |
| `mapSpeed` | true | Show the speed on the map |
| `mapScale` | true | Show the scale on the map |
| `mapComp` | true | Show the compass on the map |
| `mapCompRot` | true | Rotate the compass shown on the map |
| `showClimb` | false | Show the climb analyzer when following a track |
| `map3D` | false | Show the 3D view when navigating a track or waypoint |
| `simNav` | false | Navigation simulation mode |
| `gpsTX` | See `hal.hpp` | GPS TX GPIO |
| `gpsRX` | See `hal.hpp` | GPS RX GPIO |
| `defLAT` | Not set | Latitude used without a GPS fix, see [Default coordinates](../README.md#default-coordinates) |
| `defLON` | Not set | Longitude used without a GPS fix |
| `defBright` | 254 | Screen brightness (0-255) |
| `scrTimeout` | 0 | Minutes without use before the screen turns off: 0 = never, 1, 2, 5 or 10. Any other value counts as never. Not used on `ESP32S3_N16R8` |
| `VmaxBatt` | 4.2 | Battery voltage when full |
| `VminBatt` | 3.6 | Battery voltage when empty |
| `tempOffs` | 0 | Temperature offset, in degrees (-/+) |
| `defTZ` | UTC | Time zone, for example `Europe/Madrid`. See the list in [timezone.c](../lib/utils/src/timezone.c) |
| `defDecAng` | 0.037 | Magnetic declination, in radians: east is positive, west is negative. The default is for Barcelona, so set yours, see [Magnetic declination](../README.md#magnetic-declination) |
| `kalmanFil` | false | Enable the Kalman filter of the compass |
| `kalmanQ` | 0.01 | Kalman filter: process noise covariance (0-1) |
| `kalmanR` | 0.1 | Kalman filter: measurement noise covariance (0-1) |
| `imuAxisX` | Set by the board, or 1 | Sign of the X axis of the accelerometer, used to correct the heading when the device is tilted: -1 or 1, or 0 to ignore the tilt on that axis. Any other number counts as the default, but a text is saved as 0. Only used on boards with a compass and an accelerometer |
| `imuAxisY` | Set by the board, or 1 | The same for the Y axis |
| `imuAxisZ` | Set by the board, or 1 | The same for the Z axis, only -1 or 1: 0 and a text count as the default |
| `routeSpeed` | 130 | Routing profile, as its maximum speed in km/h: 130 = car, 25 = bike, 5 = walk. Selects `ROUTE/CAR`, `BIKE` or `WALK` on the SD card |
| `nmeaDbgTile` | false | Show the NMEA debug screen |
| `logProfile` | 0 | GPX logger profile: 0 = walk, 1 = bike, 2 = car |

The internal keys, only shown by `klist all`, are saved by the device itself. Change them from the screen, not with `kset`:

| Key | Default | Description |
|:----|:--------|:------------|
| `Compass_X`, `Compass_Y`, `Coords_X`, `Coords_Y`, `Altitude_X`, `Altitude_Y`, `Speed_X`, `Speed_Y`, `Sun_X`, `Sun_Y` | Depends on the screen | Position of each widget on the main screen, in pixels |
| `compOfsX`, `compOfsY` | 0 | Compass calibration, saved by Settings → Compass Calibration |
| `mapRotMode` | false | What turns the map: false = GPS heading, true = compass |
| `gpsBaud` | 4 | GPS speed: 0 = 4800, 1 = 9600, 2 = 19200, 3 = 38400, 4 = AUTO. Changing it here does not change the speed of the GPS module |
| `gpsRate` | 3 | GPS update rate: 0 = 1 Hz, 1 = 2 Hz, 2 = 4 Hz, 3 = 5 Hz, 4 = 10 Hz |
| `webServer` | true | Web file server, see [webfile](#webfile) |
| `cfgVer` | 1 | Version of the saved preferences. Do not change it |
| `destSet` | false | There is a waypoint being followed, which comes back after a restart |
| `destLat`, `destLon`, `destName` | Not set | Position and name of that waypoint. They are only used while `destSet` is true |

### kset

Saves a preference: `kset KEYNAME value`. It is the quick way to set what has no screen of its own, such as the battery levels or the default position.

```bash
kset defLAT 52.5200
kset defLON 13.4049
kset defTZ Europe/Madrid
kset kalmanFil true
```

Switches accept `true`, `on`, `enable` or `1`; any other value turns them off. Restart the device to apply the changes.

### wipe

Deletes all the preferences and the saved WiFi networks. The files on the SD card are kept. Restart the device afterwards.

## Network

### nmcli

Manages the WiFi connection. These are the most common uses; `nmcli help` lists the rest, and the [esp32-wifi-cli documentation](https://github.com/hpsaturn/esp32-wifi-cli?tab=readme-ov-file#readme) explains them.

```bash
nmcli scan
nmcli connect your_ssid password "your_password"
nmcli status
nmcli auto enable
```

Write the network name without quotes, even if it has spaces, and the password between quotes. If `connect` ignores the network you typed and joins another one, the device is in `multi` mode: go back with `nmcli mode single`.

WiFi deflects the compass, so turn it off outdoors: `nmcli auto disable`, and restart. It also turns off by itself after 2 minutes without a network, until the next restart. See [Compass and WiFi](../README.md#compass-and-wifi).

To use the CLI over Telnet, enable it once with `nmcli telnet enable` and connect to the address shown by `nmcli status`:

```bash
telnet 192.168.1.20 11000
```

> [!WARNING]
> Telnet has no password. Enable it only on networks you trust, and turn it off with `nmcli telnet disable`.

### webfile

`webfile enable` and `webfile disable` turn the [web file server](../README.md#web-file-server) on and off from the next restart.

## Diagnostics

### info

Shows the network status, the memory, the flash, the size of the firmware, the state of the web file server and the GPS speed and pins.

### mem

Shows the free internal RAM and PSRAM, the memory used by LVGL and the free stack of each task. With an SD card, it also adds them to `DIAG.log`. Include it when you report a memory problem.

### outnmea

Sends the GPS output to the serial console, so that programs such as `PyGPSClient` can use it. Repeat the command or press `CTRL+C` to stop it.

### scshot

Saves a screenshot as `screenshot.png` in the root of the SD card. You can download it with the web file server.

It can also send the screenshot over WiFi. Open a port on your PC with `netcat`, and make sure that the firewall allows it:

```bash
nc -l -p 8123 > screenshot.png
```

Then use the address of your PC and the same port on the device:

```bash
scshot 192.168.1.10 8123
```

## Other commands

* **clear**: clears the screen of the console.
* **reboot**: restarts the device.
* **poweroff**: turns the device off (deep sleep).
