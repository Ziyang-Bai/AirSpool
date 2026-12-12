# AirSpool

AirSpool exposes Windows print queues as IPP/AirPrint printers. It is a native C++17 application for Windows 7 SP1 through current Windows releases, with separate x86 and x64 builds.

## Components

- `airspool-core`: configuration, logging, Windows queue discovery/capabilities, IPP codec, persistent jobs, and the versioned control protocol. No wxWidgets dependency.
- `airspool-runtime`: bounded HTTP/1.1 transport, IPP printer/job operations, job intake, and embedded DNS-SD/mDNS publication.
- `airspool-render`: Windows Imaging Component JPEG/PNG decoding, PDFium PDF rendering, Apple Raster (`image/urf`) decoding, DEVMODE mapping, and GDI printing.
- `AirSpoolService.exe`: machine-wide Windows service. It owns networking, discovery, configuration, logs, spool files, and print jobs.
- `AirSpool.exe`: unprivileged wxWidgets configuration client. It communicates with the service through `\\.\pipe\AirSpool.Control.v1`; closing it does not stop sharing or printing.

AirSpool does not require Apple Bonjour. Apple mDNSResponder is compiled into the service from the pinned source under `third_party/mdnsresponder`.

## Supported protocol and print features

- HTTP/1.1 GET and POST
- `Content-Length`, `Expect: 100-continue`, and chunked request bodies
- IPP 1.1 and IPP 2.0 encoding
- Get-Printer-Attributes
- Validate-Job
- Print-Job
- Get-Job-Attributes
- Get-Jobs
- Cancel-Job
- `_ipp._tcp` and `_universal._sub._ipp._tcp` DNS-SD publication
- PDF, JPEG, PNG, and baseline Apple Raster (`W8,SRGB24,CP1,RS300`)
- Media, portrait/landscape, copies, monochrome/color, resolution, and automatic duplex mapping through validated `DEVMODEW`; duplex is advertised only when Windows Bidi confirms an installed duplex unit
- Toner/ink consumable names, types, colors, and levels through the Windows Bidi spooler schema when the printer driver exposes `\Printer.Consumables`

HTTP/IPP is currently unauthenticated plaintext intended for a trusted local network. TLS, HTTP authentication, Internet exposure, and PWG Raster are not implemented.

## Machine-wide state

The service stores state below `%ProgramData%\AirSpool`:

```text
AirSpool/
├── airspool.ini
├── logs/
│   └── airspool.log
├── jobs/
├── output/
└── spool/
```

`airspool.ini` is strict UTF-8 without a BOM:

```ini
[airspool]
schema_version=1

[server]
listen_port=631

[logging]
level=info

[printer:lenovo-lj2200]
queue_name=Lenovo LJ2200
uuid=11111111-1111-1111-1111-111111111111
enabled=true
```

The service is the only writer. The GUI changes settings through the local named pipe. Logs rotate at 5 MiB and retain three previous files.

The GUI **Logging** button opens a modeless, read-only view of the latest
512 KiB of `airspool.log`. It refreshes once per second, can keep the newest
entry visible with **Auto-scroll**, and provides a confirmed **Clear** action
that truncates only the current log through the service control pipe.

For a stale or conflicting Apple discovery record, select the shared printer
and use **Reset AirPrint identity**. After confirmation, the service generates
a new persisted UUID and republishes the queue as
`AirSpool - <Windows queue name>` without changing its IPP resource path.

Queues that use the Windows `PORTPROMPT:` PDF port cannot display a Save
dialog from the noninteractive service session. AirSpool supplies an automatic
destination instead and stores those PDFs under
`%ProgramData%\AirSpool\output`.

## Prerequisites

- CMake 3.16 or later
- Visual Studio with Desktop development with C++ and a Windows SDK
- wxWidgets 3.2.x Unicode libraries matching the Visual Studio toolset, architecture, and configuration
- PDFium binary package based on Windows 7-era Chromium/PDFium revision `79a701c672ce3592fc02921ad8efd50992652cde`

The verified PDFium package corresponds to Chromium build 5323. `PDFIUM_ROOT` must contain `bin/pdfium.dll`; CMake copies the architecture-matched DLL beside the service and rendering tests. AirSpool does not download wxWidgets or PDFium while configuring, building, or running.

## Automated builds

The Windows workflow builds and tests Win32 and x64 on branch pushes and
pull requests. Both jobs use wxWidgets 3.2.8.1 and PDFium 5323. Each produces
a ZIP with the applications, runtime DLLs and licenses.

Every push to the default branch updates the rolling `nightly` prerelease
as soon as both builds and tests pass for the current branch tip. You can
also trigger it with **Windows → Run workflow** on the default branch.
Download `AirSpool-Win32.zip` or `AirSpool-x64.zip` and extract the
entire archive. **About** in the main window shows the application version
and architecture.

## Build Win32

From PowerShell, set the dependency paths to architecture-matched builds:

```powershell
$wxRoot = "C:/deps/wxWidgets-3.2.x"
$pdfium = "C:/deps/pdfium-win-x86"

cmake -S . -B build -A Win32 `
  -DwxWidgets_ROOT_DIR="$wxRoot" `
  -DwxWidgets_LIB_DIR="$wxRoot/lib/vc_lib" `
  -DwxWidgets_CONFIGURATION=mswu `
  -DwxWidgets_USE_REL_AND_DBG=OFF `
  -DPDFIUM_ROOT="$pdfium"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Outputs are written to `build/Release`. In addition to the three AirSpool
executables and `pdfium.dll`, CMake copies the architecture-matched MSVC and
Universal CRT app-local runtime DLLs into the same directory. Copy or archive
the complete `Release` directory; copying only `AirSpool.exe` causes errors
such as a missing `MSVCP140.dll` on a clean machine.

## Build x64

```powershell
$wxRoot = "C:/deps/wxWidgets-3.2.x"
$pdfium = "C:/deps/pdfium-win-x64"

cmake -S . -B build64 -A x64 `
  -DwxWidgets_ROOT_DIR="$wxRoot" `
  -DwxWidgets_LIB_DIR="$wxRoot/lib/vc_x64_lib" `
  -DwxWidgets_CONFIGURATION=mswu `
  -DwxWidgets_USE_REL_AND_DBG=OFF `
  -DPDFIUM_ROOT="$pdfium"
cmake --build build64 --config Release
ctest --test-dir build64 -C Release --output-on-failure
```

If the wxWidgets tree contains matching Debug and Release libraries, omit `wxWidgets_CONFIGURATION` and `wxWidgets_USE_REL_AND_DBG`.

## Core-only build

This configuration does not discover or link wxWidgets or PDFium:

```powershell
cmake -S . -B build-core -A x64 `
  -DAIRSPOOL_BUILD_GUI=OFF `
  -DAIRSPOOL_BUILD_SERVICE=OFF
cmake --build build-core --config Release --target `
  airspool-core-tests airspool-config-tests airspool-ipp-tests airspool-control-tests
ctest --test-dir build-core -C Release `
  -R "printer-backend|config-logger|ipp-codec|control" `
  --output-on-failure
```

## Service installation

Keep the complete Release directory together, then launch `AirSpool.exe`. This includes `AirSpoolServiceControl.exe`, `AirSpoolService.exe`, `pdfium.dll`, `msvcp140.dll`, `vcruntime140.dll`, `ucrtbase.dll`, and the `api-ms-win-*.dll` app-local Universal CRT files.

The GUI shows the current SCM state and provides **Start service**, **Stop service**, and **Restart service** buttons. If the service is not installed, **Start service** requests UAC elevation through the dedicated `AirSpoolServiceControl.exe` helper, copies the service plus every packaged runtime DLL to `%ProgramFiles%\AirSpool`, creates the automatic `AirSpool` service under `NT AUTHORITY\LocalService`, installs program-scoped inbound TCP and UDP 5353 firewall rules, and starts it. Starting a stopped service or restarting an existing service refreshes the installed binaries, runtime DLLs, and firewall rules. The helper waits for the operation and reports failures; the main GUI remains unprivileged.

Select a printer and enable **Share via AirPrint**.

For local diagnostics without installing the service:

```powershell
./AirSpoolService.exe --console
```

Stop the console host with Ctrl+C. Remove an installed service with:

```powershell
sc.exe stop AirSpool
sc.exe delete AirSpool
```

The LocalService account can use machine-installed queues visible to that account. Per-user connected network queues must be installed for the service account or the service must be configured to run under a dedicated account with the required printer/network credentials.

## Third-party software

- wxWidgets is an external GUI build dependency.
- PDFium is an external runtime/rendering dependency under its BSD-style license.
- The vendored mDNSResponder source retains its upstream `LICENSE`; only the Windows responder/core subset is compiled, and no Bonjour daemon or DLL is installed.

## License

AirSpool is licensed under the Apache License 2.0. See `LICENSE`.
