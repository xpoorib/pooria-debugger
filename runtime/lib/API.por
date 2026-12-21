# API module: JSON REST helpers on top of Web (spec 12.13).
#
# Conventions:
# - Success envelope:   {"ok": true,  "data": <value>}
# - Error envelope:     {"ok": false, "error": {"code": "...", "message": "..."}}
# - Validation faults raised by this module carry the "API: " message
#   prefix; register API.errors() as the FIRST middleware and those
#   (plus JSON parse faults, kind "json") become 400 envelopes instead
#   of 500s. Everything else still surfaces as 500.

use Web.
use JSON.
use Collections.
use Conversion.
use Strings.

# ---- envelopes -----------------------------------------------------------

function ok(value as Any) as Map[Any, Any]
  return Web.json(200, {"ok": true, "data": value}).
end

function created(value as Any) as Map[Any, Any]
  return Web.json(201, {"ok": true, "data": value}).
end

function no_content() as Map[Any, Any]
  return Web.response(204, "").
end

function fail(status as Int, code as Text, message as Text) as Map[Any, Any]
  return Web.json(status, {"ok": false, "error": {"code": code, "message": message}}).
end

function bad_request(message as Text) as Map[Any, Any]
  return fail(400, "bad_request", message).
end

function unauthorized(message as Text) as Map[Any, Any]
  return fail(401, "unauthorized", message).
end

function forbidden(message as Text) as Map[Any, Any]
  return fail(403, "forbidden", message).
end

function not_found(message as Text) as Map[Any, Any]
  return fail(404, "not_found", message).
end

function conflict(message as Text) as Map[Any, Any]
  return fail(409, "conflict", message).
end

function server_error(message as Text) as Map[Any, Any]
  return fail(500, "server_error", message).
end

# ---- request access ------------------------------------------------------

# Body as any JSON value; empty body -> empty object. Invalid JSON
# raises with kind "json" (API.errors() turns it into a 400).
function body_json(req as Request) as Any
  if req.body == "" then
    let empty as Map[Any, Any] be {}.
    return empty.
  end
  return JSON.parse(req.body).
end

# Body as a JSON object; empty body -> {}. A valid JSON body that is
# not an object raises an "API: ..." fault.
function body_object(req as Request) as Map[Any, Any]
  let v as Any be body_json(req).
  if type_of(v) == "Map" then
    return Conversion.expect_map(v).
  end
  raise "API: JSON body must be an object".
end

# Body as a JSON array; empty body -> []. A valid JSON body that is
# not an array raises an "API: ..." fault.
function body_array(req as Request) as List[Any]
  let v as Any be body_json(req).
  if type_of(v) == "List" then
    return Conversion.expect_list(v).
  end
  raise "API: JSON body must be an array".
end

# Path parameter lookup; missing parameter raises (routing guarantees
# :name segments, so a miss is a programming error).
function path_param(req as Request, name as Text) as Text
  if Collections.has(req.params, name) then
    return req.params[name].
  end
  raise "API: missing path parameter '" + name + "'".
end

# Query parameter as Int. Missing OR non-numeric -> fallback
# (lenient by design; validate explicitly with missing_fields-style
# checks when a wrong value must be a 400).
function query_int(req as Request, name as Text, fallback as Int) as Int
  if not Collections.has(req.query, name) then
    return fallback.
  end
  let raw as Text be req.query[name].
  let v as Int be fallback.
  let parsed as Bool be false.
  attempt
    set v to to_int(raw).
    set parsed to true.
  rescue e as Error
    set parsed to false.
  end
  if not parsed then
    return fallback.
  end
  return v.
end

# ---- validation ----------------------------------------------------------

# Names from `fields` that are absent or null in `obj`. Empty result
# = valid. Never raises.
function missing_fields(obj as Map[Any, Any], fields as List[Any]) as List[Any]
  let missing as List[Any] be [].
  for f in fields do
    let name as Text be Conversion.expect_text(f).
    if not Collections.has(obj, name) then
      Collections.push(missing, name).
    else if obj[name] == nil then
      Collections.push(missing, name).
    end
  end
  return missing.
end

# Raise an "API: ..." fault unless cond holds.
function require(cond as Bool, message as Text) as Void
  if not cond then
    raise "API: " + message.
  end
end

# ---- error middleware ----------------------------------------------------

# FIRST middleware: turns JSON parse faults (kind "json") and this
# module's validation faults ("API: " prefix) into 400 envelopes;
# re-raises everything else for Web's dispatcher (-> 500).
function errors() as Func
  return function(req as Request, next as Func) as Map[Any, Any]
    attempt
      return Conversion.expect_map(next(req)).
    rescue e as Error
      if e.kind == "json" then
        return bad_request("invalid JSON body: " + e.message).
      end
      if Strings.starts_with(e.message, "API: ") then
        return bad_request(Strings.slice(e.message, 5, Strings.length(e.message))).
      end
      raise e.
    end
  end.
end
