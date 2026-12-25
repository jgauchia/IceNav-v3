# Contributing to IceNav-v3

Thanks for your interest in contributing to IceNav-v3. This document explains how to set up the environment, project conventions, and the process for submitting changes.

> Note: IceNav-v3 is under active development and some parts (PMTiles maps, new board support) are marked as experimental. Keep this in mind when opening PRs.

## Before you start

- Check the [open issues](https://github.com/jgauchia/IceNav-v3/issues) and [PRs](https://github.com/jgauchia/IceNav-v3/pulls) to avoid duplicating work.
- For larger changes (new board, new map format, module refactor), open an issue first to discuss the approach before investing time in code.
- For small fixes or documentation improvements, feel free to go straight to a PR.

## Development environment

IceNav-v3 uses [PlatformIO](https://platformio.org/) as its build system.

1. Install PlatformIO (VSCode extension or standalone CLI).
2. Install [git](https://git-scm.com/).
3. Clone the repository:
   ```
   git clone https://github.com/jgauchia/IceNav-v3.git
   ```
4. Check `platformio.ini` for the available environments (one per supported board).
5. Build and upload firmware to your board:
   ```
   pio run -e <environment> --target upload
   ```
6. Upload assets (icons, fonts) to the filesystem from the `data/` directory:
   ```
   pio run -e <environment> --target uploadfs
   ```

## How to add support for a new board

This is one of the most common types of contribution to the project. General steps:

1. Create a definition file in `boards/` with the board's specs (flash, PSRAM).
2. Add a new `[env:BOARD_NAME]` environment in `platformio.ini` with the corresponding build flags.
3. Adjust GPS, screen, and sensor pinout in `hal.hpp`.
4. Add the panel header in `lib/panel/` and its entry in `lib/panel/panelSelect.hpp`, or reuse a generic panel through its build flag (next step); without a panel the build stops.
5. For a generic screen, select its build flag (see the supported drivers table in the README: `-DILI9488_XPT2046_SPI`, `-DILI9488_FT5x06_SPI`, `-DILI9488_NOTOUCH_8B`, `-DILI9488_FT5x06_16B`, `-DILI9341_XPT2046_SPI`, `-DILI9341_NOTOUCH_SPI`).
6. If the board shares an SPI bus between screen and SD, add `-DSPI_SHARED`.
7. If it has an accessible BOOT button (set `BOARD_BOOT_PIN` in `hal.hpp`), you can enable `-DPOWER_SAVE`.
8. Test on real hardware before submitting the PR: screen, touch, GPS, and at least one sensor if the board includes one.

Indicate the support status in the PR (`✔️ YES` or `🚧 TESTING`) based on the level of validation performed, following the boards table in the README.

## Code conventions

### C++ style

The project has strict naming and formatting rules. Code that doesn't follow them will be rejected regardless of functionality:

- **Braces (Allman):** opening brace on its own line. Never use braces for single-line control flow.
- **Variables:** one variable per line. Underscores in variable names (`my_var` or `var_`) are forbidden.
- **Functions and methods:** new functions/methods use camelCase with word splitting (e.g., `changeDirectoryHandler`, `notFoundHandler`). snake_case is forbidden for new functions.
- **Comments:** English only, single line, and only when they add real value. Never state what the code does.
- **Documentation:** A function defined in a `.cpp` is documented there, not in its header. Symbols that only exist in a header (types, members, constants, pure virtual, inline and template functions) are documented in the `.hpp`. The Doxygen file header (`@file`, `@author`, `@brief`, `@version`, `@date`) is kept in both `.cpp` and `.hpp`. Leave `@version` and `@date` alone: a script sets them in every file for each version. New files copy both from any other file.

### Folder layout

- `include/` — hardware pin definitions (`hal.hpp`)
- `lib/` — internal project libraries, one folder per module with its headers and implementation
- `src/` — entry point (`main.cpp`) and `hal.cpp`
- `boards/` — per-board hardware definitions
- `data/` — filesystem assets (fonts, icons, web utils)
- `docs/` — user documentation linked from the README
- `tools/` — scripts for maps, SD card copies and code checks
- `test/` — tests that run on the PC; each file explains how to build it

Match the naming style of the module you're touching.

### Commit messages

Use conventional commits in the form `type: description`:

```
fix(maps): correct vector map rendering at tile margins
perf(display): persistent rotation buffer to stop per-frame churn
feat(diag): memory snapshot in boot report and CLI mem command
refactor(lvgl): migrate deprecated v8 APIs to 9.x names
```

Allowed types: `feat`, `fix`, `refactor`, `perf`, `chore`, `build`, `docs`, `test`, `style`.

### User preferences

If you add a new user preference (accessible via the `klist`/`kset` CLI commands), document its key, default value, and description following the format already used (see the `klist` table in [docs/cli.md](docs/cli.md)).

## Pull Request process

1. Fork the repository and create a descriptive branch (`feature/board-name`, `fix/vector-map-parsing`, etc.).
2. Make sure the project builds for at least the environment you modified:
   ```
   pio run -e <environment>
   ```
3. Run `./tools/check_layer_discipline.sh`. The CI runs it too and rejects interface, route, GPX, utility or map code that includes hardware headers.
4. Verify you haven't broken other environments if you touched shared code (`hal.hpp`, renderer, etc.).
5. Open the PR against `devel` with:
   - Description of the change and motivation
   - Board(s) it has been tested on
   - Screenshots if the change affects the UI
6. Wait for review. PRs touching multiple boards or the core rendering path may take longer to review.

Do not change the version in `platformio.ini`: the maintainer sets it when merging. While a version is in progress it ends in `-devel`; releases drop the suffix and reach `master` through a dedicated release PR. The changes of each version are listed in [CHANGELOG.md](CHANGELOG.md).

## How to report a bug

Always include:

- Board and environment used (`env:` from `platformio.ini`)
- Firmware version, shown on the splash screen, on the web file server page and in each boot line of `DIAG.log`. If it ends in `-devel`, add the commit you built (`git rev-parse --short HEAD`)
- Steps to reproduce
- Relevant logs: you can capture them via Serial or Telnet, and use `scshot` to attach a screenshot from the device if the bug is visual
- For memory-related issues, also include the output of the `mem` CLI command (boot profile is stored in `DIAG.log`)

## Areas where help is welcome

- Support for multiple IMUs and compass modules
- Vector map improvements and optimization
- New supported boards

If you'd like to contribute but aren't sure where to start, open an issue asking and you'll be pointed toward a task that matches your experience.

## Credits

Significant contributions are reflected in the "Credits" section of the main README.

---

Thanks for helping make IceNav-v3 better.