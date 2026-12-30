#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""Run the ESP32-P4-Function-EV-Board firmware in Espressif's emulator
(esp-emu), without a board: does it boot, and do games start?
The guide is extras/EMULATOR_TEST.md.

    emulator_test.py [--firmware firmware.factory.bin] [--rom SYSTEM=FILE ...]
                     [--steps "..."] [--out FOLDER]

Examples:

    # the last build: boots to the launcher
    extras/tools/emulator_test.py
    # a release, and a game of each of two systems, side by side
    extras/tools/emulator_test.py --firmware firmware.factory.bin \\
        --rom nes=Foo.nes --rom gba=Bar.gba

Needs:
  - esp-emu (https://github.com/espressif/esp-emulator)
  - that repository's Python tools, which aren't in the esp-emu program:
        git clone --depth 1 https://github.com/espressif/esp-emulator
    named with --emulator-repo or $ESP_EMULATOR_REPO
  - the ROM of the older P4 chips, which PlatformIO installs
    (tool-esp-rom-elfs): the firmware is built for chip revision 1.x
  - macOS, or Linux with dosfstools and mtools, to make the SD card image

Each --rom gets an emulator and a new card image of its own; SYSTEM is the
folder name in /roms (extras/SD_CARD_LAYOUT.md). ROM files are only read.
Connected to the chip are the display, the GT911 touch controller, the
registers of the ES8311 audio codec, and a USB keyboard and mouse in one
device, as a wireless set's receiver is.

--steps replaces what is done after the launcher is ready. Each step is
SECONDS:WHAT, in emulated seconds since then:

    5:key:28          press a key (USB HID usage in hex) for 120 ms;
    5:key:4f:1500     or for that many ms
    5:move:40:-10     move the USB mouse by 40 to the right and 10 up;
    5:click:1         press its left button for 120 ms (2: the right one);
    5:click:1:1500    or for that many ms, also while it moves
    5:tap:512,300     touch the panel (1024x600)
    5:shot:NAME       save the display as NAME.png

Keys: 28 Enter (A), 29 Esc (B), 2c Space (Start), 2b Tab (Select),
4a Home (the in-game menu), 52 51 50 4f up, down, left, right.

FOLDER gets, for each run, the console (console.log), the emulator's messages
(emulator.log), the sound (sound.wav) and the pictures. The exit code is 0 if
every run passed: the launcher got ready, all steps were done, nothing crashed
and, with --rom, the game started and reported its frame rate.

What it can't tell: speed (the emulator doesn't time instructions like the
chip, so frame rates and ms per frame say nothing about the board) and sound
quality (esp-emu 1.7.0 plays our 32 kHz output at 48 kHz, with gaps). Wi-Fi and
Bluetooth are not connected; "ESP-Hosted link not yet up" is normal here.
"""

import argparse
import concurrent.futures
import multiprocessing
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from types import SimpleNamespace

REPO = Path(__file__).resolve().parents[2]
CRASH = re.compile(r"Guru Meditation|Rebooting\.\.\.|abort\(\) was called|^FAILED:|Task watchdog got triggered", re.M)
BOOT_STEPS = "2:shot:launcher"
# The first A opens the system, the second starts the game. The firmware
# reports a game's frame rate every 10 s.
GAME_STEPS = "2:shot:launcher 3:key:28 6:key:28 14:shot:game1 22:shot:game2 29:shot:game3"


def parse_steps(text):
	steps = []
	for word in text.split():
		try:
			at, what, *args = word.split(":")
			at = float(at)
			if what == "key" and len(args) in (1, 2):
				args = (int(args[0], 16), int(args[1]) if len(args) == 2 else 120)
				if not 0 < args[0] < 256:
					raise ValueError
			elif what == "move" and len(args) == 2:
				args = (int(args[0]), int(args[1]))
			elif what == "click" and len(args) in (1, 2) and args[0] in ("1", "2"):
				args = (int(args[0]), int(args[1]) if len(args) == 2 else 120)
			elif what == "tap" and len(args) == 1:
				x, y = args[0].split(",")
				args = (int(x), int(y))
			elif what == "shot" and len(args) == 1 and re.fullmatch(r"[\w-]+", args[0]):
				args = (args[0],)
			else:
				raise ValueError
		except ValueError:
			sys.exit(f"--steps: can't read {word!r}")
		steps.append((at, what, args))
	return sorted(steps, key=lambda s: s[0])


def make_card(image, system, rom):
	"""A 256 MB FAT32 card image, with the game in its system's folder."""
	with open(image, "wb") as f:
		f.truncate(256 << 20)

	def run(*cmd, **kw):
		return subprocess.run([str(c) for c in cmd], check=True, capture_output=True, text=True, **kw).stdout

	if sys.platform == "darwin":
		attach = ["hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage"]
		disk = run(*attach, "-nomount", image).split()[0]
		try:
			run("newfs_msdos", "-F", "32", "-v", "RETRO", disk)
		finally:
			run("hdiutil", "detach", disk)
		if rom:
			mount = image.with_name("card")
			mount.mkdir()
			run(*attach, "-nobrowse", "-mountpoint", mount, image)
			try:
				folder = mount / "roms" / system
				folder.mkdir(parents=True)
				shutil.copyfile(rom, folder / rom.name)
			finally:
				run("hdiutil", "detach", mount)
			mount.rmdir()
	else:
		run("mkfs.vfat", "-F", "32", "-n", "RETRO", image)
		if rom:
			run("mmd", "-i", image, "::/roms", f"::/roms/{system}")
			run("mcopy", "-i", image, rom, f"::/roms/{system}/")


def board(repo, port, out, steps):
	"""What is connected to the chip. Returns once the steps are done or the
	emulator has left: whether they were all done."""
	sys.path.insert(0, str(repo / "tools"))
	from cosim_tcp import wire
	from cosim_tcp.device import Device, Session
	from cosim_tcp.devices.dsi_view import DsiView
	from cosim_tcp.devices.usb_device import INTERRUPT, HidKeyboard, UsbDevice, configuration, endpoint, interface
	from cosim_tcp.picture import png

	class Panel(DsiView):
		def idle(self):  # pictures only when a step asks
			pass

		def closed(self):
			pass

	class Keyboard(HidKeyboard):
		"""And a boot mouse, as the second interface."""

		kind = "retro-metro-keyboard"

		def __init__(self, dev):
			super().__init__(dev)
			self.mouse = []

		def config(self, high_speed):
			hid = struct.pack("<BBHBBBH", 9, 0x21, 0x0111, 0, 1, 0x22, 52)
			return configuration(super().config(high_speed)[9:], interface(1, 1, 3, 1, 2), hid,
			                     endpoint(0x82, INTERRUPT, 8, 10), interfaces=2)

		def configured(self):
			pass

		def poll_in(self, ep, length):
			reports = {0x81: self.reports, 0x82: self.mouse}.get(ep)
			return reports.pop(0) if reports else None

		def done(self):
			return False

	class Registers(Device):
		"""An I2C device that is only registers, on the board's bus."""

		def __init__(self, addr, width, values):
			super().__init__(SimpleNamespace())
			self.addr, self.width, self.values, self.at = addr, width, dict(values), 0

		def claims(self):
			return [wire.i2c_claim(self.addr, 8, 7)]  # SCL, SDA

		def i2c(self, t):
			if len(t.write) >= self.width:
				self.at = int.from_bytes(t.write[:self.width], "big")
				for b in t.write[self.width:]:
					self.values[self.at] = b
					self.at += 1
			data = bytes(self.values.get(self.at + i, 0) for i in range(t.read_len))
			self.at += t.read_len
			return True, data

	class Steps(Device):
		def __init__(self):
			super().__init__(SimpleNamespace())
			self.todo, self.later = list(steps), []
			self.ready_at, self.next_look, self.done = None, 0, False
			self.held = 0  # the mouse's buttons
			self.holds = {1: 0, 2: 0}  # clicks that hold each of them: they may overlap
			self.drain_until = None

		def keys(self, code):
			keyboard.gadget.reports.append(bytes([0, 0, code, 0, 0, 0, 0, 0]))
			keyboard.serve()

		def mouse(self, dx=0, dy=0, press=0, release=0):
			if press:
				self.holds[press] += 1
			if release:
				self.holds[release] -= 1
			self.held = sum(button for button, holds in self.holds.items() if holds)
			while True:
				x, y = max(-127, min(127, dx)), max(-127, min(127, dy))
				keyboard.gadget.mouse.append(struct.pack("<Bbb", self.held, x, y))
				dx, dy = dx - x, dy - y
				if not dx and not dy:
					break
			keyboard.serve()

		def touch(self, point):
			touch.values[0x814E] = 0x81 if point else 0x80
			if point:
				for i, b in enumerate(struct.pack("<BHHH", 0, *point, 30)):
					touch.values[0x814F + i] = b

		def tick(self, now):
			now /= 1e9
			if self.ready_at is None:
				if now >= self.next_look:
					self.next_look = now + 0.2
					if "\nready: " in (out / "console.log").read_text(errors="replace"):
						self.ready_at = now
				return
			while self.later and self.later[0][0] <= now:
				self.later.pop(0)[1]()
			while self.todo and self.ready_at + self.todo[0][0] <= now:
				_, what, args = self.todo.pop(0)
				if what == "key":
					self.keys(args[0])
					self.later.append((now + args[1] / 1000, lambda: self.keys(0)))
				elif what == "move":
					self.mouse(*args)
				elif what == "click":
					self.mouse(press=args[0])
					self.later.append((now + args[1] / 1000, lambda button=args[0]: self.mouse(release=button)))
				elif what == "tap":
					self.touch(args)
					self.later.append((now + 0.12, lambda: self.touch(None)))
				elif picture := panel.render():
					(out / f"{args[0]}.png").write_bytes(png(*picture))
				self.later.sort(key=lambda e: e[0])
			if not self.todo and not self.later:
				# The firmware fetches one report at a time. It may not want them at all.
				if self.drain_until is None:
					self.drain_until = now + 2
				if (keyboard.gadget.mouse or keyboard.gadget.reports) and now < self.drain_until:
					return
				self.done = True
				for d in devices:
					d.finish()

	panel = Panel(SimpleNamespace(vc=0, commands=False))
	touch = Registers(0x5D, 2, {0x8140 + i: b for i, b in enumerate(b"911\0")})
	codec = Registers(0x18, 1, {0xFD: 0x83, 0xFE: 0x11})
	keyboard = UsbDevice(SimpleNamespace(port=0, kind=Keyboard.kind, speed="full", vid=None, pid=None))
	todo = Steps()
	devices = [panel, touch, codec, keyboard, todo]
	Session(port, devices, name="retro-metro").run()
	return todo.done


def run_one(o, name, system, rom, steps):
	"""One emulator run. Returns (name, what went wrong or None, last frame rate line)."""
	out = o.out / name
	out.mkdir(parents=True)
	log = out / "console.log"
	with tempfile.TemporaryDirectory(prefix="retro_metro_emu_") as tmp:
		tmp = Path(tmp)
		try:
			make_card(tmp / "card.img", system, rom)
			subprocess.run([sys.executable, str(o.emulator_repo / "tools/make-efuse.py"), "--chip", "esp32p4",
			                "--chip-rev", "1.0", "-o", str(tmp / "p4.efuse")], check=True, capture_output=True, text=True)
		except FileNotFoundError as e:
			return name, f"{e.filename} is not installed", ""
		except subprocess.CalledProcessError as e:
			return name, f"{e.cmd[0]}: {e.stderr.strip()}", ""
		with socket.socket() as s:
			s.bind(("127.0.0.1", 0))
			port = s.getsockname()[1]
		with open(log, "wb") as console:
			emu = subprocess.Popen(
				[o.esp_emu, "--chip", "esp32p4", "--firmware", str(o.firmware), "--rom", str(o.chip_rom),
				 "--efuse", str(tmp / "p4.efuse"), "--psram-size", "32M", "--sd", str(tmp / "card.img"),
				 "--timeout", f"{o.timeout}s", "--cosim-tcp", f"127.0.0.1:{port}", "--i2s-wav", str(out / "sound.wav"),
				 "--log-file", str(out / "emulator.log")],
				stdin=subprocess.DEVNULL, stdout=console, stderr=subprocess.STDOUT)
			why = None
			try:
				with open(out / "board.log", "w") as f:
					sys.stdout = f  # the emulator's tools print there
					try:
						done = board(o.emulator_repo, port, out, steps)
					finally:
						sys.stdout = sys.__stdout__
			except (Exception, SystemExit) as e:
				done, why = False, f"the connection to the emulator: {e}"
			finally:
				early = emu.poll()
				emu.terminate()
				try:
					emu.wait(10)
				except subprocess.TimeoutExpired:
					emu.kill()
					emu.wait()
	text = log.read_text(errors="replace")
	rates = re.findall(r"^game: ([\d.]+ frames/s emulated, [\d.]+ shown)", text, re.M)
	if crash := CRASH.search(text):
		why = f"crashed: {crash.group()}"
	elif why is None and early not in (None, 0):
		why = f"esp-emu ended with code {early}: {text.strip().splitlines()[-1] if text.strip() else 'no output'}"
	elif why is None and "\nready: " not in text:
		why = f"the launcher wasn't ready after {o.timeout} s"
	elif why is None and rom and f"game: /sdcard/roms/{system}/{rom.name} (" not in text:
		why = "the game didn't start (see the pictures)"
	elif why is None and not done:
		why = f"the steps weren't done after {o.timeout} s (see --timeout)"
	elif why is None and rom and not rates:
		why = "the game reported no frame rate"
	return name, why, rates[-1] if rates else ""


def main():
	core = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
	ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	ap.add_argument("--firmware", type=Path, default=REPO / ".pio/build/esp32_p4_ev/firmware.factory.bin",
	                help="the merged image (default: the last build's)")
	ap.add_argument("--rom", action="append", default=[], metavar="SYSTEM=FILE", help="start this game; repeatable")
	ap.add_argument("--steps", help="what to do (see above)")
	ap.add_argument("--out", type=Path, help="a new folder for the results (default: a temporary one)")
	ap.add_argument("--timeout", type=int, default=90, help="real seconds a run may take (default %(default)s)")
	ap.add_argument("--jobs", type=int, default=max(1, min(4, (os.cpu_count() or 2) // 2)),
	                help="emulators at a time (default %(default)s)")
	ap.add_argument("--emulator-repo", type=Path, default=os.environ.get("ESP_EMULATOR_REPO"),
	                help="a clone of espressif/esp-emulator (default: $ESP_EMULATOR_REPO)")
	ap.add_argument("--esp-emu", default="esp-emu", help="the emulator program (default: %(default)s)")
	ap.add_argument("--chip-rom", type=Path, default=core / "packages/tool-esp-rom-elfs/esp32p4_rev0_rom.elf",
	                help="the older P4's ROM (default: PlatformIO's)")
	o = ap.parse_args()

	if not shutil.which(o.esp_emu):
		sys.exit(f"{o.esp_emu} not found: see https://github.com/espressif/esp-emulator")
	if not o.emulator_repo or not (o.emulator_repo / "tools/cosim_tcp").is_dir():
		sys.exit("--emulator-repo: needs a clone of the emulator's repository:\n"
		         "    git clone --depth 1 https://github.com/espressif/esp-emulator")
	for f in (o.firmware, o.chip_rom):
		if not f.is_file():
			sys.exit(f"{f} not found")
	if o.jobs < 1 or o.timeout < 1:
		sys.exit("--jobs and --timeout must be at least 1")

	steps = parse_steps(o.steps or (GAME_STEPS if o.rom else BOOT_STEPS))
	runs = [] if o.rom else [("boot", None, None, steps)]
	for i, spec in enumerate(o.rom, 1):
		system, _, file = spec.partition("=")
		rom = Path(file)
		if not re.fullmatch(r"[\w-]+(/[\w-]+)?", system) or not rom.is_file():
			sys.exit(f"--rom {spec}: needs SYSTEM=FILE, and the file must exist")
		runs.append((f"{i}_{system.replace('/', '_')}", system, rom, steps))
	if o.out:
		try:
			o.out.mkdir(parents=True)
		except FileExistsError:
			sys.exit(f"--out {o.out} exists already")
	else:
		o.out = Path(tempfile.mkdtemp(prefix="retro_metro_emu_out_"))
	print(f"results: {o.out}", flush=True)

	failed = 0
	with concurrent.futures.ProcessPoolExecutor(o.jobs, mp_context=multiprocessing.get_context("spawn")) as pool:
		for job in concurrent.futures.as_completed([pool.submit(run_one, o, *r) for r in runs]):
			name, why, rate = job.result()
			failed += why is not None
			print(f"{'FAIL' if why else 'ok  '} {name}{': ' + (why or rate) if why or rate else ''}", flush=True)
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main())
