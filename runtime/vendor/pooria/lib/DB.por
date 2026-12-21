# DB module: key-value database on a page store - persistent hash
# index, write-ahead log, transactions (begin/commit/rollback),
# crash recovery and integrity verification (spec 12.14).
#
# File format (see examples/database-readiness/README.md):
#   pages 4096 B, magic PODB, slot dir 12+4i, records grow down from
#   4092, page CRC over [0..4091] at [4092..4095]; records are
#   [version u8=1][klen u16][vlen u16][key][value][crc32]; WAL
#   [lsn 4][type 1][page_no 4][plen 2][payload][crc4].
#
# Process safety: open() takes an exclusive Files.lock on
# path+".lock" (2 s timeout) and refuses a second open of the same
# path in this process; close() releases both. Single writer per
# database; concurrent writers are rejected, not queued.
# Durability: commit order is WAL durable -> index -> pages durable.
# Not a production DBMS: no queries, no replication, no fairness
# guarantee on lock waits.
use Binary.
use Collections.
use Conversion.
use Files.

# Paths currently open in THIS process (double-open guard).
let open_paths as Map[Any, Any] be {}.


function u16(b as List[Any], off as Int) as Int
  return Binary.decode_int(b, off, 2, false, true).
end

function u32(b as List[Any], off as Int) as Int
  return Binary.decode_int(b, off, 4, false, true).
end

function set_u16(b as List[Any], off as Int, v as Int) as Void
  let e be Binary.encode_int(v, 2, false, true).
  set b[off] to e[0].
  set b[off + 1] to e[1].
end

function set_u32(b as List[Any], off as Int, v as Int) as Void
  let e be Binary.encode_int(v, 4, false, true).
  set b[off] to e[0].
  set b[off + 1] to e[1].
  set b[off + 2] to e[2].
  set b[off + 3] to e[3].
end

function zeros(n as Int) as List[Any]
  let out as List[Any] be [].
  let i be 0.
  while i < n do
    Collections.push(out, 0).
    set i to i + 1.
  end
  return out.
end

function slice(b as List[Any], at as Int, count as Int) as List[Any]
  let out as List[Any] be [].
  let i be 0.
  while i < count do
    Collections.push(out, b[at + i]).
    set i to i + 1.
  end
  return out.
end

function append_all(dst as List[Any], src as List[Any]) as Void
  let i be 0.
  while i < len(src) do
    Collections.push(dst, src[i]).
    set i to i + 1.
  end
end

function eq_bytes(a as List[Any], b as List[Any]) as Bool
  if len(a) != len(b) then
    return false.
  end
  let i be 0.
  while i < len(a) do
    if a[i] != b[i] then
      return false.
    end
    set i to i + 1.
  end
  return true.
end

function crc(b as List[Any]) as Int
  return Binary.crc32(b).
end

# FNV-style string hash folded into bucket count (index use).
function bucket_of(key as Text, buckets as Int) as Int
  let bs be Binary.str_bytes(key).
  let h as Int be 2166136261.
  let i be 0.
  while i < len(bs) do
    set h to (h * 31 + Conversion.expect_int(bs[i])) % 2147483647.
    set i to i + 1.
  end
  if h < 0 then
    set h to 0 - h.
  end
  return h % buckets.
end


let PAGE_SIZE as Int be 4096.
let PAGE_USABLE as Int be 4092.
let PAGE_MAGIC as Int be 1346454341.

function page_new(no as Int) as List[Any]
  let p be zeros(PAGE_SIZE).
  set_u32(p, 0, PAGE_MAGIC).
  set_u32(p, 4, no).
  set_u16(p, 8, 0).
  set_u16(p, 10, PAGE_USABLE).
  return p.
end

function page_count(p as List[Any]) as Int
  return u16(p, 8).
end

function page_free(p as List[Any]) as Int
  let dir_end as Int be 12 + 4 * page_count(p).
  return u16(p, 10) - dir_end.
end

function page_get(p as List[Any], i as Int) as List[Any]
  let base as Int be 12 + 4 * i.
  let off as Int be u16(p, base).
  let ln as Int be u16(p, base + 2).
  if ln == 0 then
    return [].
  end
  return slice(p, off, ln).
end

function page_add(p as List[Any], rec as List[Any]) as Bool
  let need as Int be 4 + len(rec).
  if page_free(p) < need then
    return false.
  end
  let n as Int be page_count(p).
  let rec_end as Int be u16(p, 10) - len(rec).
  set_u16(p, 10, rec_end).
  let i be 0.
  while i < len(rec) do
    set p[rec_end + i] to rec[i].
    set i to i + 1.
  end
  let base as Int be 12 + 4 * n.
  set_u16(p, base, rec_end).
  set_u16(p, base + 2, len(rec)).
  set_u16(p, 8, n + 1).
  return true.
end

# Remove slot i by rebuilding the page with the remaining records.
function page_delete(p as List[Any], i as Int) as Bool
  let n as Int be page_count(p).
  if i < 0 or i >= n then
    return false.
  end
  let keep as List[List[Any]] be [].
  let j be 0.
  while j < n do
    if j != i then
      Collections.push(keep, page_get(p, j)).
    end
    set j to j + 1.
  end
  let no as Int be u32(p, 4).
  let np be page_new(no).
  let k be 0.
  while k < len(keep) do
    page_add(np, keep[k]).
    set k to k + 1.
  end
  let t be 0.
  while t < PAGE_SIZE do
    set p[t] to np[t].
    set t to t + 1.
  end
  return true.
end

# Stamp the CRC so the page is ready for disk.
function page_seal(p as List[Any]) as Void
  let c as Int be crc(slice(p, 0, PAGE_USABLE)).
  set_u32(p, PAGE_USABLE, c).
end

# Integrity: magic, page number sanity, CRC.
function page_verify(p as List[Any], want_no as Int) as Bool
  if len(p) != PAGE_SIZE then
    return false.
  end
  if u32(p, 0) != PAGE_MAGIC then
    return false.
  end
  if want_no >= 0 and u32(p, 4) != want_no then
    return false.
  end
  let c as Int be u32(p, PAGE_USABLE).
  return c == crc(slice(p, 0, PAGE_USABLE)).
end


let STORE_MAGIC as Int be 1195725396.

function store_create(path as Text) as Int
  let h be Binary.open(path, "write").
  let head be zeros(4096).
  set head[0] to 80.
  set head[1] to 79.
  set head[2] to 68.
  set head[3] to 66.
  set head[4] to 49.
  set_u32(head, 5, 4096).
  set_u32(head, 9, 1).
  set_u32(head, 13, crc(slice(head, 0, 13))).
  Binary.write(h, head).
  Binary.sync(h).
  Binary.close(h).
  return 1.
end

function store_open(path as Text) as Int
  let h be Binary.open(path, "update").
  let head be Binary.read_at(h, 0, 4096).
  if len(head) != 4096 or head[0] != 80 or head[1] != 79 or head[2] != 68 or head[3] != 66 or head[4] != 49 then
    Binary.close(h).
    raise "bad database header".
  end
  let want as Int be u32(head, 13).
  if want != crc(slice(head, 0, 13)) then
    Binary.close(h).
    raise "database header checksum mismatch".
  end
  if u32(head, 5) != 4096 then
    Binary.close(h).
    raise "unsupported page size".
  end
  return h.
end

function store_page_count(h as Int) as Int
  let head be Binary.read_at(h, 0, 4096).
  return u32(head, 9).
end

function store_write_header(h as Int, count as Int) as Void
  let head be Binary.read_at(h, 0, 4096).
  set_u32(head, 9, count).
  set_u32(head, 13, crc(slice(head, 0, 13))).
  Binary.write_at(h, 0, head).
  Binary.flush(h).
end

function store_read_page(h as Int, no as Int) as List[Any]
  let off as Int be no * 4096.
  let p be Binary.read_at(h, off, 4096).
  if len(p) != 4096 then
    raise "short page read".
  end
  return p.
end

function store_write_page(h as Int, no as Int, p as List[Any]) as Void
  Binary.write_at(h, no * 4096, p).
  Binary.flush(h).
end

# Append a fresh zeroed page and return its number.
function store_alloc(h as Int) as Int
  let count as Int be store_page_count(h).
  let p be zeros(4096).
  set p[0] to 80.
  set p[1] to 79.
  set p[2] to 68.
  set p[3] to 69.
  set_u32(p, 4, count).
  Binary.write_at(h, count * 4096, p).
  store_write_header(h, count + 1).
  Binary.sync(h).
  return count.
end


let IDX_BUCKETS as Int be 64.

function idx_create(path as Text) as Void
  let h be Binary.open(path, "write").
  let head be zeros(4096).
  set head[0] to 80.
  set head[1] to 73.
  set head[2] to 68.
  set head[3] to 88.
  set_u32(head, 4, IDX_BUCKETS).
  Binary.write(h, head).
  let i as Int be 1.
  while i <= IDX_BUCKETS do
    let pg be page_new(i).
    page_seal(pg).
    Binary.write(h, pg).
    set i to i + 1.
  end
  Binary.sync(h).
  Binary.close(h).
end

function idx_bucket_page(key as Text) as Int
  return 1 + bucket_of(key, IDX_BUCKETS).
end

function idx_entry(key as Text, page_no as Int, slot as Int) as List[Any]
  let kb be Binary.str_bytes(key).
  let e as List[Any] be [].
  append_all(e, zeros(2)).
  append_all(e, kb).
  append_all(e, Binary.encode_int(page_no, 4, false, true)).
  append_all(e, Binary.encode_int(slot, 2, false, true)).
  set_u16(e, 0, len(kb)).
  return e.
end

function idx_put(path as Text, key as Text, page_no as Int, slot as Int) as Void
  let h be Binary.open(path, "update").
  let bno as Int be idx_bucket_page(key).
  let p be store_read_idx(h, bno).
  # replace an existing entry for the same key, else append
  let n as Int be page_count(p).
  let entry be idx_entry(key, page_no, slot).
  let replaced be false.
  let i be 0.
  while i < n do
    let rec be page_get(p, i).
    if len(rec) >= 2 and u16(rec, 0) == len(Binary.str_bytes(key)) then
      let klen as Int be u16(rec, 0).
      if eq_bytes(slice(rec, 2, klen), Binary.str_bytes(key)) then
        page_delete(p, i).
        page_add(p, entry).
        set replaced to true.
        set i to n.
      else
        set i to i + 1.
      end
    else
      set i to i + 1.
    end
  end
  if not replaced then
    page_add(p, entry).
  end
  page_seal(p).
  Binary.write_at(h, bno * 4096, p).
  Binary.sync(h).
  Binary.close(h).
end

# Returns [page_no, slot] or [] when the key is absent.
function idx_get(path as Text, key as Text) as List[Any]
  let h be Binary.open(path, "read").
  let bno as Int be idx_bucket_page(key).
  let p be store_read_idx(h, bno).
  Binary.close(h).
  let kb be Binary.str_bytes(key).
  let n as Int be page_count(p).
  let i be 0.
  while i < n do
    let rec be page_get(p, i).
    if len(rec) >= 2 then
      let klen as Int be u16(rec, 0).
      if klen == len(kb) and eq_bytes(slice(rec, 2, klen), kb) then
        return [u32(rec, 2 + klen), u16(rec, 6 + klen)].
      end
    end
    set i to i + 1.
  end
  return [].
end

function idx_remove(path as Text, key as Text) as Bool
  let h be Binary.open(path, "update").
  let bno as Int be idx_bucket_page(key).
  let p be store_read_idx(h, bno).
  let kb be Binary.str_bytes(key).
  let n as Int be page_count(p).
  let removed be false.
  let i be 0.
  while i < n do
    let rec be page_get(p, i).
    if len(rec) >= 2 and u16(rec, 0) == len(kb) then
      let klen as Int be u16(rec, 0).
      if eq_bytes(slice(rec, 2, klen), kb) then
        page_delete(p, i).
        set removed to true.
        set i to n.
      else
        set i to i + 1.
      end
    else
      set i to i + 1.
    end
  end
  if removed then
    page_seal(p).
    Binary.write_at(h, bno * 4096, p).
    Binary.sync(h).
  end
  Binary.close(h).
  return removed.
end

# Index files reuse the page layout; read a bucket page by number.
function store_read_idx(h as Int, no as Int) as List[Any]
  let p be Binary.read_at(h, no * 4096, 4096).
  if len(p) != 4096 then
    raise "short index page read".
  end
  return p.
end


let WAL_BEGIN as Int be 1.
let WAL_PAGE as Int be 2.
let WAL_COMMIT as Int be 3.
let WAL_ROLLBACK as Int be 4.

function wal_header_len() as Int
  return 11.
end

function wal_append(h as Int, lsn as Int, typ as Int, page_no as Int, payload as List[Any]) as Int
  let rec as List[Any] be [].
  append_all(rec, Binary.encode_int(lsn, 4, false, true)).
  append_all(rec, Binary.encode_int(typ, 1, false, true)).
  append_all(rec, Binary.encode_int(page_no, 4, false, true)).
  append_all(rec, Binary.encode_int(len(payload), 2, false, true)).
  append_all(rec, payload).
  append_all(rec, Binary.encode_int(crc(rec), 4, false, true)).
  let at as Int be Binary.size(h).
  Binary.write_at(h, at, rec).
  return at + len(rec).
end

# Scan the log. Returns a list of records:
#   [lsn, type, page_no, payload]  (payload = [] for non-page types)
# Stops at the first torn/invalid record; the caller truncates there.
function wal_scan(h as Int) as List[Any]
  let out as List[Any] be [].
  let total as Int be Binary.size(h).
  let pos as Int be 0.
  let bad be false.
  while not bad and pos + 15 <= total do
    let head be Binary.read_at(h, pos, 11).
    if len(head) != 11 then
      set bad to true.
    else
      let lsn as Int be u32(head, 0).
      let typ as Int be Conversion.expect_int(head[4]).
      let pno as Int be u32(head, 5).
      let plen as Int be u16(head, 9).
      let rest be Binary.read_at(h, pos + 11, plen + 4).
      if len(rest) != plen + 4 then
        set bad to true.
      else
        let body be slice(head, 0, 11).
        append_all(body, slice(rest, 0, plen)).
        let want as Int be u32(rest, plen).
        if want != crc(body) then
          set bad to true.
        else if typ < WAL_BEGIN or typ > WAL_ROLLBACK then
          set bad to true.
        else
          Collections.push(out, [lsn, typ, pno, slice(rest, 0, plen)]).
          set pos to pos + 11 + plen + 4.
        end
      end
    end
  end
  # return [records, valid_end] so the caller can truncate the tail
  Collections.push(out, [-1, 0, pos, []]).
  return out.
end

# Replay committed transactions. Returns [page_images, valid_end]
# where page_images is a list of [page_no, bytes] from committed txs
# (last writer wins), and valid_end is the offset to truncate at.
function wal_replay(h as Int) as List[Any]
  let scanned be wal_scan(h).
  let last as Int be len(scanned) - 1.
  let valid_end as Int be Conversion.expect_int(scanned[last][2]).
  let imgs as List[Any] be [].
  let open be false.
  let pending as List[Any] be [].
  let i be 0.
  while i < last do
    let rec be scanned[i].
    let typ as Int be Conversion.expect_int(rec[1]).
    if typ == WAL_BEGIN then
      set open to true.
      set pending to [].
    else if typ == WAL_PAGE and open then
      Collections.push(pending, [rec[2], rec[3]]).
    else if typ == WAL_COMMIT and open then
      let j be 0.
      while j < len(pending) do
        Collections.push(imgs, pending[j]).
        set j to j + 1.
      end
      set open to false.
      set pending to [].
    else if typ == WAL_ROLLBACK then
      set open to false.
      set pending to [].
    end
    set i to i + 1.
  end
  return [imgs, valid_end].
end


type Dirty { no as Int, bytes as List[Any] }

let last_recovery as Int be 0.

type Db { h as Int, wh as Int, path as Text, idx_path as Text, wal_path as Text, dirty as List[Dirty], idx_ops as List[Any], tx_open as Bool }

function db_wal_path(path as Text) as Text
  return path + ".wal".
end

function db_idx_path(path as Text) as Text
  return path + ".idx".
end

function open(path as Text) as Db
  if Collections.has(open_paths, path) then
    raise "DB: already open in this process: " + path.
  end
  if not Files.lock(path + ".lock", 2000) then
    raise "DB: database is locked by another process: " + path.
  end
  let fresh as Bool be not Files.exists(path).
  if fresh then
    store_create(path).
    idx_create(db_idx_path(path)).
    let wh0 be Binary.open(db_wal_path(path), "write").
    Binary.close(wh0).
  end
  let h as Int be store_open(path).
  let wh as Int be Binary.open(db_wal_path(path), "update").
  let db be Db { h: h, wh: wh, path: path, idx_path: db_idx_path(path), wal_path: db_wal_path(path), dirty: [], idx_ops: [], tx_open: false }.
  set last_recovery to recover(db).
  set open_paths[path] to true.
  return db.
end

function close(db as Db) as Void
  Binary.sync(db.h).
  Binary.sync(db.wh).
  Binary.close(db.h).
  Binary.close(db.wh).
  Collections.remove(open_paths, db.path).
  Files.unlock(db.path + ".lock").
end

# Overlay-aware page read: dirty (uncommitted) images win.
function get_page(db as Db, no as Int) as List[Any]
  let i be 0.
  while i < len(db.dirty) do
    let d be db.dirty[i].
    if Conversion.expect_int(d.no) == no then
      return d.bytes.
    end
    set i to i + 1.
  end
  return store_read_page(db.h, no).
end

function put_page(db as Db, no as Int, p as List[Any]) as Void
  if db.tx_open then
    let i be 0.
    let found be false.
    while i < len(db.dirty) do
      let d be db.dirty[i].
      if Conversion.expect_int(d.no) == no then
        set d.bytes to p.
        set found to true.
        set i to len(db.dirty).
      else
        set i to i + 1.
      end
    end
    if not found then
      Collections.push(db.dirty, Dirty { no: no, bytes: p }).
    end
  else
    store_write_page(db.h, no, p).
  end
end

# Index updates follow the transaction: stashed while a tx is open,
# applied after the pages are durable (commit) or discarded (rollback).
function idx_touch(db as Db, kind as Int, key as Text, no as Int, slot as Int) as Void
  if db.tx_open then
    Collections.push(db.idx_ops, [kind, key, no, slot]).
  else if kind == 1 then
    idx_put(db.idx_path, key, no, slot).
  else
    idx_remove(db.idx_path, key).
  end
end

function idx_apply(db as Db) as Void
  let i be 0.
  while i < len(db.idx_ops) do
    let op be db.idx_ops[i].
    let kind as Int be Conversion.expect_int(op[0]).
    let key as Text be Conversion.expect_text(op[1]).
    if kind == 1 then
      idx_put(db.idx_path, key, Conversion.expect_int(op[2]), Conversion.expect_int(op[3])).
    else
      idx_remove(db.idx_path, key).
    end
    set i to i + 1.
  end
  set db.idx_ops to [].
end

# All keys currently in the committed index (bucket order, sorted
# for determinism). Reads the index file directly: keys stashed by
# an open transaction are not visible until commit (same semantics
# as get for in-transaction puts).
function keys(db as Db) as List[Any]
  let out as List[Any] be [].
  let h be Binary.open(db.idx_path, "read").
  let b as Int be 1.
  while b <= IDX_BUCKETS do
    let p be store_read_idx(h, b).
    let n as Int be page_count(p).
    let i as Int be 0.
    while i < n do
      let rec be page_get(p, i).
      if len(rec) >= 2 then
        let klen as Int be u16(rec, 0).
        Collections.push(out, Binary.bytes_str(slice(rec, 2, klen))).
      end
      set i to i + 1.
    end
    set b to b + 1.
  end
  Binary.close(h).
  return Collections.sort(out).
end

function begin(db as Db) as Void
  if db.tx_open then
    raise "transaction already open".
  end
  set db.dirty to [].
  set db.idx_ops to [].
  set db.tx_open to true.
  wal_append(db.wh, 0, WAL_BEGIN, 0, []).
end

function commit(db as Db) as Void
  if not db.tx_open then
    raise "no open transaction".
  end
  let i be 0.
  while i < len(db.dirty) do
    let d be db.dirty[i].
    wal_append(db.wh, 0, WAL_PAGE, Conversion.expect_int(d.no), d.bytes).
    set i to i + 1.
  end
  wal_append(db.wh, 0, WAL_COMMIT, 0, []).
  Binary.sync(db.wh).
  idx_apply(db).
  let j be 0.
  while j < len(db.dirty) do
    let d be db.dirty[j].
    store_write_page(db.h, Conversion.expect_int(d.no), d.bytes).
    set j to j + 1.
  end
  Binary.sync(db.h).
  set db.dirty to [].
  set db.tx_open to false.
end

function rollback(db as Db) as Void
  if not db.tx_open then
    raise "no open transaction".
  end
  wal_append(db.wh, 0, WAL_ROLLBACK, 0, []).
  Binary.sync(db.wh).
  set db.dirty to [].
  set db.idx_ops to [].
  set db.tx_open to false.
end

# Record format v1 (documented in README):
#   [0]      version u8 (currently 1)
#   [1..2]   key length u16
#   [3..4]   value length u16
#   [5..]    key bytes, value bytes
#   [last 4] CRC-32 of every preceding byte
let RECORD_VERSION as Int be 1.

function make_record(key as Text, val as List[Any]) as List[Any]
  let kb be Binary.str_bytes(key).
  let r as List[Any] be [].
  append_all(r, zeros(5)).
  append_all(r, kb).
  append_all(r, val).
  set r[0] to RECORD_VERSION.
  set_u16(r, 1, len(kb)).
  set_u16(r, 3, len(val)).
  append_all(r, Binary.encode_int(crc(r), 4, false, true)).
  return r.
end

# Structural + version + CRC validation. Unknown versions and any
# malformation return false - never a partial/trusted read.
function record_ok(r as List[Any]) as Bool
  if len(r) < 9 then
    return false.
  end
  if r[0] != RECORD_VERSION then
    return false.
  end
  let klen as Int be u16(r, 1).
  let vlen as Int be u16(r, 3).
  if len(r) != 5 + klen + vlen + 4 then
    return false.
  end
  let want as Int be u32(r, len(r) - 4).
  return want == crc(slice(r, 0, len(r) - 4)).
end

function record_value(r as List[Any]) as List[Any]
  let klen as Int be u16(r, 1).
  let vlen as Int be u16(r, 3).
  return slice(r, 5 + klen, vlen).
end

# Store a record: replace in place, else first-fit page, else alloc.
# The key of a stored data record (layout: ver, klen, vlen, key...).
function record_key(r as List[Any]) as Text
  return Binary.bytes_str(slice(r, 5, u16(r, 1))).
end

# page_delete rebuilds the page without the deleted record, so every
# record that was AFTER the hole shifts down one slot. Their index
# entries still point at the old slots - re-point them. Call after
# page_delete, before page_add (which appends at the end).
function reindex_shift(db as Db, p as List[Any], no as Int, from_slot as Int, n_before as Int) as Void
  let j as Int be from_slot.
  while j < n_before - 1 do
    idx_touch(db, 1, record_key(page_get(p, j)), no, j).
    set j to j + 1.
  end
end

function put(db as Db, key as Text, val as List[Any]) as Bool
  let rec be make_record(key, val).
  let loc be idx_get(db.idx_path, key).
  if len(loc) > 0 then
    let no as Int be Conversion.expect_int(loc[0]).
    let slot as Int be Conversion.expect_int(loc[1]).
    let p be get_page(db, no).
    let n_before as Int be page_count(p).
    page_delete(p, slot).
    reindex_shift(db, p, no, slot, n_before).
    if not page_add(p, rec) then
      return false.
    end
    let new_slot as Int be page_count(p) - 1.
    page_seal(p).
    put_page(db, no, p).
    idx_touch(db, 1, key, no, new_slot).
    return true.
  end
  let count as Int be store_page_count(db.h).
  let no2 as Int be 1.
  let placed be false.
  while not placed and no2 < count do
    let p2 be get_page(db, no2).
    if page_add(p2, rec) then
      let slot2 as Int be page_count(p2) - 1.
      page_seal(p2).
      put_page(db, no2, p2).
      idx_touch(db, 1, key, no2, slot2).
      set placed to true.
    else
      set no2 to no2 + 1.
    end
  end
  if not placed then
    let no3 as Int be store_alloc(db.h).
    let p3 be page_new(no3).
    if not page_add(p3, rec) then
      return false.
    end
    let slot3 as Int be page_count(p3) - 1.
    page_seal(p3).
    put_page(db, no3, p3).
    idx_touch(db, 1, key, no3, slot3).
    set placed to true.
  end
  return placed.
end

# [1, value] when present, [0, []] when absent, [-1, []] on corrupt.
function get(db as Db, key as Text) as List[Any]
  let loc be idx_get(db.idx_path, key).
  if len(loc) == 0 then
    return [0, []].
  end
  let no as Int be Conversion.expect_int(loc[0]).
  let slot as Int be Conversion.expect_int(loc[1]).
  let p be get_page(db, no).
  let r be page_get(p, slot).
  if not record_ok(r) then
    return [-1, []].
  end
  return [1, record_value(r)].
end

function delete(db as Db, key as Text) as Bool
  let loc be idx_get(db.idx_path, key).
  if len(loc) == 0 then
    return false.
  end
  let no as Int be Conversion.expect_int(loc[0]).
  let slot as Int be Conversion.expect_int(loc[1]).
  let p be get_page(db, no).
  let n_before as Int be page_count(p).
  page_delete(p, slot).
  reindex_shift(db, p, no, slot, n_before).
  page_seal(p).
  put_page(db, no, p).
  idx_touch(db, 2, key, 0, 0).
  return true.
end

# Apply any committed-but-unapplied WAL images, then truncate the log.
# Returns the number of page images replayed.
function recover(db as Db) as Int
  let res be wal_replay(db.wh).
  let imgs be res[0].
  let valid_end as Int be Conversion.expect_int(res[1]).
  let n as Int be len(imgs).
  let i be 0.
  while i < n do
    let img be imgs[i].
    store_write_page(db.h, Conversion.expect_int(img[0]), Conversion.expect_list(img[1])).
    set i to i + 1.
  end
  # checkpoint: every committed image is durable in the store, so the
  # log restarts empty (redo is idempotent, so replay-then-reset is safe)
  Binary.truncate(db.wh, 0).
  Binary.sync(db.wh).
  Binary.sync(db.h).
  return n.
end

# Verify header + every page CRC. Returns [ok_pages, bad_pages].
function integrity(db as Db) as List[Any]
  let count as Int be store_page_count(db.h).
  let ok as Int be 0.
  let bad as Int be 0.
  let no as Int be 0.
  while no < count do
    let p be store_read_page(db.h, no).
    if no == 0 then
      if len(p) == 4096 and p[0] == 80 and p[1] == 79 and p[2] == 68 and p[3] == 66 then
        if u32(p, 13) == crc(slice(p, 0, 13)) then
          set ok to ok + 1.
        else
          set bad to bad + 1.
        end
      else
        set bad to bad + 1.
      end
    else if page_verify(p, no) then
      set ok to ok + 1.
    else
      set bad to bad + 1.
    end
    set no to no + 1.
  end
  return [ok, bad].
end
