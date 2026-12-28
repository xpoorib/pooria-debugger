# POORIA API Readiness

A complete JSON CRUD API served **by POORIA itself** - no Node, no
Python, no external runtime:

| layer | module | role |
|---|---|---|
| HTTP server | `Web` (spec 12.12) | routing, middleware, static, limits |
| JSON API | `API` (spec 12.13) | envelopes, validation, 400/500 mapping |
| storage | `DB` (spec 12.14) | pages, index, WAL, transactions, file lock |

**Development-grade demo, not production software**: no
authentication, binds to 127.0.0.1, one process (the server holds
the database\'s exclusive lock for its lifetime).

## Run

```sh
por run examples/api-readiness/server.pooria
# listening on http://127.0.0.1:<port>
```

Environment: `POR_API_DB` (data directory, default temp),
`POR_API_HOST`/`POR_API_PORT` (default `127.0.0.1:0` = any port).

## Endpoints

| method | path | body | success | errors |
|---|---|---|---|---|
| GET | `/api/health` | - | 200 `{ok,data:{status:up}}` | - |
| GET | `/api/items` | - | 200 `{ok,data:[item...]}` | - |
| POST | `/api/items` | `{name, price}` | 201 `{ok,data:item}` | 400 missing/bad JSON |
| GET | `/api/items/:id` | - | 200 `{ok,data:item}` | 404 envelope |
| PUT | `/api/items/:id` | `{name, price}` | 200 `{ok,data:item}` | 400/404 |
| DELETE | `/api/items/:id` | - | 204 empty | 404 envelope |

Item: `{"id": Int, "name": Text, "price": Int}` - stored as a JSON
value inside a `DB` record (`item:<id>` keys, `seq` counter key).

Envelope contract (spec 12.13): success `{ok:true, data}`; errors
`{ok:false, error:{code, message}}`. Malformed JSON and validation
faults become 400 via `API.errors()`; anything unexpected is a 500
and never takes the server down.

## Evidence

`tests/integration.sh` starts this server on an ephemeral port,
drives the whole CRUD lifecycle with the real `HTTP` client
(create x2, list, read, update, re-read, delete, 404, missing-field
400, bad-JSON 400, unknown route 404, health) and asserts the exact
transcript (`api-crud`). `tests/examples.sh` type-checks the file.
