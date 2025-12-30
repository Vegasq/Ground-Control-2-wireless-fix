# Ground Control II - Wireless Device Crash Fix

A fix for Ground Control II (2004) that prevents the game from crashing on startup when wireless USB devices (keyboards, mice, controllers) are connected.

## The Problem

Ground Control II crashes immediately on startup if certain wireless USB devices are connected to your PC. The only workaround was to physically unplug wireless devices before launching the game.

**Reference:** [PCGamingWiki - Ground Control II](https://www.pcgamingwiki.com/wiki/Ground_Control_II)

## The Solution

This fix provides a replacement `dinput.dll` that prevents the crash while maintaining full input functionality. Simply drop it in your game folder.

## Installation

1. Download `dinput.dll` from [Releases](../../releases)
2. Copy it to your Ground Control II game folder (where `gcii.exe` is located)
3. Play the game with your wireless devices connected

To uninstall, simply delete `dinput.dll` from the game folder.

## Technical Details

The crash occurs in Windows' DirectInput library during HID device enumeration. When the game calls `EnumDevicesA`, the system's `dinput.dll` enumerates all HID devices, which crashes on certain wireless device configurations.

This fix:
- Intercepts `EnumDevicesA` and returns only keyboard/mouse (avoids HID enumeration crash)
- Intercepts `GetDeviceInfo` (avoids a secondary crash)
- Forwards all other DirectInput calls to the real `dinput.dll` for proper input handling

It's a hybrid proxy - stubbing only the problematic functions while forwarding everything else to maintain full compatibility.

## Building from Source

Requires Visual Studio Build Tools with C++ workload.

1. Open **Developer Command Prompt for VS**
2. Navigate to the source directory
3. Run:
   ```batch
   build.bat           # Debug build (with logging)
   build.bat release   # Release build (no logging)
   ```

### Source Files

| File | Description |
|------|-------------|
| `dinput_impl.c` | Main implementation |
| `dinput.def` | DLL export definitions |
| `build.bat` | Portable build script |

## Debug Build

The debug build creates `dinput_debug.log` next to the game executable, useful for troubleshooting. The release build has no logging overhead.

## Compatibility

- **Game:** Ground Control II (2004)
- **OS:** Windows 10/11
- **Architecture:** 32-bit (x86) - matches the game
- **Game store:** Works in both GOG and Steam versions

## License

MIT License - see [LICENSE](LICENSE)

## Credits

- Mykola Nick Yakovliev
- Fix developed with assistance from Claude (Anthropic)
