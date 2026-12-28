# Application handlers: JSON responses over an in-memory item store.
# Every handler is Func(req) -> resp; resp = { status, body, headers }.
use JSON.
use Conversion.
use Collections.

type Item { id as Int, name as Text }

# module state (top level runs once when imported)
let items as List[Item] be [Item { id: 1, name: "alpha" }, Item { id: 2, name: "beta" }].
let next_id as Int be 3.

function json_response(status as Int, body as Text) as Map[Any, Any]
  return { "status": status, "body": body, "headers": { "content-type": "application/json" } }.
end

function health(req as Map[Any, Any]) as Map[Any, Any]
  return json_response(200, JSON.stringify({ "ok": true, "service": "pooria-demo", "items": len(items) })).
end

function list_items(req as Map[Any, Any]) as Map[Any, Any]
  return json_response(200, JSON.stringify(items)).
end

function get_item(req as Map[Any, Any]) as Map[Any, Any]
  let params as Map[Any, Any] be Conversion.expect_map(req["params"]).
  let id_text as Text be Conversion.expect_text(params["id"]).
  let id as Int be 0.
  attempt
    set id to to_int(id_text).
  rescue e as Error
    return json_response(400, JSON.stringify({ "error": "bad id" })).
  end
  let i as Int be 0.
  while i < len(items) do
    if items[i].id == id then
      return json_response(200, JSON.stringify(items[i])).
    end
    set i to i + 1.
  end
  return json_response(404, JSON.stringify({ "error": "no item" })).
end

function create_item(req as Map[Any, Any]) as Map[Any, Any]
  attempt
    let doc as Map[Any, Any] be Conversion.expect_map(JSON.parse(Conversion.expect_text(req["body"]))).
    let name as Text be Conversion.expect_text(doc["name"]).
    let item be Item { id: next_id, name: name }.
    Collections.push(items, item).
    set next_id to next_id + 1.
    return json_response(201, JSON.stringify(item)).
  rescue e as Error
    return json_response(400, JSON.stringify({ "error": "bad json body" })).
  end
end

function method_not_allowed(req as Map[Any, Any]) as Map[Any, Any]
  return json_response(405, JSON.stringify({ "error": "method not allowed" })).
end
