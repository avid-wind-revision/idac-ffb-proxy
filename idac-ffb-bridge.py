#!/usr/bin/env python3
"""Native Linux evdev force-feedback bridge for Initial D THE ARCADE.

The Windows idachook DLL sends the same four-byte commands that segatools'
838-15069 FFB board emulation produces.  This process applies them to the real
wheel through the kernel evdev FF interface, bypassing Wine's broken HID-PID
effect upload path.

Protocol (all messages are 4 bytes, little endian irrelevant):
    [0] command
    [1] argument A
    [2] argument B
    [3] sequence (ignored)

    0x01 TOGGLE   A=active (0/1)
    0x02 CONSTANT A=direction (0/1), B=force (0..128)
    0x03 RUMBLE   A=force (0..127), B=period (0..40)
    0x04 DAMPER   A=force (0..40)
    0x05 PING
    0x10 HELLO    A=protocol version
"""

from __future__ import annotations

import argparse
import glob
import logging
import os
import select
import signal
import socket
import struct
import sys
import time
from dataclasses import dataclass
from typing import Optional

try:
    from evdev import InputDevice, ecodes, ff
except ImportError:
    sys.stderr.write(
        "python3-evdev is required (Fedora: sudo dnf install python3-evdev)\n"
    )
    raise SystemExit(1)

PROTOCOL_VERSION = 1
DEFAULT_PORT = 45123
DEFAULT_RUMBLE_PERIOD_SCALE = 5.0
DEFAULT_DEADBAND = 655          # 2% of 0xffff, matching segatools default 20
DEFAULT_BASE_DAMPER = 20        # percent, matching segatools default

CMD_TOGGLE = 0x01
CMD_CONSTANT = 0x02
CMD_RUMBLE = 0x03
CMD_DAMPER = 0x04
CMD_PING = 0x05
CMD_HELLO = 0x10

FF_MAX = 32767
FF_MIN = -32768

# Linux FF encodes direction as an angle.  new-lg4ff multiplies constant and
# periodic effects by sin(direction); 0 therefore means "along Y" and produces
# no force on the wheel's single X axis.  0x4000 (90 degrees) is "along +X",
# which is what fftest uses for wheel effects.
FF_DIRECTION = 0x4000

LOG = logging.getLogger("idac-ffb")


def clamp(value: int, lo: int, hi: int) -> int:
    return max(lo, min(hi, value))


def find_ff_devices() -> list[tuple[int, str, str, set[int]]]:
    """Return (score, path, name, ff_caps) for candidate evdev nodes."""
    found: list[tuple[int, str, str, set[int]]] = []

    for path in sorted(glob.glob("/dev/input/event*")):
        try:
            dev = InputDevice(path)
        except (OSError, PermissionError):
            continue

        try:
            caps = dev.capabilities(absinfo=False)
            ff_caps = set(caps.get(ecodes.EV_FF, []))
            if not ff_caps:
                continue

            score = 0
            name = dev.name or ""
            lname = name.lower()
            if "g29" in lname:
                score += 100
            if "logitech" in lname:
                score += 50
            if ecodes.FF_CONSTANT in ff_caps:
                score += 20
            if ecodes.FF_SPRING in ff_caps:
                score += 5
            if ecodes.FF_DAMPER in ff_caps:
                score += 5
            if ecodes.FF_PERIODIC in ff_caps:
                score += 5

            found.append((score, path, name, ff_caps))
            LOG.debug("candidate %s: %r caps=%s", path, name,
                      sorted(hex(x) for x in ff_caps))
        finally:
            dev.close()

    found.sort(key=lambda item: item[0], reverse=True)
    return found


def ff_name(code: int) -> str:
    value = ecodes.FF.get(code)
    if isinstance(value, tuple):
        return value[0]
    if isinstance(value, str):
        return value
    return hex(code)


def print_devices() -> int:
    devices = find_ff_devices()
    if not devices:
        print("No force-feedback evdev devices found.")
        print("Check that the wheel is connected and you can read /dev/input/event*.")
        return 1

    for score, path, name, caps in devices:
        print(f"{path}: {name!r} score={score}")
        print("  effects: " + ", ".join(
            ff_name(code) for code in sorted(caps)))
    return 0


@dataclass
class EffectIds:
    constant: Optional[int] = None
    spring: Optional[int] = None
    damper: Optional[int] = None
    rumble: Optional[int] = None


class Wheel:
    """evdev wheel with one pre-uploaded effect per game effect type."""

    def __init__(self, device_path: Optional[str] = None,
                 deadband: int = DEFAULT_DEADBAND,
                 base_damper: int = DEFAULT_BASE_DAMPER,
                 rumble_period_scale: float = DEFAULT_RUMBLE_PERIOD_SCALE):
        self.dev = self._open(device_path)
        self.name = self.dev.name
        self.deadband = clamp(deadband, 0, 0xffff)
        self.base_damper = clamp(base_damper, 0, 100)
        self.rumble_period_scale = max(1.0, rumble_period_scale)
        self.caps = self.dev.capabilities(absinfo=False)
        self.ff_caps = set(self.caps.get(ecodes.EV_FF, []))
        self.spring_type = (ecodes.FF_SPRING
                            if ecodes.FF_SPRING in self.ff_caps else None)
        if ecodes.FF_DAMPER in self.ff_caps:
            self.damper_type = ecodes.FF_DAMPER
        elif ecodes.FF_FRICTION in self.ff_caps:
            self.damper_type = ecodes.FF_FRICTION
        else:
            self.damper_type = None
        if ecodes.FF_PERIODIC in self.ff_caps:
            self.rumble_type = ecodes.FF_PERIODIC
        elif ecodes.FF_RUMBLE in self.ff_caps:
            self.rumble_type = ecodes.FF_RUMBLE
        else:
            self.rumble_type = None
        self.ids = EffectIds()
        self.playing: set[int] = set()
        self.constant_level = 0
        self.spring_level = 0
        self.damper_level = 0
        self.rumble_level = 0
        self.commands = 0
        self.low_force_warned = False
        try:
            self._set_master_gain()
            self._upload_all()
        except Exception:
            self.dev.close()
            raise

    @staticmethod
    def _open(path: Optional[str]) -> InputDevice:
        if path:
            return InputDevice(path)

        devices = find_ff_devices()
        if not devices:
            raise RuntimeError(
                "no force-feedback evdev device found (use --list to inspect)"
            )

        # Prefer devices that can do constant force; all entries already have FF.
        for _score, candidate, name, _caps in devices:
            try:
                dev = InputDevice(candidate)
            except (OSError, PermissionError) as exc:
                LOG.debug("cannot open %s (%r): %s", candidate, name, exc)
                continue
            return dev

        raise RuntimeError("FF devices exist but none could be opened")

    def _set_master_gain(self) -> None:
        """Make sure another tool has not left the wheel's global gain at 0."""
        if ecodes.FF_GAIN not in self.ff_caps:
            return

        try:
            self.dev.write(ecodes.EV_FF, ecodes.FF_GAIN, 0xffff)
            self.dev.write(ecodes.EV_SYN, ecodes.SYN_REPORT, 0)
            LOG.info("set FF_GAIN to 0xffff")
        except OSError as exc:
            LOG.warning("could not set FF_GAIN: %s", exc)

        if ecodes.FF_AUTOCENTER in self.ff_caps:
            try:
                self.dev.write(ecodes.EV_FF, ecodes.FF_AUTOCENTER, 0)
                self.dev.write(ecodes.EV_SYN, ecodes.SYN_REPORT, 0)
                LOG.info("set FF_AUTOCENTER to 0")
            except OSError as exc:
                LOG.warning("could not set FF_AUTOCENTER: %s", exc)

    # -- effect construction -------------------------------------------------

    def _effect(self, etype: int, eid: int, union) -> ff.Effect:
        return ff.Effect(
            type=etype,
            id=eid,
            direction=FF_DIRECTION,
            ff_trigger=ff.Trigger(0, 0),
            ff_replay=ff.Replay(0, 0),  # length 0 -> infinite until stopped
            u=union,
        )

    def _condition(self, coeff: int) -> ff.Condition:
        coeff = clamp(coeff, 0, FF_MAX)
        cond = ff.Condition(
            right_saturation=0xffff,
            left_saturation=0xffff,
            right_coeff=coeff,
            left_coeff=coeff,
            deadband=self.deadband,
            center=0,
        )
        return (ff.Condition * 2)(cond, cond)

    def _upload(self, effect: ff.Effect) -> Optional[int]:
        try:
            eid = self.dev.upload_effect(effect)
        except OSError as exc:
            LOG.warning("upload_effect(type=%#x) failed: %s", effect.type, exc)
            return None

        effect.id = eid
        LOG.debug("uploaded effect type=%#x id=%d", effect.type, eid)
        return eid

    def _upload_all(self) -> None:
        if ecodes.FF_CONSTANT in self.ff_caps:
            self.ids.constant = self._upload(self._effect(
                ecodes.FF_CONSTANT, -1,
                ff.EffectType(ff_constant_effect=ff.Constant(
                    level=0, ff_envelope=ff.Envelope(0, 0, 0, 0))),
            ))
        else:
            LOG.error("wheel does not advertise FF_CONSTANT")

        if self.spring_type is not None:
            self.ids.spring = self._upload(self._effect(
                self.spring_type, -1,
                ff.EffectType(ff_condition_effect=self._condition(0)),
            ))
        else:
            LOG.warning("wheel does not advertise FF_SPRING; skipping spring")

        if self.damper_type is not None:
            self.ids.damper = self._upload(self._effect(
                self.damper_type, -1,
                ff.EffectType(ff_condition_effect=self._condition(0)),
            ))
        else:
            LOG.warning("wheel does not advertise FF_DAMPER/FF_FRICTION; "
                        "skipping damper")

        if self.rumble_type == ecodes.FF_PERIODIC:
            self.ids.rumble = self._upload(self._rumble_effect(20, 0))
        elif self.rumble_type == ecodes.FF_RUMBLE:
            self.ids.rumble = self._upload(self._rumble_effect(20, 0))
        else:
            LOG.warning("wheel does not advertise FF_PERIODIC/FF_RUMBLE; "
                        "skipping rumble")

        if self.ids.constant is None:
            raise RuntimeError("failed to upload the mandatory constant-force effect")

    # -- playback ------------------------------------------------------------

    def _play(self, eid: Optional[int], play: bool) -> None:
        if eid is None:
            return

        if play:
            if eid in self.playing:
                return
            self.playing.add(eid)
        else:
            if eid not in self.playing:
                return
            self.playing.discard(eid)

        try:
            self.dev.write(ecodes.EV_FF, eid, 1 if play else 0)
            self.dev.write(ecodes.EV_SYN, ecodes.SYN_REPORT, 0)
        except OSError as exc:
            LOG.warning("EV_FF start/stop id=%d play=%s failed: %s",
                        eid, play, exc)
            self.playing.discard(eid)

    def stop_all(self) -> None:
        for eid in list(self.playing):
            self._play(eid, False)

        self.constant_level = 0
        self.spring_level = 0
        self.damper_level = 0
        self.rumble_level = 0

    # -- game commands -------------------------------------------------------

    def set_constant(self, direction: int, force: int) -> None:
        force = clamp(force, 0, 128)
        magnitude = clamp(int(round(force / 127.0 * FF_MAX)), 0, FF_MAX)
        level = -magnitude if direction == 0 else magnitude
        self.constant_level = level
        self.commands += 1

        percent = abs(level) * 100.0 / FF_MAX

        if self.commands <= 10 or self.commands % 1000 == 0:
            LOG.info("constant direction=%d force=%d level=%d (%.1f%%) (#%d)",
                     direction, force, level, percent, self.commands)

        if 0 < percent < 5.0 and not self.low_force_warned:
            LOG.warning(
                "constant force is only %.1f%% of full scale; on a G29 this is "
                "often below the static-friction threshold. If you are in "
                "IDAC's FFB test menu, set Force to 10 and retry.",
                percent)
            self.low_force_warned = True

        if self.ids.constant is None:
            return

        if level == 0:
            self._play(self.ids.constant, False)
            return

        effect = self._effect(
            ecodes.FF_CONSTANT, self.ids.constant,
            ff.EffectType(ff_constant_effect=ff.Constant(
                level=level, ff_envelope=ff.Envelope(0, 0, 0, 0))),
        )
        self._upload(effect)
        self._play(self.ids.constant, True)

    def set_damper(self, force: int) -> None:
        force = clamp(force, 0, 40)

        # The 838-15069 board uses 0..40 for the damper.  A 40 command is full
        # damper, so scale against 40 rather than 127.
        spring = int(round(force / 40.0 * FF_MAX))
        damper = int(round(force / 40.0 * FF_MAX * 0.5))
        base = int(round(self.base_damper / 100.0 * FF_MAX))
        damper = max(damper, base)

        self.spring_level = spring
        self.damper_level = damper
        self.commands += 1

        if self.commands <= 10 or self.commands % 1000 == 0:
            LOG.info("damper force=%d spring=%d damper=%d (#%d)",
                     force, spring, damper, self.commands)

        if self.ids.spring is not None:
            self._upload(self._effect(
                self.spring_type, self.ids.spring,
                ff.EffectType(ff_condition_effect=self._condition(spring)),
            ))
            self._play(self.ids.spring, spring > 0)

        if self.ids.damper is not None:
            self._upload(self._effect(
                self.damper_type, self.ids.damper,
                ff.EffectType(ff_condition_effect=self._condition(damper)),
            ))
            self._play(self.ids.damper, damper > 0)

    def _rumble_effect(self, period_ms: int, magnitude: int) -> ff.Effect:
        if self.rumble_type == ecodes.FF_RUMBLE:
            return self._effect(
                ecodes.FF_RUMBLE, self.ids.rumble if self.ids.rumble is not None else -1,
                ff.EffectType(ff_rumble_effect=ff.Rumble(
                    strong_magnitude=clamp(magnitude, 0, 0xffff),
                    weak_magnitude=clamp(magnitude, 0, 0xffff),
                )),
            )

        return self._effect(
            ecodes.FF_PERIODIC, self.ids.rumble if self.ids.rumble is not None else -1,
            ff.EffectType(ff_periodic_effect=ff.Periodic(
                waveform=ecodes.FF_SINE,
                period=period_ms,
                magnitude=magnitude,
                offset=0,
                phase=0,
                envelope=ff.Envelope(0, 0, 0, 0),
                custom_len=0,
                custom_data=None,
            )),
        )

    def set_rumble(self, force: int, period: int) -> None:
        force = clamp(force, 0, 127)
        magnitude = int(round(force / 127.0 * FF_MAX))
        period = clamp(period, 0, 40)
        period_ms = int(round((period or 4) * self.rumble_period_scale))
        period_ms = clamp(period_ms, 10, 2000)

        self.rumble_level = magnitude
        self.commands += 1

        if self.commands <= 10 or self.commands % 1000 == 0:
            LOG.info("rumble force=%d period=%d magnitude=%d (#%d)",
                     force, period, magnitude, self.commands)

        if self.ids.rumble is None:
            return

        if magnitude == 0:
            self._play(self.ids.rumble, False)
            return

        self._upload(self._rumble_effect(period_ms, magnitude))
        self._play(self.ids.rumble, True)

    def close(self) -> None:
        self.stop_all()
        for eid in (self.ids.constant, self.ids.spring,
                    self.ids.damper, self.ids.rumble):
            if eid is not None:
                try:
                    self.dev.erase_effect(eid)
                except OSError:
                    pass
        self.dev.close()


class FakeWheel:
    """No-hardware stand-in used to exercise the server protocol."""

    def __init__(self) -> None:
        self.name = "fake wheel"
        self.constant_level = 0
        self.spring_level = 0
        self.damper_level = 0
        self.rumble_level = 0

    def set_constant(self, direction: int, force: int) -> None:
        self.constant_level = -force if direction == 0 else force
        LOG.info("fake constant direction=%d force=%d", direction, force)

    def set_damper(self, force: int) -> None:
        self.damper_level = force
        LOG.info("fake damper force=%d", force)

    def _rumble_effect(self, period_ms: int, magnitude: int) -> ff.Effect:
        if self.rumble_type == ecodes.FF_RUMBLE:
            return self._effect(
                ecodes.FF_RUMBLE, self.ids.rumble if self.ids.rumble is not None else -1,
                ff.EffectType(ff_rumble_effect=ff.Rumble(
                    strong_magnitude=clamp(magnitude, 0, 0xffff),
                    weak_magnitude=clamp(magnitude, 0, 0xffff),
                )),
            )

        return self._effect(
            ecodes.FF_PERIODIC, self.ids.rumble if self.ids.rumble is not None else -1,
            ff.EffectType(ff_periodic_effect=ff.Periodic(
                waveform=ecodes.FF_SINE,
                period=period_ms,
                magnitude=magnitude,
                offset=0,
                phase=0,
                envelope=ff.Envelope(0, 0, 0, 0),
                custom_len=0,
                custom_data=None,
            )),
        )

    def set_rumble(self, force: int, period: int) -> None:
        self.rumble_level = force
        LOG.info("fake rumble force=%d period=%d", force, period)

    def stop_all(self) -> None:
        self.constant_level = 0
        self.spring_level = 0
        self.damper_level = 0
        self.rumble_level = 0
        LOG.info("fake stop_all")

    def close(self) -> None:
        self.stop_all()


class BridgeServer:
    def __init__(self, wheel, host: str, port: int,
                 idle_timeout: float = 2.0):
        self.wheel = wheel
        self.host = host
        self.port = port
        self.idle_timeout = idle_timeout
        self.running = True
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind((host, port))
        self.server.listen(8)
        self.server.setblocking(False)
        self.clients: dict[socket.socket, bytearray] = {}
        self.last_rx = time.monotonic()

    def stop(self, *_args) -> None:
        self.running = False

    def _handle(self, cmd: int, a: int, b: int) -> None:
        self.last_rx = time.monotonic()

        if cmd == CMD_HELLO:
            LOG.info("client hello protocol=%d (we speak %d)", a, PROTOCOL_VERSION)
        elif cmd == CMD_TOGGLE:
            if a:
                LOG.info("FFB enabled")
            else:
                LOG.info("FFB disabled -> stop all")
                self.wheel.stop_all()
        elif cmd == CMD_CONSTANT:
            self.wheel.set_constant(a, b)
        elif cmd == CMD_RUMBLE:
            self.wheel.set_rumble(a, b)
        elif cmd == CMD_DAMPER:
            self.wheel.set_damper(a)
        elif cmd == CMD_PING:
            pass
        else:
            LOG.warning("unknown command %#x (a=%d b=%d)", cmd, a, b)

    def _read_client(self, client: socket.socket) -> None:
        try:
            data = client.recv(4096)
        except (BlockingIOError, InterruptedError):
            return

        if not data:
            LOG.info("client disconnected")
            self.clients.pop(client, None)
            client.close()
            if not self.clients:
                self.wheel.stop_all()
            return

        buf = self.clients[client]
        buf.extend(data)

        while len(buf) >= 4:
            cmd, a, b, _seq = buf[:4]
            del buf[:4]
            self._handle(cmd, a, b)

    def run(self) -> None:
        LOG.info("listening on %s:%d, wheel=%r", self.host, self.port,
                 self.wheel.name)

        while self.running:
            try:
                readable, _, _ = select.select(
                    [self.server, *self.clients], [], [], 0.5)
            except InterruptedError:
                continue

            for sock in readable:
                if sock is self.server:
                    try:
                        client, addr = self.server.accept()
                    except (BlockingIOError, InterruptedError):
                        continue
                    client.setblocking(False)
                    self.clients[client] = bytearray()
                    self.last_rx = time.monotonic()
                    LOG.info("client connected from %s:%d", addr[0], addr[1])
                else:
                    self._read_client(sock)

            if (self.clients
                    and time.monotonic() - self.last_rx > self.idle_timeout):
                LOG.info("no FFB commands for %.1fs -> stop all",
                         self.idle_timeout)
                self.wheel.stop_all()
                self.last_rx = time.monotonic()

    def close(self) -> None:
        for client in list(self.clients):
            client.close()
        self.clients.clear()
        self.server.close()


def run_self_test(wheel) -> int:
    steps = [
        ("constant right 50%", lambda: wheel.set_constant(1, 64), 0.8),
        ("constant left 50%", lambda: wheel.set_constant(0, 64), 0.8),
        ("constant center", lambda: wheel.set_constant(1, 0), 0.3),
        ("spring 50%", lambda: wheel.set_damper(20), 1.0),
        ("damper 0%", lambda: wheel.set_damper(0), 0.3),
        ("rumble 50%", lambda: wheel.set_rumble(64, 10), 1.0),
        ("rumble off", lambda: wheel.set_rumble(0, 10), 0.3),
    ]

    print(f"Testing {wheel.name} ...")
    for label, action, delay in steps:
        print(f"  {label}")
        action()
        time.sleep(delay)

    wheel.stop_all()
    print("Done. If the wheel did not move, check the evdev FF capabilities "
          "with --list and run fftest.")
    return 0


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Native evdev FFB bridge for IDAC / segatools.")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT,
                        help=f"TCP port (default {DEFAULT_PORT})")
    parser.add_argument("--bind", default="127.0.0.1",
                        help="bind address (default 127.0.0.1)")
    parser.add_argument("--device", default=None,
                        help="evdev event node; default auto-detect")
    parser.add_argument("--list", action="store_true",
                        help="list force-feedback devices and exit")
    parser.add_argument("--test", action="store_true",
                        help="run a short effect sequence and exit")
    parser.add_argument("--fake", action="store_true",
                        help="use a fake wheel (protocol testing only)")
    parser.add_argument("--wait", dest="wait", action="store_true", default=None,
                        help="wait for the wheel to appear (default for the service)")
    parser.add_argument("--no-wait", dest="wait", action="store_false",
                        help="exit if the wheel is not present")
    parser.add_argument("--deadband", type=int, default=DEFAULT_DEADBAND,
                        help=f"condition deadband, 0..65535 (default {DEFAULT_DEADBAND})")
    parser.add_argument("--base-damper", type=int, default=DEFAULT_BASE_DAMPER,
                        help=f"minimum damper percent (default {DEFAULT_BASE_DAMPER})")
    parser.add_argument("--rumble-period-scale", type=float,
                        default=DEFAULT_RUMBLE_PERIOD_SCALE,
                        help="milliseconds per rumble period unit "
                             f"(default {DEFAULT_RUMBLE_PERIOD_SCALE})")
    parser.add_argument("--idle-timeout", type=float, default=2.0,
                        help="stop forces after this many seconds without a "
                             "command (default 2.0)")
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args(argv)

    if args.wait is None:
        # A one-shot test should fail fast; the long-running service explicitly
        # passes --wait.
        args.wait = not args.test

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(levelname)-7s %(message)s",
    )

    if args.list:
        return print_devices()

    def open_wheel():
        return Wheel(
            args.device,
            deadband=args.deadband,
            base_damper=args.base_damper,
            rumble_period_scale=args.rumble_period_scale,
        )

    if args.fake:
        wheel = FakeWheel()
    else:
        wheel = None
        while wheel is None:
            try:
                wheel = open_wheel()
            except Exception as exc:
                if not args.wait:
                    LOG.error("cannot open wheel: %s", exc)
                    return 1
                LOG.warning("waiting for wheel: %s", exc)
                time.sleep(2)

    try:
        if args.test:
            return run_self_test(wheel)

        while True:
            server = None
            try:
                server = BridgeServer(wheel, args.bind, args.port,
                                      idle_timeout=args.idle_timeout)
                signal.signal(signal.SIGINT, server.stop)
                signal.signal(signal.SIGTERM, server.stop)
                server.run()
                return 0
            except Exception as exc:
                if not args.wait:
                    raise
                LOG.exception("bridge error: %s", exc)
            finally:
                if server is not None:
                    server.close()
                wheel.stop_all()

            # Device disappeared or the socket failed.  Re-open the wheel.
            wheel.close()
            time.sleep(2)
            while True:
                try:
                    wheel = open_wheel()
                    break
                except Exception as exc:
                    LOG.warning("waiting for wheel: %s", exc)
                    time.sleep(2)
    finally:
        try:
            wheel.close()
        except Exception:
            pass

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
