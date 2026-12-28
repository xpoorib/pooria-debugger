# POORIA Database Readiness

Proof that POORIA can implement a persistent database engine in the
language itself. The engine now lives in the standard library as
**`lib/DB.pooria`** (`use DB.`); this directory holds the runnable
proofs. **This is a readiness demonstration, not a production
DBMS** — single writer per database (enforced with an exclusive
file lock on `path + ".lock"`), no in-process concurrency, no
queries.

Run it:

```sh
por run examples/database-readiness/demo.pooria
```

The cross-process persistence proof runs via `tests/integration.sh`
(`db-persist-write` then `db-persist-read`), and the whole directory
is gated by `tests/examples.sh` (every file must type-check; the demo
must print `ALL OK`).

## What it proves (all executable, asserted by `tests/integration.sh`)

| # | Capability | Where |
|---|---|---|
| 1 | Binary database file creation (header page + CRC) | `DB.store_create` |
| 2 | Page creation and reading (4096-byte slotted pages) | `DB.page_new`/`DB.page_get` |
| 3 | Record serialization/deserialization (length-prefixed + CRC) | `DB.make_record`/`DB.record_ok` |
| 4 | Persistent key-value storage surviving process restart | `DB.put`/`DB.get`, demo step 4 |
| 4b | **Separate-process** reopen + recovery (write in one `por run`, read in another) | `persist_write.pooria` → `persist_read.pooria`, integration `db-persist-*` |
| 4c | Exclusive cross-process lock + double-open guard | `DB.open` (`Files.lock` on `path + ".lock"`, spec 12.5/12.14) |
| 5 | Basic index (64-bucket hash → page/slot) | `DB.idx_put`/`DB.idx_get` |
| 6 | Transaction commit and rollback (buffered pages + stashed index ops) | `DB.begin`/`DB.commit`/`DB.rollback` |
| 7 | Recovery-oriented WAL records (redo committed, drop torn tail) | `DB.wal_replay`, `DB.recover` |
| 8 | Data integrity checks (per-page CRC-32, corruption detected) | `DB.page_verify`, `DB.integrity` |

## Design

- **Pages**: 4096 bytes; header (magic, page no, slot count, record
  area end), slot directory growing up, records packed from the end,
  CRC-32 over the first 4092 bytes.
- **Records (format v1)**: `[version u8=1][klen u16][vlen u16]
  [key][value][crc32]`. `record_ok` rejects unknown versions,
  length mismatches and CRC failures — malformed data returns a
  controlled miss, never a partial read.
- **Index**: separate file, 64 buckets, each bucket a slotted page;
  entries map key → (page, slot).
- **WAL**: append-only, `[lsn][type][page_no][plen][payload][crc32]`
  with types begin/page/commit/rollback. Recovery replays committed
  transactions (redo, idempotent), then checkpoints the log to empty.
  A torn tail (short or corrupt record) is truncated, never fatal.
- **Commit order**: WAL durable → index applied → pages written →
  durable. Every crash window is consistent with redo recovery.
- **Durability**: `Binary.sync` (fflush + fsync) at commit boundaries.

## Files

- `lib/DB.pooria` — the engine (standard library; format documented
  below and in spec §12.14).
- `demo.pooria` — the 10-step proof (integration-asserted transcript).
- `persist_write.pooria` / `persist_read.pooria` — the two-process
  persistence proof.

## Honest limitations

- Single writer: `DB.open` takes an exclusive OS file lock (2 s
  timeout) and a second `open` of the same path in one process
  raises; concurrent writers are rejected, not queued. No
  latch/mutex layer inside the process, no isolation levels beyond
  read-your-writes in a tx.
- No query language, no secondary indexes, no compaction/VACUUM.
- Non-transactional `put` writes pages directly (no WAL redo path).
- Index updates inside a transaction are stashed in memory and lost
  on crash before commit — correct, but only because the index is
  rebuilt from committed entries at commit time.
- Buffer pool / B+tree / LRU are out of scope here (they belong to
  the future `pooria-db` repository; this example proves the language
  and stdlib can express the primitives).
