# Problem Documentation
## How it works

### The problem

Under Wine 11, DirectInput's HID-PID effect download fails for the Logitech G29:

```
CreateEffect(...) hr=8007001E   DIERR_INPUTLOST
```

After repeated failures Wine's 255-entry software effect table fills up and it
returns `DIERR_DEVICEFULL` (`0x80040201`) for the rest of the session.  The game
and segatools are working correctly; Wine cannot upload the effects to this
wheel through its HID-PID path.

The helper instead uses `/dev/input/eventN` and the kernel's evdev FF interface,
which is the same path `fftest` and native SDL/evdev games use.  `idacffb.dll`
captures the exact commands that segatools' FFB board emulation produces and
sends them to that helper.

### Solution

At process startup, segatools' `idachook.dll` has a global `struct idac_dll`
whose fields point at its exported `idac_io_*` functions.  `idacffb.dll`:

1. Waits for `idachook.dll` to load and for `idac_dll` to be initialized.
2. Finds the structure in `idachook`'s writable PE sections by matching
   `api_version == 0x0102` and all 14 function pointers.
3. Replaces only `ffb_init`, `ffb_toggle`, `ffb_constant_force`, `ffb_rumble`
   and `ffb_damper` with its own functions.
4. Leaves `idac_io_init`, input, LEDs and everything else untouched.
5. On `ffb_init`, still calls the original function so DirectInput steering,
   pedals, shifter and buttons are initialized normally.
6. Sends FFB commands to `127.0.0.1:45123` over TCP.  The Linux helper turns
   them into evdev constant/spring/damper/periodic effects.

The proxy validates the structure before changing anything.  If the layout is
not recognized it logs a message and does nothing.

`idacffb.dll` reads `segatools.ini` from the directory containing
`idachook.dll`, not from the process's current directory.  IDAC changes its
working directory during startup, so a relative config lookup would otherwise
miss the file in the game process.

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
