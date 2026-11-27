# Nucleo

One C++ engine core shared by the NUSBF Qt applications **guida-MX**, **CrystalEye** and **CREMP**.

- `nucleo` — the service: web API (`/api/v1`), projects, job queue and states, local and SLURM execution, the three records (job.json, SQLite per project, MariaDB per app), check-and-repair.
- `nucleo-tools` — the library every app's tools program is built on (task base class, logging, job folder format).
- `nucleo-run` — wrapper that time-stamps a job's terminal output and writes its exit code.
- `nucleo-gui` — the Qt library every app's window is built on (not written yet).

Design: [`docs/design.md`](docs/design.md) (approved 27/11/2026). Status: version 0.1.0, step 2 (§17 of the design).

## Build

Qt 6.11 (with Qt HTTP Server and Qt's Sources), CMake ≥ 3.21, Ninja, `libmariadb-dev`.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_PREFIX_PATH=/home/linuxhomes/software/qt-dynamic-6.8/6.11.1/gcc_64
cmake --build build
cd build && ctest --output-on-failure
```

Development service (storage, logs and the demo app inside `build/`):

```bash
build/src/service/nucleo --config build/nucleo-dev.conf serve
curl -H "Authorization: Munge $(munge -n)" localhost:8741/api/v1/apps
```
