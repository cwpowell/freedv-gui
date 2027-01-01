FreeDV with **network radios**: radio control, PTT and radio audio over one network connection, with no virtual audio
cables or serial ports. Based on W2MWS's client (W2MWS.27, not yet released there) and FreeDV 3.0.0. This is not an
official FreeDV or W2MWS release.

- **Elecraft K4**, directly (K4 Remote, plain or encrypted) or through K4 Companion
- **Elecraft K3**, through [k3panel](https://github.com/cwpowell/k3panel/releases) 1.10 or later
- **Yaesu FT-991A**, through [FT-991a-Companion](https://github.com/cwpowell/FT-991a-Companion/releases) 1.8.0 or later
- The radio's receive bandwidth can be set while FreeDV runs, and is put back afterwards

[How to set it up](https://github.com/cwpowell/freedv-gui/blob/tci/docs/NETWORK_RADIOS.md). Transmit into a dummy load
first.

**Which file**

- **macOS** (Apple silicon, and Intel): the `.dmg`. It isn't notarized, so macOS blocks it the first time. Open it once,
  then choose **Open Anyway** in System Settings > Privacy & Security.
- **Linux** (Ubuntu 22.04, 24.04 and later, x86_64): the `.AppImage`. Make it executable, then run it. If it says that
  FUSE is missing, install `libfuse2t64` (`libfuse2` on 22.04).
- **Windows 10 and 11** (x86_64): the `.exe` installer. It isn't signed, so SmartScreen may warn: choose **More info**,
  then **Run anyway**.

On a Mac the app is called **FreeDV**, and replaces any other app of that name in Applications. If you have an older
"FreeDV W2MWS" there, delete it: they share their settings. On Windows it installs as "FreeDV W2MWS", in place of
W2MWS's own version.

Used on the air from a Mac with all three radios. The Linux and Windows versions have not been tried with a real radio.
