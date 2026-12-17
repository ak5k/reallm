# ReaLlm

## REAPER Low latency monitoring plug-in extension

Cubase/Logic style low latency monitoring mode for REAPER. While enabled, restricts PDC latency ('plugin delay') to one block/buffer size by bypassing plugins from input monitored signalchains. Re-enables plugins once signalchain is no longer input monitored, or ReaLlm is disabled. While ReaLlm is enabled, disabled plugins can be re-enabled manually, and ReaLlm will consider them 'safed' and leave them untouched, unless they're again manually re-disabled. Remembers 'safed' plugins per REAPER project. Leaves already disabled plugins untouched. Track with names containing "Llm" are treated as monitored inputs.

Use `ReaLlm: REAPER Low latency monitoring` REAPER action list toggle to enable/disable low latency monitoring. Or map a toolbar, keyboard and/or MIDI shortcut for the action.

Also provides REAPER API functions for ReaScripting.
API documentation available in REAPER Help > ReaScript documentation...

### CMake presets (Windows)

The shared `windows-msvc` configure preset intentionally does not pin a Visual Studio generator version.
Use either Visual Studio or Ninja:

Visual Studio (choose installed version at configure time):

```powershell
cmake --preset windows-msvc -G "Visual Studio 17 2022"
cmake --build --preset windows-msvc-release
```

Ninja:

```powershell
cmake --preset windows-msvc-ninja-release
cmake --build --preset windows-msvc-ninja-release
```

### Tests

After a build, `ctest --preset windows-msvc-ninja-debug` runs the unit tests. The integration tests in `src/reallm_test.lua` need Windows, PowerShell 7.6, and a portable REAPER, so CI does not run them:

1. Copy the REAPER program folder, for example to `D:\reaper-portable`, and create a `reaper.ini` there that contains the line `[REAPER]`.
2. Start it with `reaper.exe -newinst -cfgfile D:\reaper-portable\reaper.ini`. Without `-cfgfile`, REAPER can open your normal profile instead.
3. Select an audio device, turn off "Close audio device when stopped and application is inactive", and quit.

```powershell
./run-reaper-tests.ps1 -ReaperDir D:\reaper-portable -PluginPath build/windows-msvc-ninja-debug/reaper_reallm-x64.dll
```

### Installation

REAPER 7.06 or newer is recommended. ReaLlm loads in 5.75 and newer, but versions before 7.06 cannot report a track's PDC mode, and versions before 6.72 cannot ignore PDC.

Install from [ReaPack](https://reapack.com) or download [latest release](https://github.com/ak5k/reallm/releases/latest) for your computer architecture (e.g. `x64.dll` for 64-bit Windows PC or `arm64.dylib` for M1 Mac) and place it in your REAPER `UserPlugins` directory.

![image](https://i.imgur.com/iKHyQXb.gif)
