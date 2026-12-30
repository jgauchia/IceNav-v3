# Changelog

What changes in each version of IceNav, for whoever updates it. Versions up to 0.3.3 are described in the
[releases page](https://github.com/jgauchia/IceNav-v3/releases).

## [Unreleased]

**Updating from 0.3.3:** build and upload the firmware as usual. Your maps, routes and settings are kept. There is no need to run
`uploadfs` again, unless you want the apostrophe in the place names of vector maps: then run it once.

### Added

- **PMTiles maps (experimental)**: IceNav reads [Protomaps](https://protomaps.com/) basemaps straight from the SD card, zooms 6
  to 15, with no conversion. It needs 8 MB of PSRAM. The files for your area are built with
  [tools/pmtiles-extract.py](https://github.com/jgauchia/IceNav-v3/blob/devel/README.md#pmtiles-extracts).
  ([#419](https://github.com/jgauchia/IceNav-v3/pull/419))
- **Map detection**: Settings → Map lists only the map types found on the SD card, and the zoom buttons skip the levels that are
  missing. ([details](https://github.com/jgauchia/IceNav-v3/blob/devel/docs/sd-card-file-structure.md#map-type-and-zoom-detection))
- **New board, in testing**: Makerfabs MaTouch ESP32-S3 2.8" (MA028IPST), by @Slocan.
  ([#408](https://github.com/jgauchia/IceNav-v3/pull/408))
- **New sensor**: DPS310, temperature and pressure, by @Slocan. ([#415](https://github.com/jgauchia/IceNav-v3/pull/415))
- **SD card over SDMMC**: ESP32-S3 boards can use the SD card in 1-bit mode, with `-DSDMMC_1BIT`, by @Slocan.
  ([#338](https://github.com/jgauchia/IceNav-v3/issues/338),
  [details](https://github.com/jgauchia/IceNav-v3/blob/devel/README.md#sd-card-interface))
- **GPS at 38400 baud**: new option in Settings → Device Settings → GPS Speed, also found by AUTO. Some T-Deck Plus units come
  with a u-blox module at this speed. By @FoxKyong. Before going back to 0.3.3, set the speed to 9600.
  ([#364](https://github.com/jgauchia/IceNav-v3/pull/364))
- **Screen timeout**: the screen can turn off after 1, 2, 5 or 10 minutes without use. A touch or a press of the button only
  turns it back on. GPS and track recording keep running, and it stays on while navigating. Disabled by default: choose the time
  in Settings → Device Settings → Screen Timeout. Not available on `ESP32S3_N16R8`.
  ([#421](https://github.com/jgauchia/IceNav-v3/issues/421))
- **IMU axes**: on boards with an accelerometer, its X, Y and Z axes can be inverted in Settings → Device Settings or with `kset`,
  without building the firmware again. X and Y can also be set to 0, to ignore the tilt on that axis. Try it if the heading
  drifts when you tilt the device. Nothing changes until you set one.
  ([#381](https://github.com/jgauchia/IceNav-v3/issues/381),
  [details](https://github.com/jgauchia/IceNav-v3/blob/devel/docs/cli.md#klist))
- **Compass warning**: when the compass is saturated, for example by a magnet, or does not answer, the map no longer turns with that
  reading. A warning icon takes the place of the rose, and the big compass shows `---°` instead of a false heading. It goes back to
  normal by itself. Metal that only deflects the compass is not detected.
  ([#387](https://github.com/jgauchia/IceNav-v3/issues/387))
- **End of navigation**: IceNav tells you when you arrive and closes the navigation by itself. You can also end it at any time from
  the button on the map. ([#389](https://github.com/jgauchia/IceNav-v3/issues/389))
- **Record while navigating**: the record button stays on the map and opens a menu to start or stop recording, or to end the
  navigation. Recording goes on when you arrive. ([#423](https://github.com/jgauchia/IceNav-v3/issues/423))
- **Destination kept**: the waypoint you are going to is still there after a restart or a power off, and its route is calculated
  again as soon as there is a GPS fix. It is dropped if the SD card has no map for that place.
  ([#389](https://github.com/jgauchia/IceNav-v3/issues/389))
- **Mark a place on the map**: keep your finger on the 2D map and a flag comes out there, with one button to save it and another to
  remove it. To save it, type its name and it is added to your waypoints, without an altitude. It works with the three map types and
  while navigating, but not in the 3D view, and it needs an SD card.
  ([#422](https://github.com/jgauchia/IceNav-v3/issues/422))
- **Case for the Waveshare ESP32-P4 4.3, prototype**: STL files to print it, with room for a GPS module, sensors and a battery, and
  build instructions in PDF. There are two back covers: a plain one, and one with a rail for a belt clip or a Garmin-style bike
  mount. The complete device has not been verified yet, and the rail cover and its fittings have not been printed.
  ([details](https://github.com/jgauchia/IceNav-v3/blob/devel/3D%20Case%20Models/waveshare-p4-43/README.md))

### Changed

- **3D view**: it is drawn from the map data instead of tilting the finished 2D image, with the track, the waypoint and the labels.
  As before, it works with vector maps, now including PMTiles.
- **Web file server**: new page, which also works well on a phone. Files can be chosen with a button besides dropping them, there
  is a progress bar with `Cancel`, and it asks before deleting.
- **Map settings**: the map type and the rotation are dropdowns, and active switches use the accent colour.
  ([#384](https://github.com/jgauchia/IceNav-v3/issues/384))
- **Settings lists**: the options of an open dropdown are as large as the rest of the text, so they are easier to read and touch.
  Boards with a 240x320 screen do not change.
- **Magnetic declination**: the default is now the one for Barcelona, 2.1° east, instead of 12.6°. Set the one for your area, or the
  heading will be off by the difference. A value saved with `kset` is kept, so check it if it is 0.22.
  ([details](https://github.com/jgauchia/IceNav-v3/blob/devel/README.md#magnetic-declination))
- **WiFi** turns off after 2 minutes without a network, until the next restart. It deflects the compass and uses battery, so it is
  best to turn it off outdoors. ([details](https://github.com/jgauchia/IceNav-v3/blob/devel/README.md#compass-and-wifi))
- If the stored map type or default zoom is not on the SD card, IceNav picks one that is and saves it.
- **Console**: it opens with a new IceNav logo in two colours, with the firmware version below. It fits in an 80-column terminal.
- The outline of buildings and other areas is lighter from zoom 16.
- The version is a single number: `rev.` is gone, and firmware built from `devel` ends in `-devel`.
- Loading a waypoint or a track while navigating asks first.
- The guidance screen and the turn box on the map show the distance in kilometres from 1000 m on.
- The first row of the waypoint and track lists, the one that goes back, stays in place when you scroll. It now says what the list is
  for, as in `Delete waypoint`.
- The destination is shown with a flag instead of a pink pin, and the foot of its pole is on the exact place.

### Fixed

- **GPS speed**: the module keeps the chosen baud rate after a power cycle. AUTO only accepts a rate that gives valid data, and is
  applied on the next restart. ([#417](https://github.com/jgauchia/IceNav-v3/pull/417))
- **GPS settings**: a speed or update rate out of range, saved from the console, is now ignored and the default one is used.
- **Distances and headings** were wrong on short steps towards the south or the west, by @gistrec.
  ([#411](https://github.com/jgauchia/IceNav-v3/pull/411))
- **Time zones** updated to IANA 2026e: Morocco, Kazakhstan, western Canada and others, by @CyberNativeAI.
  ([#410](https://github.com/jgauchia/IceNav-v3/pull/410))
- **Sunrise and sunset** use your GPS position as soon as there is a fix. Without default coordinates they were wrong until the
  next day. The local time is now right everywhere: it could be 30 minutes off, or show times such as `07:-1`. `--:--` means that
  the sun does not rise or set that day.
- **Zoom buttons** keep the point you are looking at in the centre, by @Slocan.
  ([#399](https://github.com/jgauchia/IceNav-v3/issues/399))
- **Waypoints** with empty GPX elements no longer crash the device.
- **Vector maps in an old format**, made with a Tile-Generator earlier than 1.0.0, were read as if they were valid. They are now left
  blank and, if it is the map of the default zoom, a message at start-up says that it has to be generated again.
  ([Tile-Generator#21](https://github.com/jgauchia/Tile-Generator/issues/21))
- **No map**: where the SD card has no map, the screen is now grey with a picture of a folded map, with the three map types. The
  picture stays upright when the map turns. With VECTOR maps the screen was just blank, and with PNG maps it was black, which hid
  the zoom buttons. ([#432](https://github.com/jgauchia/IceNav-v3/issues/432))
- **Firmware upgrade from the SD card**: if `firmware.bin` is not valid or cannot be read, the error stays on screen and the device
  keeps running. It used to restart without showing it.
- **Next turn**: the box on the map announced the same corner several times, sometimes to the wrong side, and could miss the first
  and the last one. Each corner now comes out once and stays until you get there. On a roundabout it announces the way in, each
  turn around it and the way out, one after another. ([#435](https://github.com/jgauchia/IceNav-v3/issues/435))
- **Elevation of a recorded track**: the metres climbed and descended were far too low, and zero on foot. Gentle climbs now add up,
  while recording and in the summary. Changes of less than 5 m are not counted, because the altitude of the GPS is never still.
  The GPX file is the same as before. ([#434](https://github.com/jgauchia/IceNav-v3/issues/434))
- **Place names on vector maps** show the apostrophe, as in `l'Eixample`. It was drawn as a vertical bar. Other missing signs, such
  as `·`, `º` and `ª`, are there too. Run `uploadfs` once to get them.
  ([#430](https://github.com/jgauchia/IceNav-v3/issues/430))
- **Long place names on vector maps** keep all their spaces, as in `Sant Cugat del Vallès`. Your maps are still valid.
- **GPX names** with characters such as `&`, or without a name, can be opened, edited and deleted.
- **GPX files written on a single line**, such as those from Wikiloc, load all their waypoints and points, each one in its place.
- **GPX tracks without points** no longer start a navigation.
- **Waypoints and tracks with the same name**: loading, editing or deleting one acts on the row you choose, not on the first one with
  that name. Editing from the file name column no longer restarts the device.
  ([#422](https://github.com/jgauchia/IceNav-v3/issues/422))
- **Name screen**: after editing a track, a new waypoint shows its own title and coordinates again. The title goes back without
  saving, the three keyboards have the same key to cancel, and the rotate button works at the first touch.
- **Map moved by hand**: the arrow stays on your position, or hides if it is out of view, and the rose shows the north of the map. The
  arrow used to stay in the centre, pointing up.
- **Off the route or track**, the box on the map no longer keeps the distance to the last turn.
- **3D button** of the map and its setting always agree, and the button works at the first touch.
- **Routes**: changing the routing profile uses its own route file without restarting, and two calculations no longer overlap.
- **Walking routes in dense cities**, such as Barcelona, could fail or start far from you, because part of the streets was not
  read. Your `ROUTE.bin` files are still valid.
- **Turn restrictions** are now followed on foot, by bike and by car. Almost all of them were ignored, so some routes change and
  can be longer.
- **Route memory**: a route only takes the PSRAM that is free, so longer ones fit on boards with 8 MB.
- Routes no longer start or end on a stretch of street that is not connected to the rest.
- **Climb profile**: the data of the previous track is cleared when the route changes. The panel goes away when you turn it off, comes
  out with its data when the track is far from you, and the recording data no longer covers it. The way to the start of the track no
  longer adds metres to climb, and gentle climbs are found also when the points of the track are far apart.
- **Guidance panel**: editing another waypoint, or opening the list and going back, no longer changes or hides it while navigating.
- **Track data** is protected while the screen, the navigation and the map use it at the same time.
- **Web file server, uploads**: the device no longer freezes when a file cannot be saved or the WiFi drops, and no file of a
  large upload is lost, nor of a folder with more than 100 files. The 512 MB limit is gone. If an upload fails or is cancelled,
  the file that was there before is kept. The page says how many files were uploaded and which ones failed.
- **Web file server, several tabs**: a file is no longer deleted or replaced in the folder that another tab had open. The track
  being recorded can no longer be deleted or replaced.
- **Web file server, downloads**: files no longer arrive cut without warning on boards with the SD card on its own SPI bus, such as
  the IceNav board. On any board, a download that fails is now shown as failed.
- **Web file server, names**: files and folders with an apostrophe can be opened, downloaded and deleted.
- **ESP32-P4 + ESP32-C6 boards**: uploading files with the web file server no longer restarts the device. The versions of the WiFi
  driver are now fixed, because the newest ones kept the WiFi from starting.
- **Temperature** below zero is shown correctly in the top bar. Sensor Info also applies the correction set with `tempOffs`.
- **Settings** only restart the device when something that needs it has really changed.
- **Satellites** that are not received no longer show the signal of another one.
- **NMEA screen**: long lines are shown whole.
- **Sensors**: a failed read of the BME280 or the MPU6050 is skipped instead of giving a false value.
- **Compass calibration** uses every reading of the turn, not just the highest and the lowest, so a bad one no longer spoils it. It
  also turns WiFi off while it lasts, because WiFi deflects the compass. If you do not turn the device enough it says `TURN MORE`,
  and if the compass does not answer, `NO DATA`: both keep the previous calibration. Calibrate again if your heading was off.
  ([#436](https://github.com/jgauchia/IceNav-v3/issues/436))
- **Compass heading** is much steadier at rest: isolated wrong readings are filtered out.
- **Compass heading** is no longer mirrored when the accelerometer does not answer.
- **MPU9250**: the firmware can now be built with this sensor as the compass. It has not been tested on a real one.
- **Touch**: on boards with the FT5x06 controller, such as the IceNav board, a failed read is no longer taken as a touch. On the
  LILYGO T4-S3, using three or more fingers no longer writes out of bounds in memory.
- **Waveshare ESP32-P4 4.3**: the screen is released before sleep and rebuilt on wake-up.
- Loading waypoints no longer loses memory each time.
- `tools/mass_copy/rsync_copy.sh` copies the `NAVMAP` and `PMTILES` folders, and fails if the check of the copy fails.

### Performance

- Vector and PNG maps draw faster in 2D: the next tile is read while the current one is painted.
- In the 3D view, moving to the next tile and changing the zoom cost less.
- ESP32-P4: the screen is painted straight into the panel memory on the 4.3 board, and the L2 cache is 256 KB.
  ([#409](https://github.com/jgauchia/IceNav-v3/pull/409), [#412](https://github.com/jgauchia/IceNav-v3/pull/412))
- ESP32-S3 with octal PSRAM: 64-byte cache lines, which read it faster.
- Maps and SD access use less PSRAM, and the firmware is built with `-O3`.
- The web file server reads and writes the SD card in large blocks, so uploads and downloads take less time.
- 8 KB more of internal RAM free: the main loop task, which had nothing left to do, ends after start-up.

### Known issues

- The device can restart after stopping a track recording. Seen on the LILYGO T-Deck.
  ([#405](https://github.com/jgauchia/IceNav-v3/issues/405))
- Waveshare ESP32-P4 4.3: the screen can flash blue while the firmware is upgraded from the SD card. Wait until it finishes.
- This version is tested on the IceNav board and the Waveshare ESP32-P4 4.3. The other boards are only compiled, except
  `MAKERF_ESP32S3` and `ESP32S3_N16R8`, which have not been built with it.

### Internal

- LVGL 9.6.1 and LovyanGFX 1.3.2.
- One map engine for PNG, vector and PMTiles maps, with one source per format.
- Shared SDK options and libraries live in `[esp32_common]`, `[esp32s3_opi]` and `[esp32p4_base]` of `platformio.ini`.
- The CI pins pioarduino 6.2.0, and unused code is gone.
