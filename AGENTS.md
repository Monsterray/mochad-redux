# mochad-redux Agent Instructions

The workspace `AGENTS.md` (one folder up, when this repository is checked out
inside the X10 workspace) defines safety, evidence, machine and Git
boundaries. This file adds Redux rules. It must not loosen the workspace file.

Redux is the C daemon for CM15A/CM19A controllers. It owns USB/controller
access, X10 wire encoding and decoding, normalized events, TCP services,
diagnostics and native installation.

- Read first: `docs/architecture/architecture.md`; for client-visible output,
  `docs/architecture/compatibility.md` and `docs/protocol/json-api.md`.
- Branches: `develop` is the default. Open PRs against `develop`.

## Invariants

- Keep MQTT, Home Assistant, Docker policy and device-model semantics out of
  Redux, unless protocol decoding needs the distinction.
- Keep native newline, XMLSocket NUL and OpenRemote framing.
- Keep default ports (1099 text, 1100 XML, 1101 OpenRemote), CLI/config
  precedence, version identity and behavior unless the task explicitly
  changes the documented contract.
- The bridge reads the `HEALTH` reply (`usb_connected`). The mochad-docker
  healthcheck will read it too (docker PR #19). A change to `HEALTH` or JSON
  fields needs a compatibility check against both consumers.
- Keep `make install` copy-only and `DESTDIR`-safe. Host integration belongs to
  `mochad-redux-setup`.
- Transport completion or controller acknowledgement does not mean the device
  physically activated.

## Validation

`.validation/capabilities.json` selects the commands. Fast profile:

```sh
scripts/validate/clang-format.sh
scripts/validate/shellcheck.sh
scripts/validate/strict-libusb-free-compile.sh
MOCHAD_SANITIZERS=disabled scripts/validate/unit-tests.sh
```

The `full` profile adds TCP diagnostics smoke, staged install, native setup,
version consistency, source archive and repository hygiene. Release evidence
runs unit tests with `MOCHAD_SANITIZERS=enabled`.

USB recovery, unplug/replug, CM15A-only behavior and RF output are
`HARDWARE REQUIRED` when no hardware session ran.

## Prohibited

- Do not change protocol output, USB lifecycle, command parsing, installation
  or version output as incidental cleanup.
- Do not duplicate bridge device profiles or Docker runtime policy.
- Do not open or transmit through hardware without the workspace hardware
  gates: restricted account, `/run/lock/x10-hardware.lock`, localhost ports
  `19000-19999`, house code `D`, reviewed scripts under `scripts/hardware/`,
  displayed commands, explicit human approval.
