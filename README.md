# Nucleo

One C++ engine core shared by the NUSBF Qt applications **guida-MX**, **CrystalEye** and **CREMP**.

Nucleo has three parts, built and versioned together:

- `nucleo` — the service: web API, projects, job queue and states, local and SLURM execution.
- `nucleo-tools` — the library every app's tools program is built on (task base class, logging, job folder format).
- `nucleo-gui` — the Qt library every app's window is built on (project list, job card, parameter form, theme).

Status: design in progress (`docs/design.md`). No code yet.

Technology: Qt 6.11, C++17, CMake + Ninja.
