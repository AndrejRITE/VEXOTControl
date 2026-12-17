<div align="center">

# VEXOTControl

**Control and data-acquisition software for the VEXOT X-ray optics alignment station**

![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6)
![Language](https://img.shields.io/badge/C%2B%2B-20-00599C)
![UI](https://img.shields.io/badge/UI-wxWidgets-5A6270)
![Build](https://img.shields.io/badge/build-Visual%20Studio%202022-5C2D91)
![License](https://img.shields.io/badge/license-proprietary-lightgrey)

*Rigaku Innovative Technologies Europe s.r.o.*

</div>

---

## Overview

VEXOTControl drives the motorized stages that hold the X-ray optics and the detector, records X-ray
spectra with a KETEK silicon drift detector, and runs automated position scans. At each point of a
scan it moves one axis, acquires and saves a spectrum, and finally reports where the signal was
strongest. The built-in **Scan Explorer** then fits a peak to the signal of a chosen element line
across the whole scan, giving a precise, element-specific best position for the optics.

![The VEXOTControl main window](VEXOTControl/help/images/main_window.png)

## Features

### Hardware control
- **Standa motorized stages** (XIMC) over USB or Ethernet: eight axes in three groups &mdash;
  Detector X/Y, Optics X/Y/Z/Pitch/Yaw and Aux X.
- Absolute moves, relative steps, centring, homing and an always-visible **Stop all motors** button.
- Range checking, move timeouts and position read-back after every move.
- **KETEK DPP2 SDD detector** (Handel API): single shots, continuous live capture, adjustable
  exposure, and live readout of firmware, gain, threshold and all detector temperatures.
- **Workstations** defined in JSON files map motor serial numbers and steps/mm to each axis and
  bind the expected detector serial number to the station.

### Measurements
- One-axis scans with start / step / finish, live validation of the input and an estimate of the
  point count and duration.
- Automatic position verification with up to 10 retries per point (tolerance derived from the step).
- Every point saved as a ProSpect-compatible `.mca` spectrum plus a PNG of the plot.
- Summary table, max/sum and temperature graphs, a JSON scan description and a detailed timing log.
- Progress, elapsed and remaining time in the status bar and on the Windows taskbar button.

### Spectrum plot
- Zoom, pan, box zoom, logarithmic scale and a draggable overview strip of the full spectrum.
- Up to 10 markers that pair into regions showing total and background-corrected net counts.
- Automatic peak labelling with the nearest X-ray emission lines.
- A reference spectrum loaded from any `.mca` file, aligned by energy.
- Export of the visible data to CSV and of the plot to a 1920 &times; 1080 PNG.

### Scan Explorer
- Heatmap of every spectrum in a scan (position &times; energy, logarithmic colour scale).
- Energy band chosen from an element-line list (with favourites) or by dragging on the heatmap,
  with optional background subtraction.
- Gaussian fit of the band's count rate versus position: best position, uncertainty, FWHM and R&sup2;.
- Follows a running measurement live and refines the fit as new points arrive.
- One-click move of the scanned axis to the fitted position, and a printable PNG report.

![Scan Explorer](VEXOTControl/help/images/scan_explorer.png)

### Usability
- Built-in, searchable **User Guide** (F1) that works offline.
- Light and dark themes, persistent window layout and settings.
- Keyboard shortcuts for every main action.
- Daily log files retained for 30 days, reachable from the Help menu.

## Installation

Releases are published on the repository's **Releases** page as a signed Windows installer
(`VEXOTControlInstaller_v<version>_win_x64.exe`) and a portable `.7z` archive.

1. Run the installer. It installs to `%LOCALAPPDATA%\Programs\VEXOTControl` and can optionally
   install the required Microsoft Visual C++ 2010, 2013 and 2015&ndash;2022 x64 redistributables.
2. Connect the KETEK detector by USB and the Standa motor controller by USB or Ethernet.
3. Start VEXOTControl. In the **Settings** dialog choose the workstation and, for Ethernet motors,
   the controller IP address, then press **OK** to connect.

Upgrades keep the user's detector configuration (`KetekConfig.json`) and settings.

## Usage at a glance

1. **Connect** &mdash; check that the status bar shows the detector serial number and the connected motors.
2. **Explore** &mdash; set the exposure, press **Start live** and move the stages by hand.
3. **Scan** &mdash; pick an output folder, choose the scan axis and its start, step and finish,
   then press **Start measurement**.
4. **Analyse** &mdash; open **File &rarr; Scan Explorer** (Ctrl+E), select the element line and move
   the axis to the fitted best position.

A coarse scan over a wide range followed by a fine scan around the best point usually gives the
best result. The complete workflow, every control, the output file formats and troubleshooting
are described in the [User Guide](VEXOTControl/help/UserGuide.html).

### Keyboard shortcuts

| Keys | Action | Keys | Action |
|---|---|---|---|
| `F1` | User Guide | `Ctrl+O` | Open reference spectrum |
| `F2` | Application version | `Ctrl+E` | Scan Explorer |
| `F6` | Settings | `Ctrl+Shift+S` | Single shot |
| `F11` | Maximize / restore | `Ctrl+Shift+L` | Start / stop live capture |
| `Ctrl+Q` | Quit | `Ctrl+Shift+M` | Start / stop measurement |

### Files and locations

| Location | Contents |
|---|---|
| Output folder | Spectra (`.mca` + `.png`), `measurement_<date>.txt/.bmp/.json`, `temperature_<date>.bmp`, `measurement_timing_<date>.csv`, single shots |
| `%APPDATA%\VEXOTControl\VEXOTControl.ini` | User settings: workstation, controller address, exposure, energy range, theme, window layout |
| `<install dir>\src\*.json` | Workstation definitions (station, detector serial, motor serial and steps/mm per axis) |
| `<install dir>\KetekConfig.json`, `KETEK.ini` | Detector configuration |
| `<install dir>\table.txt`, `keyfile.sqlite` | Files required by the motor controller library |
| `%LOCALAPPDATA%\VEXOTControl\logs\` | Daily logs `VEXOTControl_YYYY-MM-DD.log` |

## Building from source

### Prerequisites

| Requirement | Notes |
|---|---|
| Windows 10/11 x64 | |
| Visual Studio 2022 | *Desktop development with C++* workload, platform toolset **v143**, C++20 |
| [vcpkg](https://github.com/microsoft/vcpkg) | Manifest mode with Visual Studio integration (`vcpkg integrate install`) |
| Standa XIMC SDK | Environment variable `XIMC_LATEST` pointing to the SDK root (headers, `win64\libximc.lib`, `bindy.lib`) |
| KETEK Handel SDK | Environment variable `KETEK_LATEST` pointing to the SDK root (`inc\`, `lib\handel.lib`) |

Third-party libraries resolved by vcpkg from [`vcpkg.json`](vcpkg.json):
**wxWidgets** (with WebView), **OpenCV 4**, **nlohmann-json** and **RapidXML**.
Icons come from the bundled Material Design / Font Awesome / Fluent UI art providers in `include/MaterialDesign`.

### Build

1. Clone the repository and set the `XIMC_LATEST` and `KETEK_LATEST` environment variables.
2. Open `VEXOTControl.sln` in Visual Studio 2022.
3. Select the **Release | x64** configuration and build. vcpkg restores the dependencies on the first build.
4. To run from the build folder (`bin\x64\Release`), place the XIMC (`bindy.dll`, `libximc.dll`,
   `xiwrapper.dll`) and KETEK (`handel.dll`, `xia_usb2.dll`, `xw.dll`) runtime DLLs and the files
   `KETEK.ini`, `KetekConfig.json`, `table.txt`, `keyfile.sqlite` and the `src` folder next to the executable.

From a Developer PowerShell:

```powershell
msbuild VEXOTControl.sln /p:Configuration=Release /p:Platform=x64
```

### Release pipeline

[`CreateRelease.ps1`](CreateRelease.ps1) produces a complete release:

1. Preflight checks of the toolchain, SDKs, runtime files and redistributables.
2. Versioned Release build &mdash; the version is `MAJOR.MINOR.BUILD`, where `MAJOR`/`MINOR` come from
   `VEXOTControl/cMain.h` and `BUILD` is the Git commit count.
3. Staging of runtime DLLs and configuration files, a `.7z` archive and an Inno Setup installer
   built from [`CreateInstaller.iss`](CreateInstaller.iss).
4. Code signing of the installer ([`CodeSign.ps1`](CodeSign.ps1), PowerShell 7+), SHA-256 checksums
   and release notes.
5. Publication as a GitHub release (tag `v<version>`) and a copy to the shared release folder.

Additional tools: 7-Zip, Inno Setup 6 and an authenticated GitHub CLI. Individual steps can be
skipped with `-SkipSigning`, `-SkipGitHub` and `-SkipOneDrive`:

```powershell
pwsh -File .\CreateRelease.ps1 -SkipSigning -SkipGitHub -SkipOneDrive
```

> **Note:** the repository's `post-commit` hook pushes every commit and runs this pipeline
> automatically, so each commit produces a new release.

## Project structure

```text
VEXOTControl/
|-- VEXOTControl.sln            Visual Studio solution
|-- vcpkg.json                  vcpkg dependency manifest
|-- CreateRelease.ps1           Build, package, sign and publish
|-- CreateInstaller.iss         Inno Setup installer template
|-- CodeSign.ps1                Installer code signing
|-- License.txt                 License agreement
|-- include/MaterialDesign/     Icon art providers for wxWidgets
|-- redist/                     Visual C++ redistributables bundled with the installer
`-- VEXOTControl/
    |-- cApp.*                  Application entry point
    |-- cMain*.cpp, cMain.h     Main window: capture, motors, settings file, right panel
    |-- cPreviewPanel.*         Spectrum plot
    |-- cSettings.*             Settings dialog (workstation and connections)
    |-- MeasurementWorker.cpp   Scan execution
    |-- CaptureThreads.cpp      Live capture, progress and motor-move threads
    |-- Ketek.*                 KETEK detector interface (Handel)
    |-- Motor.*                 Standa motor interface (XIMC)
    |-- ScanData.*, ScanExplorer.*, GaussianFit.h   Scan loading, analysis and fitting
    |-- XRayLines.h             X-ray emission line table
    |-- HelpViewer.*            Built-in User Guide viewer
    |-- AppLog.h                Logging
    |-- help/                   User Guide (HTML, compiled into the executable) and images
    `-- src/                    Workstation JSON files, icons and sample data
```

### Contributing notes

- Keep `.cpp` and `.h` files ASCII-only (the build does not use `/utf-8`); use `\uXXXX` escapes for
  non-ASCII characters.
- The User Guide is plain HTML 3.2 compiled into the executable as a resource; see the comment at the
  top of `VEXOTControl/help/UserGuide.html` before editing it, and rebuild afterwards.

## License

Copyright &copy; Rigaku Innovative Technologies Europe s.r.o. All rights reserved.

This is proprietary software. Redistribution, reverse engineering, decompilation or modification
are not permitted without a separate written agreement. See [License.txt](License.txt) for the full terms.
