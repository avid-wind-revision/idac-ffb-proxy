# idac-ffb-proxy — out-of-tree FFB proxy for Initial D THE ARCADE

This is a small native Windows proxy DLL plus a Linux evdev helper.  It fixes
an issue present where, when Initial D The Arcade runs through Proton/Wine and 
segatools' emulated 838-15069 force-feedback board, a dinput device such as a G29
will send input properly (steering and buttons), but not receive FFB commands, despite
the game sending them.

It does **not** replace or patch `idachook.dll`.  The stock segatools DLL stays
untouched; `idaclinuxffb.dll` is injected into the same process and redirects only
the five FFB callbacks to a Linux helper that drives the wheel through evdev.

## Disclaimer

This solution is **vibecoded for convenience by someone with less programming
knowledge than would normally be necessary for a project like this**.  It works
by locating an internal `idac_dll` structure and patching function pointers,
which is inherently fragile.  It is not an official segatools, Wine, Proton or
Logitech component.  Review the source, back up your files, and test it on your
own setup before relying on it.

## Installation

### 1. Copy the proxy DLL

Copy `idaclinuxffb.dll` from [the latest release](https://gitea.tendokyu.moe/snippet-pesky-clay/idac-ffb-proxy/releases) into the IDAC `AMDaemon` directory, next to `idachook.dll`:

```
InitialDTheArcade/App/App/DAC/AMDaemon/idaclinuxffb.dll
```

### 2. Add the DLL to the injection commands in launch.bat

`launch.bat` is in the same `AMDaemon` directory.  Add `-k idaclinuxffb.dll`
**after** `-k idachook.dll` in both `inject` commands.

AM Daemon, line 28:

```diff
- "AM Daemon" /min inject -d -k idachook.dll amdaemon.exe -c %AMDAEMON_CFG%
+ start "AM Daemon" /min inject -d -k idachook.dll -k idaclinuxffb.dll amdaemon.exe -c %AMDAEMON_CFG%
```

Game line, line 34:

```diff
- inject -d -k ..\WindowsNoEditor\GameProject\Binaries\Win64\ue4ss\UE4SS.dll -k idachook.dll ..\WindowsNoEditor\GameProject\Binaries\Win64\GameProject-Win64-Shipping.exe -culture=%culture_name% launch=Cabinet ABSLOG="..\..\..\..\..\Userdata\GameProject.log" -Master -UserDir="..\..\..\Userdata" -NotInstalled -UNATTENDED
+ inject -d -k ..\WindowsNoEditor\GameProject\Binaries\Win64\ue4ss\UE4SS.dll -k idachook.dll -k idaclinuxffb.dll ..\WindowsNoEditor\GameProject\Binaries\Win64\GameProject-Win64-Shipping.exe -culture=%culture_name% launch=Cabinet ABSLOG="..\..\..\..\..\Userdata\GameProject.log" -Master -UserDir="..\..\..\Userdata" -NotInstalled -UNATTENDED

```



If you do not use UE4SS for installing mods for IDAC, omit that `-k` and keep `-k idachook.dll -k idaclinuxffb.dll`.

The load order matters: `idachook.dll` first, then `idaclinuxffb.dll`.  The proxy
also waits for `idachook` if the order is reversed, but keeping this order is
simplest.

### 3. Add the [ffb] settings to segatools.ini

In `AMDaemon/segatools.ini`, add these keys to the existing `[ffb]` section:

```ini
[ffb]
bridge=1
bridgeHost=127.0.0.1
bridgePort=45123
```

The initial `enable=1` in the `[ffb]` section is required: it keeps segatools' 838-15069 board emulation active.
The stock `idachook.dll` still processes the board commands, but `idaclinuxffb.dll`
now owns the five FFB callbacks.

Keep your existing `[io4] mode=dinput` and `[dinput]` device/axis mappings.
The `[dinput]` strength settings are read by `idaclinuxffb.dll` too:

If `bridge=0`, `idaclinuxffb.dll` does nothing and the stock idachook FFB path is
used.

### 4. Install the Linux helper

Copy `idac-ffb-bridge` to a directory of your choice and make it executable.
For example:

```bash
mkdir -p ~/.local/bin
install -m755 idac-ffb-bridge ~/.local/bin/idac-ffb-bridge
```

Fedora requirement:

```bash
sudo dnf install python3-evdev
```

Your user needs read/write access to `/dev/input/event*` (normally the `input`
group and/or the logind ACL).  Verify:

```bash
~/.local/bin/idac-ffb-bridge --list
~/.local/bin/idac-ffb-bridge --test
```

`--list` should show the G29 and its FF effects.  `--test` should physically
move the wheel.  Do not continue until `--test` moves the wheel.

### 5. Run the helper on demand

The helper only needs to run while IDAC is running.  It does not need a
permanent service.

Option A — use the provided wrapper as a Steam Launch Option:

```bash
install -m755 idac-ffb-launch.sh ~/.local/bin/idac-ffb-launch.sh
```

Then set the IDAC shortcut's Launch Options to:

```text
/home/<you>/.local/bin/idac-ffb-launch.sh %command%
```

The wrapper starts the helper, runs the game, and kills the helper when the
game exits.  It logs to `~/idac-ffb-helper.log`.

Option B — start the helper manually before playing:

```bash
~/.local/bin/idac-ffb-bridge --wait &
```

and stop it when done.

### Verify

Veify using IDAC's Test Mode, and set **Force = 10**.  The default value 
of 4 makes the game request only about 4.7% constant force, which can be below 
the G29's friction threshold.

## Uninstall

1. Remove `-k idaclinuxffb.dll` from both `inject` lines in `launch.bat`.
2. Set `[ffb] bridge=0` (or remove the bridge keys).
3. Delete `idaclinuxffb.dll` from `AMDaemon`.
4. Stop the helper if it is running; remove `idac-ffb-bridge` and the wrapper if
   desired.

The stock idachook DirectInput FFB path will be used again and will fail as
before on this wheel.

## Details
If you're interested in building this yourself, the details of the implementation, or the problem source in Wine, visit the docs
