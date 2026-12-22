# USB Display

Use an Android tablet as an extra Windows monitor over a USB cable, with touch. It needs no network and no USB debugging.

- **Touchscreen:** while the tablet is your extra monitor, you can use its touchscreen to control Windows: tap, swipe, press and hold, and use several fingers at once.
  - **Zoom:** pinch two fingers together or spread them apart.
  - **Scroll:** swipe up or down on a page.
  - **Move around:** drag with two fingers, for example on a zoomed page or a map.
  - Windows handles these gestures, so they work in apps that support touch, such as web browsers.
- **Duplicate desktop:** if Windows duplicates the tablet with another monitor, the tablet shows that monitor, and its touchscreen controls it.
- The extra monitor exists only while the tablet is connected. When it is unplugged, Windows moves the windows back to the other screens.
- HEVC video is encoded by the graphics chip. The cursor is sent separately so it stays responsive.

## Install

1. Install `USBDisplay-tablet.apk` on the tablet (Android 11 or newer).
2. Run `USBDisplay-PC-Setup-0.5.exe` on the PC (64-bit Windows 11, admin rights) and follow the steps to pair the tablet.
3. Start **USB Display** from the Start menu. Its icon next to the clock has the status, **Start with Windows** and Exit.

While paired, the tablet uses the WinUSB driver on that PC, so it does not appear in File Explorer. Uninstalling is meant to restore this.

### Duplicate is missing in Windows

If Windows display settings only offer **Extend** and **Disconnect** for the tablet, virtual resolution may be turned off for your other monitors. Windows seems to need it to duplicate the tablet with a monitor.

- **Check:** in the registry, look under `HKLM\SYSTEM\CurrentControlSet\Control\GraphicsDrivers\MonitorDataStore`. `VMSDisabled` = `1` means it is off for that monitor.
- **Fix:** turn it on with the Windows function `DisplayConfigSetDeviceInfo`, using `DISPLAYCONFIG_SUPPORT_VIRTUAL_RESOLUTION` with `disableMonitorVirtualResolution` set to `0`. On the PC where this was found, Duplicate appeared without a restart. Editing the registry value by hand is not tested.
- **Games:** the effect on games is not tested. Lower or stretched resolutions in full screen may look or feel different. To undo it, set the same field to `1`.

## How it works

| Folder | Contents |
|---|---|
| `pc/` | Tray app: screen capture, encoding, USB link, touch input, monitor switching |
| `android/` | Tablet app: decoding, cursor overlay, touch |
| `helper/` | Windows service that only switches the virtual monitor and pauses Windows' Wi-Fi search |
| `tests/` | Security checks for the Wi-Fi link |
| `setup/` | Single-file installer and uninstaller |
| `driver/` | Virtual Display Driver and its settings |

The PC switches the tablet to Android Open Accessory mode and talks to it through WinUSB.

## Wi-Fi (in development, not in a release yet)

Wi-Fi is optional and off by default. The cable is always used first.

1. On the PC, click the icon next to the clock and turn on **Use Wi-Fi when unplugged**. It shows a 12-character code.
2. Put the tablet and the PC on the same network: the same Wi-Fi or router, or the PC's own Mobile hotspot.
3. On the tablet, tap **Connect over Wi-Fi** and type the code. A tablet connected by cable gets it by itself.

This is done once per tablet. After that they find each other, without addresses to type. Guest and some company networks keep devices apart, and then this cannot work.

- Both sides prove that they know the code, every session uses new keys, and everything is encrypted (ECDH P-256, AES-256-GCM). Other devices get no answer.
- Windows searches for other networks once a minute, which can freeze the picture for seconds. USB Display pauses that search while it streams over the PC's own Wi-Fi, and turns it back on afterwards.
- If the PC can reach the tablet through its network cable, it uses that instead of its own Wi-Fi, so the picture crosses the air only once. On slow Wi-Fi it lowers the picture's data rate. Both are new and not yet tested with a tablet.
- Turning Wi-Fi off in the menu deletes the code and unpairs every tablet.

## Build

PC parts need Visual Studio with the C++ desktop tools and a Windows SDK. The tablet app needs a JDK, Android platform 36 and build-tools 36, but no Gradle. `android/build.sh` runs in Git Bash and expects this layout in the project folder (git ignores it), or wherever `TOOLCHAIN` points (an absolute path without spaces):

```
toolchain/jdk/<jdk folder>/
toolchain/bt/android-16/                      build-tools
toolchain/platform/android-36/android.jar
```

Build in this order, because setup packs the others. The results are in `dist/`.

```
bash android/build.sh
pc\build.bat
helper\build.bat
setup\build.bat
```

The first Android build creates `android/debug.keystore`, which git ignores. Keep a private backup: an APK signed with another key cannot update an installed app.

## Development

`main` is the stable version. New work happens on `develop`.

Development builds do not replace an installed USB Display: they have their own tablet app (**USB Display Dev**), log (`%LOCALAPPDATA%\USB Display Dev`) and settings. They share the tablet, virtual monitor and helper service with the installed version, so only one can run at a time.

1. Run `bash android/build.sh dev` and `pc\build.bat`, then install `dist/USBDisplay-tablet-dev.apk` on the tablet.
2. Exit the installed USB Display and replug the tablet.
3. Run `pc\out\USBDisplay-dev.exe`, or `pc\out\devconsole.exe` to see the log in a terminal.

For Wi-Fi without freezes, also run `helper\build.bat`, then `helper\dev-service.ps1 install` as administrator (`remove` undoes it).

To check the Wi-Fi security on one PC, run `bash tests/wifi/run.sh`.

Do not run a setup file built from `develop` on a PC that should keep the stable version, because setup replaces it.

## Testing

- **Tested:** the PC setup file also works on a second PC.
- **Not tested yet:** PCs that have both a graphics card and video output from the CPU (integrated graphics), other tablets, the uninstaller, and long sessions.

## To do

**Next**
- [ ] **Graphics chip choice:** pick the right chip on PCs with a graphics card and CPU video output, and fall back to another if it fails.
- [ ] **Problem report** in the tray menu that saves the logs and PC details in one file.

**Later, if needed**
- [ ] **Quality setting:** sharp, balanced or smooth. The resolution can already be changed in Windows Settings.
- [ ] **Touchpad mode:** use the tablet as a large touchpad for the other monitors.
- [ ] **Shortcut bar** on the tablet with buttons such as copy, paste and undo.
- [ ] **Portrait mode:** turn the Windows screen together with the tablet.
- [ ] **Pen support** with pressure and hover.

## Third-party

`driver/package/` contains the unmodified [Virtual Display Driver](https://github.com/VirtualDrivers/Virtual-Display-Driver) 26.12.3, MIT license (see `driver/package/LICENSE.txt`).
