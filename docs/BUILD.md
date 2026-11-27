# Build Instructions
## Requirements

- 64-bit IDAC / 64-bit `idachook.dll`.
- Stock segatools `idachook.dll` (no custom `[idacio] path`; see Limitations).
- MinGW-w64 cross compiler to build.
- Linux helper: Python 3 and `python3-evdev`.
- Logitech G29 (or another wheel whose FFB is exposed through evdev).
- The wheel must work with `fftest` before using this.

## Files

```
src/idaclinuxffb.c           proxy/patch logic
src/bridge.c            TCP client for the helper
src/bridge.h
src/log.c               C:\idacffb.log logger
src/log.h
Makefile                cross-build with MinGW-w64
idac-ffb-bridge         Linux evdev helper (Python 3)
idac-ffb-launch.sh      on-demand helper launcher for Steam
segatools.ini.example   [ffb] settings to copy
```

## Build

On Fedora:

```bash
sudo dnf install mingw64-gcc
make
```

Output: `idaclinuxffb.dll`.  `make clean` removes it.  The included DLL was built
from this source with the same command.


## Logs

Windows side, `C:\idacffb.log`:

```
config path: Z:\...\AMDaemon\segatools.ini
config: bridge=1 host=127.0.0.1 port=45123 strengths=100/100/100
bridge=1, waiting for idachook idac_dll
patched idac_dll at ...
proxy ffb_init: original hr=00000000
FFB bridge: connected to 127.0.0.1:45123
```

Linux side, helper output:

```
listening on 127.0.0.1:45123, wheel='Logitech G29 ...'
client connected from 127.0.0.1:...
client hello protocol=1
FFB enabled
constant direction=1 force=... level=...
```

If the proxy logs `timed out waiting for idachook idac_dll`, the structure was
not found: check that the DLL is actually injected, that you use stock
`idachook.dll`, and that no custom `[idacio] path` is configured.

The `config path:` line in `C:\idacffb.log` should point at the AMDaemon
directory's `segatools.ini`, for **both** the AM Daemon and GameProject
processes.  If one process logs `config: bridge=0`, its config path is wrong.

## Limitations

- The proxy assumes the stock `idachook.dll` `struct idac_dll` layout for API
  version `0x0102`.  It validates all 14 pointers before patching and refuses to
  touch anything if they do not match.
- It does not support a custom `[idacio] path`; in that case the function
  pointers belong to the custom DLL, and the proxy will not match them.
- It only redirects FFB.  Steering, pedals, shifter, buttons and LEDs remain
  handled by stock idachook.
- It requires a wheel whose FF effects are available through evdev and work
  with `fftest`.
- The helper is a separate process; it must be running while IDAC is playing.
  It can be started on demand with the included wrapper.
- This is a workaround for Wine's DirectInput HID-PID failure, not a Wine fix.
  If a future Wine version provides working evdev/FFB for this wheel, set
  `bridge=0` and remove the proxy.
