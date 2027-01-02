# ReaLlm

## REAPER Low latency monitoring plug-in extension

Cubase/Logic style low latency monitoring mode for REAPER. While enabled, restricts PDC latency ('plugin delay') to one block, the block/buffer size set in REAPER's audio settings, by bypassing plugins from input monitored signalchains. Re-enables plugins once signalchain is no longer input monitored, or ReaLlm is disabled. While ReaLlm is enabled, disabled plugins can be re-enabled manually, and ReaLlm will consider them 'safed' and leave them untouched, unless they're again manually re-disabled. Remembers 'safed' plugins per REAPER project. Leaves already disabled plugins untouched. Tracks with names containing "Llm" and tracks in touch, write, latch, or latch preview automation mode are also treated as monitored inputs.

Use `ReaLlm: REAPER Low latency monitoring` REAPER action list toggle to enable/disable low latency monitoring. Or map a toolbar, keyboard and/or MIDI shortcut for the action.

- Every track with plugins on a monitored route, including buses and the master, ignores PDC while monitored, unless a script calls `Llm_SetKeepPdc(true)`.
- Plugins in a track's input FX chain are left alone, and their latency does not count.
- The global automation override does not change which tracks count as monitored; a track's own automation mode does.
- Plugins that ReaLlm bypasses are renamed to `llm <name>`, and its changes appear as `ReaLlm` undo steps. An undo while ReaLlm is off keeps the plugins enabled, but can bring back a value set with `Llm_SetParameterChange`; turn ReaLlm on and off once to restore it.
- A plugin that its bypass envelope keeps enabled becomes 'safed', so it stays on even over the limit.
- ReaLlm is always off when REAPER starts. Turn it off before saving, rendering, or sharing a project. After reopening a project that was saved while it was on, turn it on and off once to restore the plugins.

Also provides REAPER API functions for ReaScripting.
API documentation available in REAPER Help > ReaScript documentation...

### Build and test

See [Build and test](https://github.com/ak5k/reaper-common/blob/main/docs/build.md).

### Installation

REAPER 7.06 or newer is recommended. ReaLlm loads in 5.75 and newer, but versions before 7.06 cannot report a track's PDC mode, and versions before 6.72 cannot ignore PDC. Versions before 6.79 cannot rename plugins, so there ReaLlm does not recognise copies of a plugin that it bypassed, and an undo while ReaLlm is off can bypass plugins again.

Install from [ReaPack](https://reapack.com) or [download the latest release](https://github.com/ak5k/reallm/releases/latest).

![image](https://i.imgur.com/iKHyQXb.gif)

## System requirements

See the [system requirements](https://github.com/ak5k/reaper-common/blob/main/docs/system-requirements.md) of the released files, and how to [install](https://github.com/ak5k/reaper-common/blob/main/docs/system-requirements.md#install) them.
