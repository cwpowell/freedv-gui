# Network radios

FreeDV can get everything it needs from the radio over one network connection: frequency and mode, PTT, received audio
and transmit audio. No virtual audio cables, serial ports or Hamlib are needed. You still choose your own speakers and
microphone under **Settings > RX Audio** and **TX Audio**.

Turn it on in **Settings > Radio > Network Radio (TCI or K4 Remote)**.

| Radio in the list | Connects to | Usual address and port |
| --- | --- | --- |
| Elecraft K4 (direct, K4 Remote) | the K4 itself | the K4's address, 9205, or 9204 encrypted |
| Elecraft K3 (TCI, k3panel) | k3panel 1.10 or later | 127.0.0.1, 40002 |
| Yaesu FT-991A (TCI, FT-991a-Companion) | FT-991a-Companion 1.8.0 or later | 127.0.0.1, 40003 |
| Elecraft K4 (TCI, K4 Companion) | K4 Companion | 127.0.0.1, 40001 |
| Other radio (TCI server, untested) | any other TCI server | as its maker says |

**Transmit into a dummy load first**, whichever radio you use.

## Through a panel (TCI)

Turn the TCI server on in the panel first: it's on the Bridge tab in both k3panel and FT-991a-Companion. (In the older
FT-991a-Companion, before version 2.0, it's at the bottom of the Audio tab.) The panel's TX level slider sets the
transmit drive. Turn it up until the radio's ALC just starts to move, then back a little.

## Elecraft K4, directly

Use the address and the remote password that you would in any K4 Remote program.

- **Encrypt** uses port 9204 and needs OpenSSL 3 on the computer. Most Linux systems have it. On a Mac, install it with
  MacPorts or Homebrew. On Windows, `libssl-3-x64.dll` and `libcrypto-3-x64.dll` have to be where FreeDV finds them,
  such as next to `freedv.exe`. Without encryption (9205), only the password is protected, so use 9204 or a VPN over
  the internet.
- **K4 audio:** "Uncompressed" takes about 400 kbit/s each way. "Opus" takes far less, and needs the Opus library on the
  computer.
- **Calibrate** finds the TX level. It puts the K4 into TEST mode, so that nothing goes on the air, and raises a tone
  until ALC holds at 5. Start the modem first. If the connection is lost meanwhile, check that TEST is off at the K4.
- While you transmit, FreeDV watches the K4's ALC, turns itself down if it's high, and stops if it stays high, if the
  K4 is in split, or if the K4's readings stay away for 5 seconds.

On a Mac, allow FreeDV under **System Settings > Privacy & Security > Local Network** if the K4 can't be reached.

## Receive bandwidth

FreeDV can set the radio's receive bandwidth when the modem starts, and put your own back when it stops. 2800 Hz suits
RADE. "Leave alone" is the default. A change that you make at the radio meanwhile is left as it is. Not available
through K4 Companion, whose TCI server has no command for it, and on the FT-991A it needs the panel's Raw CAT connection.

## Sideband

FreeDV sets data mode on the sideband that you choose. RADEV1 stations use LSB below 10 MHz (USB on 60 m) and USB above.
RADEV2 uses USB on all bands.

## Licenses and credits

The K4 Remote code (`src/rig_control/K4*`) is GPL-3.0-or-later. It follows K4-WSJTX by worldwidedx and NK8O's WSJT-Z, and
its audio levels follow K4 Companion by Dale Farnsworth, W7DA. The rest of the client is LGPL-2.1, as FreeDV is, so
programs built from this repository are distributed under the GPL, version 3.
