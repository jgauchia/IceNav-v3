## Waveshare ESP32-P4 4.3" case

This is a 3D printed case for the [Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3](https://www.waveshare.com/product/esp32-related/displays/lcd-mipi/esp32-p4-wifi6-touch-lcd-4.3.htm) board, with room for a GPS module, sensors and a LiPo battery. It measures 148 mm tall with the antenna tower (126 mm without it) and 76 mm wide. It is 29 mm deep with the plain back cover, or 33 mm with the rail cover.

> **Prototype design.** The front and the test corner have been fitted to a real board. The complete device, with prototype board, sensors and battery, has not been verified. The rail cover, the belt clip and the Garmin-style mount have not been printed or load-tested yet. Measure your own parts before you print.

## Build instructions

The full guide is in [IceNav_4.3_Build_Instructions.pdf](IceNav_4.3_Build_Instructions.pdf): what to buy, what to measure, the assembly step by step and the wiring.

## Choose your back cover

| Cover | Depth | Choose it if |
|:------|:------|:-------------|
| A. Plain | 29 mm | You carry the device in a pocket or a bag |
| B. Rail | 33 mm, about 48 mm with the clip or 41 mm with the bike mount | You want to swap between a belt clip and a Garmin-style bike mount, without tools |

Both covers use the same four screws, so you can print both and change your mind later.

## Parts to print

Print one copy of each file you need in PLA, without supports and oriented as supplied. Use 4 walls for the case and cover A, and 5 or 6 walls for the parts of cover B. Start with the front and check that the display fits before you print the rest.

### Case, always

| File | Part | Colour | Infill |
|:-----|:-----|:-------|:-------|
| [1_front_grey.stl](STL/case/1_front_grey.stl) | Front with engraved logo | Grey | 30% |
| [2_inner_frame.stl](STL/case/2_inner_frame.stl) | Inner frame, holds the display | Any | 60% |
| [3_clamps_x2.stl](STL/case/3_clamps_x2.stl) | Two clamps for the inner frame | Any | 100%, with brim |
| [4_keys_x2_black.stl](STL/case/4_keys_x2_black.stl) | POWER and BOOT keys | Black | 100%, with brim |
| [5_outer_frame_black.stl](STL/case/5_outer_frame_black.stl) | Outer frame with antenna tower | Black | 30% |

### Cover A, plain

| File | Part | Colour | Infill |
|:-----|:-----|:-------|:-------|
| [A1_plain_cover_grey.stl](STL/cover_A_plain/A1_plain_cover_grey.stl) | Plain back cover | Grey | 30% |

### Cover B, rail

| File | Part | Colour | Infill |
|:-----|:-----|:-------|:-------|
| [B1_garmin_fit_test.stl](STL/cover_B_rail/B1_garmin_fit_test.stl) | Fit test for your bike mount, sides A and B | Any | 100% |
| [B2_rail_cover_grey.stl](STL/cover_B_rail/B2_rail_cover_grey.stl) | Back cover with rail | Grey | 100% |
| [B3_belt_clip_black.stl](STL/cover_B_rail/B3_belt_clip_black.stl) | Belt clip, for belts up to 40 mm | Black | 100%, with brim |
| [B4_garmin_mount_black.stl](STL/cover_B_rail/B4_garmin_mount_black.stl) | Garmin-style quarter-turn mount, side A size | Black | 100%, with brim |
| [B4_garmin_mount_loose_fit_black.stl](STL/cover_B_rail/B4_garmin_mount_loose_fit_black.stl) | The same mount, side B size | Black | 100%, with brim |
| [B5_latches_x2_grey.stl](STL/cover_B_rail/B5_latches_x2_grey.stl) | Two latches, one per fitting | Grey | 100% |

For the bike mount, print `B1` first and try both sides in your own mount. Then print only one of the two `B4` files: the one for the side that fits.

### Optional

| File | Part | Colour | Infill |
|:-----|:-----|:-------|:-------|
| [test_corner_black.stl](STL/optional/test_corner_black.stl) | Fit check for USB, keys and RESET. Not part of the device | Any | 30% |
| [raised_logo_black.stl](STL/optional/raised_logo_black.stl) | Raised logo, glued into the engraving | Black | 100% |

## Safety

* PLA softens at around 55 to 60 °C and there is a LiPo battery inside. Do not leave the device in the sun or in a car, and do not charge it there.
* Use a protected LiPo cell, and check its polarity with a multimeter before you connect it.
* The case is not waterproof.
* Do not hang the device from its lanyard ring: it has not been tested for that load.
* On a bike, always add a short tether from the lanyard ring to the handlebar, as a backup only. Neither the ring nor the mount has been tested for that use.
