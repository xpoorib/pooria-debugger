# Framework readiness example

A complete, runnable HTTP application written **entirely in POORIA**:
configuration, routing, middleware, JSON handlers and sockets all come
from the language and its standard library. No other language is
involved at runtime.

## Run

```sh
# serve on127.0.0.1:8080 until Ctrl+C (idle timeout after ~100s)
./por run examples/framework-readiness/app.pooria

# test mode: serve exactly N requests then exit (used by the suite)
POR_APP_PORT=0 POR_APP_MAX=4 ./por run examples/framework-readiness/app.pooria
```

Then, in another terminal:

```sh
curl -s http://127.0.0.1:8080/health
curl -s http://127.0.0.1:8080/items
curl -s http://127.0.0.1:8080/items/1
curl -s http://127.0.0.1:8080/items/99            # 404
curl -s -X POST -d '{"name":"gamma"}' http://127.0.0.1:8080/items
curl -s -X PUT  -d '{}' http://127.0.0.1:8080/health   # 405
```

## Layout

| file | role |
|------|------|
| `app.pooria` | entry point: HTTP parse/respond loop, dispatcher, wiring |
| `config.pooria` | `Config` record; defaults <- `key=value` file <- environment |
| `router.pooria` | route table, `:param` path segments, query parameters |
| `middleware.pooria` | `Func(handler) -> Func` onion chain (logging, headers) |
| `handlers.pooria` | JSON endpoints over an in-memory item store |

Configuration precedence: built-in defaults, then the file named by
`POR_APP_CONFIG` (`host=`, `port=`, `max_requests=` lines), then
`POR_APP_HOST`, `POR_APP_PORT`, `POR_APP_MAX`. `POR_APP_PORT=0` binds
an ephemeral port and prints `LISTEN <port>` (what the test greps).

## What this demonstrates

- multi-file modules (`use "router".`) with record types crossing files
- records, closures, first-class functions (`List[Func]` middleware)
- `attempt`/`rescue` for bad input (config values, JSON bodies)
- JSON responses (`JSON.stringify`) and dynamic request data through
  `Conversion.expect_*`
- raw TCP via `Net.` with timeouts, plus the `HTTP.` client for
  outbound calls (not used by the server itself)

## Honest limitations

- **Sequential**: one request at a time - accept, handle, close. There
  is no concurrency in POORIA yet; the async foundation is staged and
  documented, not implemented (see `docs/ASYNC_RUNTIME.md`).
- `Connection: close` only (no keep-alive, no HTTP pipelining).
- `Content-Length` uses `len()` (code points). Bodies in this example
  are ASCII; a byte-length API is pending for non-ASCII payloads.
- Minimal request parsing: no chunked transfer-encoding, no TLS, no
  redirects. Outbound HTTPS goes through the system `curl` (`HTTP.`).
- The server shuts down after ~100 s of idle accept timeouts when
  `POR_APP_MAX=0`.

The integration suite (`tests/integration.sh`, cases `poc-server-*`)
starts this server on an ephemeral port, exercises every endpoint with
`curl`, and asserts the responses; `tests/examples.sh` type-checks all
files in this directory.
