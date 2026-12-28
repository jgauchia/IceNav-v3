## Waveshare ESP32-P4 4.3" case

This is a 3D printed case for the [Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3](https://www.waveshare.com/product/esp32-related/displays/lcd-mipi/esp32-p4-wifi6-touch-lcd-4.3.htm) board, with room for a GPS module, sensors and a LiPo battery. It measures 148 mm tall with the antenna tower (126 mm without it), 76 mm wide and 29 mm deep.

> **Prototype design.** The front and the test corner have been fitted to a real board. The complete device, with prototype board, sensors and battery, has not been verified. Measure your own parts before you print.

## Build instructions

The full guide is in [IceNav_4.3_Build_Instructions.pdf](IceNav_4.3_Build_Instructions.pdf): what to buy, what to measure, the assembly step by step and the wiring.

## Parts to print

| File | Part | Colour | Infill |
|:-----|:-----|:-------|:-------|
| [1_front_grey.stl](STL/1_front_grey.stl) | Front with engraved logo | Grey | 30% |
| [2_back_cover_grey.stl](STL/2_back_cover_grey.stl) | Back cover | Grey | 30% |
| [3_inner_frame.stl](STL/3_inner_frame.stl) | Inner frame, holds the display | Any | 60% |
| [4_clamps_x2.stl](STL/4_clamps_x2.stl) | Two clamps for the inner frame | Any | 100%, with brim |
| [5_keys_x2_black.stl](STL/5_keys_x2_black.stl) | POWER and BOOT keys | Black | 100%, with brim |
| [6_outer_frame_black.stl](STL/6_outer_frame_black.stl) | Outer frame with antenna tower | Black | 30% |
| [optional_test_corner_black.stl](STL/optional_test_corner_black.stl) | Fit check for USB, keys and RESET. Not part of the device | Any | 30% |
| [optional_raised_logo_black.stl](STL/optional_raised_logo_black.stl) | Raised logo, glued into the engraving | Black | 100% |

Print one copy of each file in PLA, with 4 walls, without supports and oriented as supplied. Start with the front and check that the display fits before you print the rest.

## Safety

* PLA softens at around 55 to 60 °C and there is a LiPo battery inside. Do not leave the device in the sun or in a car, and do not charge it there.
* Use a protected LiPo cell, and check its polarity with a multimeter before you connect it.
* The case is not waterproof.
* Do not hang the device from its lanyard ring: it has not been tested for that load.
