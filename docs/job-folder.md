# The job folder

Every job's folder holds the same files; the list with who writes each (Nucleo or the tools program) is `design.md` §6.2, the logging rule §6.3. In short:

| File | Written by | Content |
|---|---|---|
| `job.json` | Nucleo | the job record, the truth (state, parents, execution, run id; `origin` and `rerunnable` for an adopted job, `adopt.md`) |
| `params.json` | Nucleo | the parameters as validated (defaults filled in) |
| `inputs.json` | Nucleo | the parents: job, task, state, folder, their `outputs.json` |
| `command.txt`, `rerun.sh` | Nucleo | the exact command; a script to run it again by hand |
| `slurm_script.sh`, `slurm.out`, `slurm.err` | Nucleo / SLURM | SLURM jobs only |
| `stdout.log`, `stderr.log` | `nucleo-run` | terminal output, time-stamped per line |
| `task.log` | tools (`ctx.log()`) | the normal log, for the user |
| `debug.log` | tools (`ctx.debug()`) | always full, for the developer |
| `events.jsonl` | Nucleo | every state change with time and cause |
| `environment.txt` | tools | machine, user, versions, environment |
| `timing.json`, `resources.json` | Nucleo | times and phases; CPU, memory, disk |
| `progress.json` | tools (`ctx.progress`) | fraction and message |
| `live.jsonl` | tools (`ctx.live`) | the window's live data, `{time, type, data}` per line |
| `outputs.json` | tools | output files and result values (at the end) |
| `tables.jsonl` | tools (`ctx.tableUpsert/tableUpdate/tableCommit`) | app-table writes with commit points (`app-tables.md`) |
| `tables_state.json` | Nucleo | how far `tables.jsonl` was applied: offset, commits, rows, error, dropped tail |
| `table_input_<name>.jsonl` | Nucleo | rows read before the start for the task's `table_inputs` |
| `table_request_<n>.json`, `table_reply_<n>.json(l)` | tools / Nucleo | a fresh read while the task runs (`readTableNow`); removed after use |
| `exit_code` | `nucleo-run` | the tools program's exit code |
| `io.json` | `nucleo-run` | bytes read and written by the tools program and everything it started (`read_bytes`/`write_bytes`: all reads and writes, also network storage; `storage_*`: local block devices), and the rates over the last interval; every 5 s and at the end, copied into `resources.json` (`io`). Sampled every second, so up to the last second of I/O before the program ends may be missing |
| `attempts/<n>/` | Nucleo | the previous attempt's files after a re-run |

The app's own files (results, plots, session state written by quick requests) sit beside these. Times inside JSON files are ISO 8601 UTC; times shown to people are `dd/MM/yyyy`.
