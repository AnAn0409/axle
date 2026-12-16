# lamps_service — interface definition demo (command processors, YAML)

A vehicle lamp service built the generator-first way from a **YAML** OpenAPI interface definition —
a **control plane** (the command processors below) plus a **data-plane** download endpoint added in the
extend hook. One processor per command, headers in `include/`, sources in `src/`, shared `LampsStore`
(constructor-injected). Demonstrates **sync**, **async** (selfTest, 20s deadline), and **sse**
(events) handlers, with `x-axle-in` / `x-axle-out` DTO binding.

## Commands

| Path | Method | Kind | in → out |
|---|---|---|---|
| `/lamps/{id}` | GET | sync | → LampState |
| `/lamps/query` | POST | sync | LampIds → LampList |
| `/lamps/open` | POST | sync | LampIds → LampList |
| `/lamps/close` | POST | sync | LampIds → LampList |
| `/lamps/brightness` | POST | sync | BrightnessReq → BrightnessRsp |
| `/lamps/selfTest` | POST | **async** (20s) | LampIds → SelfTestResult |
| `/lamps/events` | GET | **sse** | → LampEvent |

## Layout

- `lamps.openapi.yaml` — the interface definition (command list + schemas).
- `include/` — `lamps_cfg.h` (business config struct), `lamps_store.h` (shared state, holds the
  parsed config), `<command>_processor.h`, `lamps_dto.gen.h`, `lamps_routes.gen.h` (generated).
- `src/` — `<command>_processor.cpp` (filled bodies), `lamps_routes.gen.cpp` (generated wiring),
  `lamps_extend.cpp` (escape-hatch hook, gets `store`).
- `plugin_entry.cpp` — calls `register_lamps_routes_gen(srv, config)`; `config` is the plugin's
  opaque json from `axle.json` `plugins[].config`, parsed into `LampsCfg` by the store.

## Workflow

```sh
# edit the interface definition (add a command = add a path), then regenerate (YAML needs PyYAML):
python3 ../../tools/axle_gen.py lamps.openapi.yaml --name lamps --out . --init
# fill src/*_processor.cpp bodies + include/lamps_store.h state
# build at the REPO ROOT (the root CMake includes this example; host + plugin land in <repo>/build):
cd ../.. && cmake -S . -B build -G Ninja && cmake --build build
```

## Run (host mode)

From the repo root (after the root build above):

```sh
./build/axle_host --config examples/lamps_service/axle.json
```

The committed `axle.json` loads `lamps_plugin.so` and points it at `lamps.config.json`
(the business config: `log_path`, `charset`) — edit either freely. `deploy/lamps.service`
is a reference systemd unit.

Standalone/SDK alternative: in `examples/lamps_service`, build with
`cmake -S . -B build -G Ninja -Daxle_DIR=<sdk>/lib/cmake/axle && cmake --build build`, then from
that directory run `<sdk>/bin/axle_host --config axle.json` (plugin path `./build/lamps_plugin.so`).

## curl walkthrough

```sh
AUTH='Authorization: Bearer lamp-secret'   # extend-hook auth: every route except /health and /lamps/events
curl -s -H "$AUTH" localhost:18080/lamps/1                          # {"id":1,"on":false,"brightness":50}
curl -s -XPOST -H "$AUTH" -H 'Content-Type: application/json' localhost:18080/lamps/open -d '{"ids":[1,2]}'        # on:true
curl -s -XPOST -H "$AUTH" -H 'Content-Type: application/json' localhost:18080/lamps/brightness -d '{"ids":[1],"delta":20}'  # 70
curl -s -XPOST -H "$AUTH" -H 'Content-Type: application/json' localhost:18080/lamps/selfTest -d '{"ids":[1,2]}'    # async
curl -sN localhost:18080/lamps/events                            # SSE (auth-exempt)
curl -s localhost:18080/health                                   # extend-hook /health (auth-exempt) -> {"ok":true,"lamps_on":N}
curl -s -H "$AUTH" localhost:18080/logs/lamp-1.log/content       # data-plane download (extend hook) -> log text
curl -s -H "$AUTH" -r 0-9 localhost:18080/logs/lamp-1.log/content -i | head -6   # Range -> 206 partial (resumable)
curl -s -XPOST -H 'Content-Type: application/json' localhost:18080/lamps/open -d '{"ids":[1]}' -i | head -1  # 401 (no token)
```

## Notes

- `x-axle-in`/`x-axle-out` bind DTO types (validated against `components.schemas`); handlers use
  `req.json_as<In>()` / `res.json(out)`.
- async selfTest: accept → `exec.post(...)` → `done.Finish(...)`; engine enforces the deadline (504).
- sse events: `s.send(StateChanged, ...)` from an executor thread; disconnect stops cooperatively.
- YAML gotcha: quote keys like `"on"` (YAML parses bare on/off/yes/no as booleans).
- Extend hook (`src/lamps_extend.cpp`, receives `store`): the only hand-written registration point.
  This demo adds a token-auth middleware (every route except `/health` and `/lamps/events` needs
  `Bearer lamp-secret`, reads included), a `/health` special endpoint that reads shared state from
  `store`, and a data-plane download `GET /logs/{name}/content` — `res.file()` streams it with
  Range/206, guarded against path traversal (the name must be a plain `[A-Za-z0-9._-]` token, no
  `..`).
