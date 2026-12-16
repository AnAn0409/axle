# lamps_client — axle::Client demo

A runnable client exercising `axle::Client` against the [lamps_service](../lamps_service)
example, covering both planes:

- **control plane** — unary `get` / `post`, and an SSE `EventSource` (auto-reconnect +
  `Last-Event-ID`)
- **data plane** — `get_stream` (chunked, constant memory), `download`, and a resumable
  download (truncate to half, then continue via `Range`/206 guarded by `If-Range`)
- the per-call latency metric (`set_metrics_callback`)

## Run

Build the framework + examples at the repo root, start the service (see
[../lamps_service](../lamps_service)), then from the repo root:

```sh
./build/lamps_client 127.0.0.1 18080
```

It authenticates with the demo token (`Bearer lamp-secret`) via `set_default_headers`,
so the protected routes accept its calls. `/health` and `/lamps/events` are auth-exempt.
