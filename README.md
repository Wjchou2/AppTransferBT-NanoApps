

# Nano App Transfer
[![Watch the demo](https://img.youtube.com/vi/VBgl6ZICQyY/0.jpg)](https://www.youtube.com/watch?v=VBgl6ZICQyY) 

Install and update NanoApps on an iPod nano over Bluetooth. **Nano App Transfer** is the Mac sender. **App Transfer** is the Nano receiver. After installing the receiver once over USB, you can send other apps wirelessly.

## Requirements

- A seventh-generation iPod nano running firmware 1.1.2 (`39A10023`) with NanoApps installed.
- An Apple silicon Mac running macOS 15 or later.
- Bluetooth enabled on both devices and Bluetooth permission granted to Nano App Transfer on the Mac.

## Download and install NanoApps

If your iPod still runs stock firmware, install NanoApps first using the firmware image for your Nano’s 2012 or 2015 hardware revision and the matching disk files. [Upstream NanoApps installation guide](https://github.com/nfzerox/NanoApps#download-and-install-nanoapps)

1. Download and unzip the [App Transfer package](downloads/apptransfer.zip).
2. Connect the Nano over USB. In Finder, open the iPod’s disk and copy the entire `App Transfer.nanoapp` folder into its `Apps` folder.
3. Eject the Nano and open **App Transfer** from the Home screen.
4. Open [Nano App Transfer.app](downloads/Nano%20App%20Transfer.app/) on the Mac.

## Pair and connect

1. On the Nano, tap **Find Mac**, then select the Mac that’s running Nano App Transfer. The Nano starts listening. For a previously connected Mac, tap **Saved Mac**.
2. On the Mac, open **Device Setup…** and select the Nano under **Choose Device**. Use **Find Devices** if it isn’t listed.
3. For a first connection, click **Pair** in Device Setup and confirm the matching code on both screens. Then click **Connect** in the main window.

If discovery misses the Mac, enter the Bluetooth address shown in **Device Setup…** using **Mac Address** on the Nano. If discovery misses the Nano, enter its Classic Bluetooth address in the Mac’s **Nano Bluetooth address** field.

## Send, install, or update an app

1. In the Mac app, click **Choose App…** and select one of the following.

   | Choose | What the Mac sends |
   | --- | --- |
   | A `.nanoapp` folder | The ready-to-install package |
   | A ZIP containing one `.nanoapp` folder | The package inside the ZIP |
   | An individual NanoApps source folder, such as `apps/calculator` | A package built from source. Run `./start deps` in that checkout first. |

2. When the transfer finishes, check the app name on the Nano. Tap **Install** for a new app or **Update** for an existing one. An update replaces the package files in the existing app folder and preserves its other files and data.
3. Press Home to open the installed app. A current NanoApps runtime refreshes the Home screen automatically. If an older runtime still shows the previous catalog, restart the Nano or update its runtime over USB with `./start --local install --resident-only`.

If an update is interrupted, reopen **App Transfer** to let it recover from its backup. To uninstall an app, connect the Nano over USB, remove its `.nanoapp` folder from `Apps`, and eject.

## How it works

The Nano finds the Mac through a Bluetooth Low Energy advertisement. The app package travels over a paired Bluetooth Classic connection. The receiver checks the package before asking you to install it and identifies updates by the existing app’s ID.

## Source and builds

The receiver lives in [apps/apptransfer](apps/apptransfer/). To build its ZIP locally, run these commands from the repo root.

```sh
./start deps
./start package apptransfer
```

The ZIP is written to `build/packages/apptransfer.zip`. The Mac sender’s entry point is [nano_app_transfer.swift](tools/macos/nano_app_transfer.swift), and the prebuilt Mac app is in [downloads](downloads/).

Built on [NanoApps](https://github.com/nfzerox/NanoApps). See the [license](LICENSE).
