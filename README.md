# Color Calibration for OpenRGB

Makes the same color look the same on every part of your PC. Match the odd one out by eye once. From then on every color sent to it is corrected, whether it comes from the Devices tab, a profile or an effect.

Needs 64-bit OpenRGB 1.0 or 1.1 (plugin API 5). It will not load in 0.9 or the release candidates.

## Install on Windows

1. Close OpenRGB completely, including the tray icon.
2. Run `build-windows.bat`. The first run downloads Qt into this folder. The script tells you what to install if the Microsoft C++ build tools or Python are missing.
3. Start OpenRGB. If it asks or the tab is missing, enable the plugin under Settings > Plugins.

No build tools? Put this folder in a GitHub repository. The included workflow builds the DLL, and you download it from the Actions tab and copy it to `%APPDATA%\OpenRGB\plugins`.

## Match your devices

1. Stop running effects and open the **Color Calibration** tab.
2. Press **Start matching**. Everything turns white.
3. Select the RAM. If it looks too yellow, click **Yellow** until it matches the rest. Hold the button to go faster.
4. Check gray and the other colors. If only gray is off, adjust **Midtones**.
5. With identical sticks, press **Copy to identical devices**.
6. Press **Done matching**. Your lighting comes back, corrected.

Parts connected to motherboard headers appear under the motherboard and can each have their own setting.

## Good to know

- Correcting a yellow cast means turning red and green down, so the RAM gets a little dimmer. LEDs cannot go past full power. If it is now too dim, lower the brightness of the others.
- Effects built into the hardware that pick their own colors, such as Rainbow, cannot be corrected. Single-color hardware modes can.
- OpenRGB has to be running, so turn on **Settings > Minimize on Close** to keep it in the tray.
- It does not work with the OpenRGB **system service**. If the Color Calibration tab lists no devices but the Devices tab does, the service is controlling your hardware. Stop and disable it from an admin terminal (`Stop-Service OpenRGB`, `Set-Service OpenRGB -StartupType Disabled`) and run OpenRGB as administrator instead.
- If you load a profile when OpenRGB exits, that profile is applied after plugins shut down, so it is not corrected.
- A corrected device is replaced in the device list by a stand-in. If an effect stops covering it, select it again in the Effects plugin.
- After changing a device's calibration, old profiles keep working. You do not need to save them again.

Settings are stored in `ColorCalibration.json` in OpenRGB's configuration folder. Back it up to keep your calibration if you reinstall Windows. To undo everything, press Reset on each device or disable the plugin.

## Effects

Pair it with the [OpenRGB Effects Plugin](https://openrgb.org/plugin_effects.html) for synced animations. Effect colors are corrected too.

## License

GPL-2.0-or-later. `sdk/` holds unmodified headers from OpenRGB 1.1 and nlohmann/json (MIT).
