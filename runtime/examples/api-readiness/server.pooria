# API readiness: a JSON CRUD API served by the POORIA stack itself -
# Web (HTTP server) + API (envelopes/validation) + DB (storage).
# Development-grade demo: no authentication, binds to 127.0.0.1,
# single process (DB.open holds the exclusive lock for the life of
# the server). Not production software.
#
# Run:
#   por run examples/api-readiness/server.por
# It prints "listening on http://127.0.0.1:<port>" (port 0 = any).
# Environment: POR_API_DB  - directory for items.db (default: temp)
#              POR_API_HOST/POR_API_PORT - bind address (default 127.0.0.1:0)
use Web.
use API.
use DB.
use JSON.
use Binary.
use Collections.
use Conversion.
use Files.
use Strings.

let db_dir as Text be Files.env_or("POR_API_DB", Files.temp_dir()).
let db be DB.open(Files.join(db_dir, "items.db")).

let app be Web.app().
# first middleware outermost: validation faults -> 400 envelopes
Web.middleware(app, API.errors()).
Web.middleware(app, Web.cors("*")).

Web.get(app, "/api/health", function(req as Request) as Map[Any, Any]
  return API.ok({"status": "up"}).
end).

# List every stored item (keys are "item:<id>").
Web.get(app, "/api/items", function(req as Request) as Map[Any, Any]
  let ks as List[Any] be DB.keys(db).
  let items as List[Any] be [].
  for k in ks do
    let key as Text be Conversion.expect_text(k).
    if Strings.starts_with(key, "item:") then
      let g be DB.get(db, key).
      if Conversion.expect_int(g[0]) == 1 then
        Collections.push(items, JSON.parse(Binary.bytes_str(Conversion.expect_list(g[1])))).
      end
    end
  end
  return API.ok(items).
end).

# Create: {"name": Text, "price": Num|Int} -> 201 with the item
# (auto id from the "seq" counter stored in the same DB).
Web.post(app, "/api/items", function(req as Request) as Map[Any, Any]
  let obj be API.body_object(req).
  let miss be API.missing_fields(obj, ["name", "price"]).
  if len(miss) > 0 then
    return API.bad_request("missing fields: " + Strings.join(miss, ",")).
  end
  let seq as Int be 1.
  let seq_g be DB.get(db, "seq").
  if Conversion.expect_int(seq_g[0]) == 1 then
    set seq to Conversion.expect_int(Binary.decode_int(Conversion.expect_list(seq_g[1]), 0, 4, false, true)) + 1.
  end
  let item be {"id": seq, "name": obj["name"], "price": obj["price"]}.
  if not DB.put(db, "item:" + to_text(seq), Binary.str_bytes(JSON.stringify(item))) then
    return API.server_error("item does not fit in a page").
  end
  DB.put(db, "seq", Binary.encode_int(seq, 4, false, true)).
  return API.created(item).
end).

# Read one item.
Web.get(app, "/api/items/:id", function(req as Request) as Map[Any, Any]
  let id as Text be API.path_param(req, "id").
  let g be DB.get(db, "item:" + id).
  if Conversion.expect_int(g[0]) == 1 then
    return API.ok(JSON.parse(Binary.bytes_str(Conversion.expect_list(g[1])))).
  end
  if Conversion.expect_int(g[0]) == -1 then
    return API.server_error("corrupt record").
  end
  return API.not_found("item " + id + " does not exist").
end).

# Replace one item (same validation as create; id is preserved).
Web.put(app, "/api/items/:id", function(req as Request) as Map[Any, Any]
  let id as Text be API.path_param(req, "id").
  let g be DB.get(db, "item:" + id).
  if Conversion.expect_int(g[0]) == 0 then
    return API.not_found("item " + id + " does not exist").
  end
  if Conversion.expect_int(g[0]) == -1 then
    return API.server_error("corrupt record").
  end
  let obj be API.body_object(req).
  let miss be API.missing_fields(obj, ["name", "price"]).
  if len(miss) > 0 then
    return API.bad_request("missing fields: " + Strings.join(miss, ",")).
  end
  let num_id as Int be 0.
  let id_ok as Bool be false.
  attempt
    set num_id to to_int(id).
    set id_ok to true.
  rescue e as Error
    set id_ok to false.
  end
  if not id_ok then
    return API.bad_request("id must be a positive integer").
  end
  let item be {"id": num_id, "name": obj["name"], "price": obj["price"]}.
  DB.put(db, "item:" + id, Binary.str_bytes(JSON.stringify(item))).
  return API.ok(item).
end).

# Delete one item.
Web.del(app, "/api/items/:id", function(req as Request) as Map[Any, Any]
  let id as Text be API.path_param(req, "id").
  if DB.delete(db, "item:" + id) then
    return API.no_content().
  end
  return API.not_found("item " + id + " does not exist").
end).

let host as Text be Files.env_or("POR_API_HOST", "127.0.0.1").
let port as Int be to_int(Files.env_or("POR_API_PORT", "0")).
Web.serve(app, host, port).
