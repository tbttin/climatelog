# ClimateLog — Linux IoT Climate Telemetry Daemon & CLI

A lightweight, fault-tolerant Linux daemon and read-only inspection CLI written in C for simulating and persisting IoT environmental telemetry (temperature and humidity) into SQLite. Built around production Linux systems engineering practices: modular information hiding, zero-copy entity caching, atomic schema migrations with automatic backups, encapsulated transactional batching, hourly telemetry rollups, SQLite WAL concurrency, async-signal-safe shutdowns, and `systemd` least-privilege sandboxing.

---

## Architecture & Key Design Decisions

```text
                       +---------------------------------------+
                       |     Orchestrator (climate_log.c)      |
                       |   - CLI argument routing (-s/-a/-t/-l)|
                       |   - SIGINT/SIGTERM signal safety      |
                       |   - 1 Hz daemon sampling loop         |
                       +---------------------------------------+
                       |  |               |                |
         samples data--+  |               | ingests        | read-only queries
         v                |               v                v
+-------------------+     |     +-------------------+   +-------------------+
| Sensor Simulator  |     |     |   Core DB Engine  |   |   CLI Inspector   |
| (src/sensor.c)    |     |     |   (src/db.c)      |   |   (src/cli.c)     |
| - Diurnal cosine  |     |     | - Batch txns      |   | - Status summary  |
| - Fault injection |     |     | - Schema v3 migr. |   | - Recent log tail |
+-------------------+     |     | - Hourly rollups  |   | - Room analytics  |
                          |     +-------------------+   +-------------------+
                          |       |               |                |
                          |       v               +-------+--------+
                          |  +---------------+            |
                          |  | Entity Cache  |            |
                          |  | (registry.c)  |            |
                          |  | - Zero-copy   |            |
                          |  | - Str intern  |            |
                          |  +---------------+            |
                          v                               v
                 +-----------------+             +---------------------+
                 | systemd/journald|             | SQLite3 (WAL Mode)  |
                 | - <3>/<4>/<6>   |             | - Concurrent R/W    |
                 | - Sandboxed user|             | - STRICT tables     |
                 +-----------------+             +---------------------+
```

* **Strict Modular Encapsulation & Unified Statuses:** Public headers in `include/` expose only opaque handles (`struct db_context;`, `struct entity_registry;`) and a single shared domain status enum (`cl_status_t`), while SQLite handles, dynamic byte buffers, and low-level error mappers stay isolated inside private `.c`/`.h` files.
* **Zero-Copy Entity Registry (`src/registry.c`):** Maps devices and locations in memory using sparse, dynamically expanding byte buffers (`dyn_buf`) and an append-only deduplicated string pool, serving `const char *` lookups on the 1 Hz hot path without stack copies.
* **Atomic Schema Versioning & Automated Backups (`src/db_schema.c`):** Tracks `PRAGMA user_version` (currently `v3` using SQLite `STRICT` tables, `WITHOUT ROWID` rollups, and covering indexes), snapshots pre-migration backups (`*.v<ver>.bak`) via `sqlite3_backup`, and upgrades legacy schemas (`v0 -> v2 -> v3`) inside atomic transactions verified by `PRAGMA foreign_key_check`.
* **Encapsulated Transactional Batching & Hourly Rollups (`src/db.c`):** Manages SQLite transactions (`BEGIN` / `COMMIT` / `ROLLBACK`), batch accumulation (`DB_BATCH_LIMIT`), rollback cache synchronization, and hourly retention sweeps that aggregate expired logs into `climate_hourly` (`MIN`/`MAX`/`AVG` via weighted running averages) before deletion.
* **SQLite WAL Mode & Persistent Statements:** Uses Write-Ahead Logging (`PRAGMA journal_mode = WAL`) and `SQLITE_PREPARE_PERSISTENT` statements so concurrent read-only CLI queries (`-s`, `-a`, `-t`, `-l`) never block continuous 1 Hz daemon writes.
* **Async-Signal-Safe Shutdown:** Intercepts `SIGINT` and `SIGTERM` via `sigaction()` and a `volatile sig_atomic_t` flag to flush any pending in-flight batch to disk and run `PRAGMA optimize;` before closing database handles.
* **Hardened `systemd` Integration:** Runs under a dedicated unprivileged system account (`climatelog`) with `StateDirectory` management, kernel sandboxing (`ProtectSystem=strict`, `ProtectHome=yes`, `NoNewPrivileges=yes`), and `journald` severity prefixes (`<3>`, `<4>`, `<6>`, `<7>`).

---

## Project Structure

```text
.
├── include/                  # Public module interfaces
│   ├── cli.h                 # Read-only CLI query commands (-s, -a, -t, -l)
│   ├── config.h              # Simulation bounds, batch limits, and retention defaults
│   ├── console_log.h         # systemd-journald priority logging macros
│   ├── db.h                  # Opaque db_context handle & high-level ingestion API
│   ├── registry.h            # Opaque zero-copy device/location cache interface
│   ├── sensor.h              # Climate telemetry DTO struct & simulator interface
│   └── status.h              # Unified domain status codes (cl_status_t)
├── src/                      # Private subsystem implementations
│   ├── cli.c                 # SQLite read-only status, tail, and room analytics queries
│   ├── climate_log.c         # Entry point, getopt routing, signal setup, 1 Hz loop
│   ├── db.c                  # SQLite lifecycle, batching, hourly rollups & retention
│   ├── db_internal.c         # SQLite/registry error boundary & statement helpers
│   ├── db_internal.h         # Private DB subsystem header (SQLite handles & *_TRY macros)
│   ├── db_schema.c           # Schema v3 initialization, backups & v0->v2->v3 migrations
│   ├── registry.c            # Sparse dyn_buf storage & string-interning pool
│   ├── sensor.c              # Cosine diurnal temperature/humidity curve & fault injection
│   └── status.c              # Human-readable cl_status_t string formatting
├── tests/                    # Automated unit & integration test suites
│   ├── test_db.c             # Fresh init, schema migrations, batching & hourly rollups
│   └── test_registry.c       # Registry bounds, string interning & joined lookup tests
├── climatelog.service        # Hardened systemd unit file
├── Makefile                  # Production build (-O2) and system installation targets
└── Makefile.dev              # Development build (-O0 -g3, ASan/UBSan, strict warnings, tests)
```

---

## Prerequisites

* **OS:** Linux with `systemd`
* **Compiler & Build Tools:** `gcc`, `make` (optional: `ctags` for development indexing)
* **Libraries:** `libsqlite3-dev` (SQLite >= 3.38 for `STRICT` tables and `unixepoch()`) and `libm`

On Debian/Ubuntu:
```bash
sudo apt update && sudo apt install -y build-essential libsqlite3-dev
```

---

## Building, Testing & Development

### Run Unit & Integration Tests (ASan + UBSan)
`Makefile.dev` compiles with `-Wall -Wextra -Wshadow -Wswitch -Wmissing-declarations -Wmissing-prototypes -g3 -O0 -fsanitize=address,undefined`:
```bash
make -f Makefile.dev test
```

### Run Development Daemon (Local Database)
Defaults the database path to `./climatelog.db`:
```bash
make -f Makefile.dev run
```
Press `Ctrl+C` (`SIGINT`) to trigger a graceful shutdown and flush the active batch.

### Production Build
```bash
make clean && make
```

---

## CLI Inspection & Environment Overrides

You can query the database safely while the daemon is running (using `SQLITE_OPEN_READONLY` over WAL mode):

* **Print device, record, location, and sensor-fault totals:**
  ```bash
  climatelog -s
  ```
* **Print per-location `MIN`/`AVG`/`MAX` temperature and humidity analytics:**
  ```bash
  climatelog -a
  ```
* **Tail the last `<num>` most recent records:**
  ```bash
  climatelog -t 10
  ```
* **Filter tail (`-t`) or analytics (`-a`) output by location (case-insensitive):**
  ```bash
  climatelog -a -l floor_1_server_room_a
  climatelog -t 5 -l FLOOR_1_SERVER_ROOM_A
  ```
* **Enable verbose `<7>` debug output:**
  ```bash
  climatelog -v -s
  ```
* **Override the database file path at runtime:**
  ```bash
  CLIMATELOG_DB_FILE=./climatelog.db ./dev/climatelog -s -a -t 5
  ```

---

## Systemd Installation & Usage

Install the binary to `/usr/local/bin/climatelog`, create the unprivileged `climatelog` system user, and configure `/var/lib/climatelog`:

```bash
sudo make install
sudo systemctl daemon-reload
sudo systemctl enable --now climatelog
```

### Monitoring & Service Management
* **Check service status:**
  ```bash
  systemctl status climatelog
  ```
* **Follow live logs (`journald`):**
  ```bash
  journalctl -u climatelog -f
  ```
* **Filter warnings and errors only (sensor faults or out-of-ceiling device IDs):**
  ```bash
  journalctl -u climatelog -p warning
  ```
* **Query the production database via CLI:**
  ```bash
  sudo -u climatelog climatelog -s -a -t 10
  ```

### Uninstallation
Stop the service and remove installed binaries and unit files (database history in `/var/lib/climatelog` is preserved by default):
```bash
sudo systemctl disable --now climatelog
sudo make uninstall
sudo systemctl daemon-reload
```

---

## Roadmap

* **Historical Rollup Queries (`cli.c`):** Query `climate_hourly` alongside recent `climate_logs` in `-a` so analytics cover both the 30-day raw window and older rolled-up history.
* **External Configuration File:** Parse `/etc/climatelog.conf` (with `EnvironmentFile=` or `ConfigurationDirectory=climatelog` in `systemd`) to configure batch sizes, retention windows, and device ID ceilings without recompiling.
* **CLI Unit Tests (`tests/test_cli.c`):** Add automated tests covering `-s`, `-a`, `-t`, `-l` case-insensitive filtering, and invalid option rejection.
* **Hash-Indexed Registry & Pool (`registry.c`):** Replace linear string pool scans and direct ID indexing with open-addressing hash tables to support arbitrary non-contiguous hardware IDs.

---

## Acknowledgments

Designed, implemented, and configured from scratch as a Linux systems programming project, using Gemini as an architectural reviewer and code-audit sounding board.
