# Process 1 of the persistence proof: create the database, write
# records (direct + transactional), close cleanly. A SEPARATE process
# (persist_read.por) reopens and validates them - see integration.sh
# db-persist-write / db-persist-read.
use Binary.
use DB.
use Conversion.
use Files.

let base as Text be Files.env_or("POR_DB_TMP", Files.temp_dir()).
let path as Text be Files.join(base, "persist.db").

if Files.exists(path) then
  Files.remove(path).
end
if Files.exists(path + ".wal") then
  Files.remove(path + ".wal").
end
if Files.exists(path + ".idx") then
  Files.remove(path + ".idx").
end

let d be DB.open(path).
DB.put(d, "alpha", Binary.str_bytes("first record")).
DB.put(d, "beta", Binary.str_bytes("second record")).
DB.begin(d).
DB.put(d, "gamma", Binary.str_bytes("tx record")).
DB.commit(d).
DB.close(d).
print("wrote 3 records").
