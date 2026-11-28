# Chiller — template instrument program on Nucleo

A minimal instrument (a simulated chiller) showing the layout every instrument program on Nucleo follows. The design and the libraries are described in Nucleo's `docs/instrument-apps.md`.

| Target | Role |
|---|---|
| `chiller_devices` | Driver interface (`ChillerDevice`); `SimulatedChiller` for tests and this template |
| `chiller_core` | State, commands, polling, local operator control; no window, no network |
| `chillerd` | The server: started at sign-in, keeps running when the window closes, local link and Nucleo agent |
| `chillerctl` | Command-line client: `chillerctl [--start] <command> name=value ...`, `chillerctl watch` |
| `chiller` | The window: a client only; starts `chillerd` when it is not running |

Build:
- Inside Nucleo's build, or on its own against installed Nucleo libraries:
  `cmake -S . -B build -DCMAKE_PREFIX_PATH="<Qt 6.8+>;<Nucleo prefix>"`, then `cmake --build build`, then `ctest --test-dir build`.
- All the programs land in `build/bin`.

Run:
- Copy `config/chiller.json.example` and adjust it.
- Start `chillerd --config chiller.json` (or `chiller --config chiller.json`, which starts it).
- Try `chillerctl status`, `chillerctl set_setpoint value=18`, `chillerctl take_control`, `chillerctl link on=true`.

To start a new instrument, follow `docs/instrument-apps.md` §10.
