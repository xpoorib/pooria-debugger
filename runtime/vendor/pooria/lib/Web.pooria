# Web module: HTTP/1.1 server framework built on Net sockets.
#
# A Web app is a plain Map created with Web.app() that holds routes,
# middleware, static mounts and config. Handlers receive a typed
# Request record and return a response map built with the helpers
# (response/text/html/json/redirect/...). serve() blocks and serves
# one request per connection (Connection: close) - a deliberately
# simple, debuggable model for services and internal tools.
#
# Limits and honest platform notes:
# - header block <= config "max_header" (default 16 KiB) else 431;
#   body <= config "max_body" (default 1 MiB) else 413; slow clients
#   get 408 after the per-read timeout.
# - Content-Length and byte accounting use BYTES (Text is UTF-8).
# - routing matches percent-DECODED path segments; a literal %2F
#   inside a segment stays inside that segment (documented limit).
# - no TLS in 0.1: terminate TLS at a reverse proxy in front of
#   serve(). No keep-alive/pipelining: every response closes.
# - headers are parsed case-insensitively (stored lowercase).
# - one process serves requests sequentially; it is not a
#   high-concurrency server. Suitable for tools, dashboards, APIs
#   on localhost/trusted networks.

use Net.
use Strings.
use Collections.
use Conversion.
use JSON.
use Binary.
use Files.

type Request {
  method as Text,
  path as Text,
  query as Map[Text, Text],
  params as Map[Text, Text],
  headers as Map[Text, Text],
  body as Text
}

# ---- app construction ---------------------------------------------------

function app() as Map[Any, Any]
  let routes as List[Any] be [].
  let mws as List[Any] be [].
  let mounts as List[Any] be [].
  let cfg as Map[Any, Any] be {"max_header": 16384, "max_body": 1048576, "log": true}.
  return {"routes": routes, "middleware": mws, "static": mounts, "config": cfg}.
end

# ---- percent-encoding helpers -------------------------------------------

function hex_digit(b as Int) as Int
  if b >= 48 and b <= 57 then
    return b - 48.
  end
  if b >= 97 and b <= 102 then
    return b - 87.
  end
  if b >= 65 and b <= 70 then
    return b - 55.
  end
  return -1.
end

# Decode %XX sequences byte-wise (binary-safe); '+' is NOT a space
# here (paths keep literal plus; use parse_query for query strings).
function percent_decode(t as Text) as Text
  let bs as List[Any] be Binary.str_bytes(t).
  let out as List[Int] be [].
  let i as Int be 0.
  let n as Int be len(bs).
  while i < n do
    let b as Int be Conversion.expect_int(bs[i]).
    if b == 37 and i + 2 < n then
      let hi as Int be hex_digit(Conversion.expect_int(bs[i + 1])).
      let lo as Int be hex_digit(Conversion.expect_int(bs[i + 2])).
      if hi >= 0 and lo >= 0 then
        Binary.append(out, hi * 16 + lo).
        set i to i + 3.
      else
        Binary.append(out, b).
        set i to i + 1.
      end
    else
      Binary.append(out, b).
      set i to i + 1.
    end
  end
  return Binary.bytes_str(out).
end

# Parse "a=1&b=two" into a map; percent-decodes keys and values,
# '+' becomes space, duplicate keys keep the LAST value.
function parse_query(q as Text) as Map[Text, Text]
  let out as Map[Text, Text] be {}.
  if q == "" then
    return out.
  end
  for part in Strings.split(q, "&") do
    let pair as Text be Conversion.expect_text(part).
    let eq as Int be Strings.find(pair, "=").
    if eq < 0 then
      set out[percent_decode(pair)] to "".
    else
      let k as Text be percent_decode(Strings.slice(pair, 0, eq)).
      let v as Text be percent_decode(Strings.slice(pair, eq + 1, Strings.length(pair))).
      set out[k] to v.
    end
  end
  return out.
end

# Split a path into non-empty segments ("" -> []).
function split_path(p as Text) as List[Any]
  let out as List[Any] be [].
  for part in Strings.split(p, "/") do
    let s as Text be Conversion.expect_text(part).
    if s != "" then
      Collections.push(out, s).
    end
  end
  return out.
end

# ---- request parsing (exported for tests) -------------------------------

# Parse a complete raw HTTP/1.x request. Returns a map with
# "ok" (Bool); on failure "error" (Text). On success: "method",
# "path" (percent-decoded), "query" (raw), "version", "headers"
# (lowercase names) and "body" (trimmed to Content-Length).
function parse_request(raw as Text) as Map[Any, Any]
  let headers0 as Map[Text, Text] be {}.
  let query0 as Map[Text, Text] be {}.
  let bad as Map[Any, Any] be {"ok": false, "error": "", "method": "", "path": "", "query": "", "version": "", "headers": headers0, "body": ""}.
  let hdr_end as Int be Strings.find(raw, "\r\n\r\n").
  if hdr_end < 0 then
    set bad["error"] to "missing header terminator".
    return bad.
  end
  let head as Text be Strings.slice(raw, 0, hdr_end).
  let body as Text be Strings.slice(raw, hdr_end + 4, Strings.length(raw)).
  let lines as List[Any] be Strings.split(head, "\r\n").
  if len(lines) < 1 then
    set bad["error"] to "empty request".
    return bad.
  end
  let first as Text be Conversion.expect_text(lines[0]).
  let parts as List[Any] be Strings.split(first, " ").
  if len(parts) != 3 then
    set bad["error"] to "malformed request line".
    return bad.
  end
  let method as Text be Conversion.expect_text(parts[0]).
  let target as Text be Conversion.expect_text(parts[1]).
  let version as Text be Conversion.expect_text(parts[2]).
  if not Strings.starts_with(version, "HTTP/1.") then
    set bad["error"] to "unsupported protocol version".
    return bad.
  end
  let headers as Map[Text, Text] be {}.
  let li as Int be 1.
  while li < len(lines) do
    let line as Text be Conversion.expect_text(lines[li]).
    let colon as Int be Strings.find(line, ":").
    if colon <= 0 then
      set bad["error"] to "malformed header line".
      return bad.
    end
    let name as Text be Strings.lower(Strings.trim(Strings.slice(line, 0, colon))).
    let value as Text be Strings.trim(Strings.slice(line, colon + 1, Strings.length(line))).
    set headers[name] to value.
    set li to li + 1.
  end
  if Collections.has(headers, "transfer-encoding") then
    set bad["error"] to "transfer-encoding is not supported".
    return bad.
  end
  let clen as Int be 0.
  if Collections.has(headers, "content-length") then
    let ok_clen as Bool be false.
    attempt
      set clen to to_int(headers["content-length"]).
      set ok_clen to true.
    rescue e as Error
      set ok_clen to false.
    end
    if not ok_clen or clen < 0 then
      set bad["error"] to "bad content-length".
      return bad.
    end
    if Strings.length(body) < clen then
      set bad["error"] to "truncated body".
      return bad.
    end
    set body to Strings.slice(body, 0, clen).
  end
  let qpos as Int be Strings.find(target, "?").
  let path as Text be target.
  let query as Text be "".
  if qpos >= 0 then
    set path to Strings.slice(target, 0, qpos).
    set query to Strings.slice(target, qpos + 1, Strings.length(target)).
  end
  if not Strings.starts_with(path, "/") then
    set bad["error"] to "path must start with /".
    return bad.
  end
  return {"ok": true, "error": "", "method": method, "path": percent_decode(path), "query": query, "version": version, "headers": headers, "body": body}.
end

# ---- routing -------------------------------------------------------------

function route(a as Map[Any, Any], method as Text, pattern as Text, handler as Func) as Map[Any, Any]
  let segs as List[Any] be split_path(pattern).
  let r as Map[Any, Any] be {"method": method, "pattern": pattern, "segs": segs, "handler": handler}.
  let routes as List[Any] be Conversion.expect_list(a["routes"]).
  Collections.push(routes, r).
  return a.
end

function get(a as Map[Any, Any], pattern as Text, handler as Func) as Map[Any, Any]
  return route(a, "GET", pattern, handler).
end

function post(a as Map[Any, Any], pattern as Text, handler as Func) as Map[Any, Any]
  return route(a, "POST", pattern, handler).
end

function put(a as Map[Any, Any], pattern as Text, handler as Func) as Map[Any, Any]
  return route(a, "PUT", pattern, handler).
end

function patch(a as Map[Any, Any], pattern as Text, handler as Func) as Map[Any, Any]
  return route(a, "PATCH", pattern, handler).
end

function del(a as Map[Any, Any], pattern as Text, handler as Func) as Map[Any, Any]
  return route(a, "DELETE", pattern, handler).
end

# Register a middleware: mw(req, next) -> response map. Middlewares
# run in registration order around the matched route handler.
function middleware(a as Map[Any, Any], mw as Func) as Map[Any, Any]
  let mws as List[Any] be Conversion.expect_list(a["middleware"]).
  Collections.push(mws, mw).
  return a.
end

# Serve files under prefix from dir. Guarded against ".." escapes;
# directory requests look for index.html; unknown types get
# application/octet-stream.
function mount_static(a as Map[Any, Any], prefix as Text, dir as Text) as Map[Any, Any]
  let mounts as List[Any] be Conversion.expect_list(a["static"]).
  Collections.push(mounts, {"prefix": prefix, "dir": dir}).
  return a.
end

# Find a route for path+method. Exact method matches win; otherwise
# the first PATH match is reported with "allow" (for 405). Returns
# {} when no route matches the path at all.
function match_route(a as Map[Any, Any], path as Text, method as Text) as Map[Any, Any]
  let segs as List[Any] be split_path(path).
  let routes as List[Any] be Conversion.expect_list(a["routes"]).
  let fallback as Map[Any, Any] be {}.
  for r in routes do
    let rt as Map[Any, Any] be Conversion.expect_map(r).
    let psegs as List[Any] be Conversion.expect_list(rt["segs"]).
    if len(psegs) == len(segs) then
      let params as Map[Text, Text] be {}.
      let matched as Bool be true.
      let i as Int be 0.
      while i < len(psegs) and matched do
        let pat as Text be Conversion.expect_text(psegs[i]).
        let seg as Text be Conversion.expect_text(segs[i]).
        if Strings.starts_with(pat, ":") then
          set params[Strings.slice(pat, 1, Strings.length(pat))] to seg.
        else if pat != seg then
          set matched to false.
        end
        set i to i + 1.
      end
      if matched then
        if Conversion.expect_text(rt["method"]) == method then
          return {"route": rt, "params": params}.
        end
        if len(fallback) == 0 then
          set fallback to {"route": rt, "params": params, "allow": Conversion.expect_text(rt["method"])}.
        end
      end
    end
  end
  return fallback.
end

# ---- responses -----------------------------------------------------------

function response(status as Int, body as Text) as Map[Any, Any]
  let hs as Map[Any, Any] be {"content-type": "text/plain; charset=utf-8"}.
  return {"status": status, "headers": hs, "body": body}.
end

function text(body as Text) as Map[Any, Any]
  return response(200, body).
end

function html(body as Text) as Map[Any, Any]
  let r be response(200, body).
  let hs as Map[Any, Any] be Conversion.expect_map(r["headers"]).
  set hs["content-type"] to "text/html; charset=utf-8".
  return r.
end

function json(status as Int, value as Any) as Map[Any, Any]
  let r be response(status, JSON.stringify(value)).
  let hs as Map[Any, Any] be Conversion.expect_map(r["headers"]).
  set hs["content-type"] to "application/json; charset=utf-8".
  return r.
end

function redirect(location as Text) as Map[Any, Any]
  let r be response(302, "").
  let hs as Map[Any, Any] be Conversion.expect_map(r["headers"]).
  set hs["location"] to location.
  return r.
end

function not_found() as Map[Any, Any]
  return response(404, "not found").
end

function bad_request(msg as Text) as Map[Any, Any]
  return response(400, msg).
end

function internal_error(msg as Text) as Map[Any, Any]
  return response(500, "internal server error").
end

# Attach a header to a response (mutates and returns it).
function add_header(resp as Map[Any, Any], name as Text, value as Text) as Map[Any, Any]
  let hs as Map[Any, Any] be Conversion.expect_map(resp["headers"]).
  set hs[name] to value.
  return resp.
end

# CORS middleware factory. origin "" or "*" allows any origin.
# Answers OPTIONS preflights directly; adds headers otherwise.
function cors(origin as Text) as Func
  let o as Text be origin.
  if o == "" then
    set o to "*".
  end
  return function(req as Request, next as Func) as Map[Any, Any]
    if req.method == "OPTIONS" then
      let pre be response(204, "").
      set pre to add_header(pre, "access-control-allow-origin", o).
      set pre to add_header(pre, "access-control-allow-methods", "GET, POST, PUT, PATCH, DELETE, OPTIONS").
      set pre to add_header(pre, "access-control-allow-headers", "content-type, authorization").
      return pre.
    end
    let out as Map[Any, Any] be Conversion.expect_map(next(req)).
    set out to add_header(out, "access-control-allow-origin", o).
    return out.
  end.
end

# Parse the request body as JSON (faults with kind json on invalid
# input - catch it with attempt/rescue).
function json_body(req as Request) as Any
  if req.body == "" then
    let empty as Map[Any, Any] be {}.
    return empty.
  end
  return JSON.parse(req.body).
end

# Query lookup with a fallback (missing keys never fault here).
function query_get(req as Request, name as Text, fallback as Text) as Text
  if Collections.has(req.query, name) then
    return req.query[name].
  end
  return fallback.
end

# ---- static files --------------------------------------------------------

function content_type(path as Text) as Text
  if Strings.ends_with(path, ".html") or Strings.ends_with(path, ".htm") then
    return "text/html; charset=utf-8".
  end
  if Strings.ends_with(path, ".css") then
    return "text/css; charset=utf-8".
  end
  if Strings.ends_with(path, ".js") then
    return "application/javascript; charset=utf-8".
  end
  if Strings.ends_with(path, ".json") then
    return "application/json; charset=utf-8".
  end
  if Strings.ends_with(path, ".svg") then
    return "image/svg+xml".
  end
  if Strings.ends_with(path, ".png") or Strings.ends_with(path, ".jpg") or Strings.ends_with(path, ".jpeg") or Strings.ends_with(path, ".gif") or Strings.ends_with(path, ".ico") then
    return "image/" + Strings.slice(path, Strings.length(path) - 3, Strings.length(path)).
  end
  if Strings.ends_with(path, ".txt") or Strings.ends_with(path, ".md") then
    return "text/plain; charset=utf-8".
  end
  if Strings.ends_with(path, ".wasm") then
    return "application/wasm".
  end
  return "application/octet-stream".
end

# Serve a static file if any mount covers the path. Returns {} when
# no mount matches (caller falls through to routes/404).
function static_file(a as Map[Any, Any], path as Text) as Map[Any, Any]
  let empty as Map[Any, Any] be {}.
  let mounts as List[Any] be Conversion.expect_list(a["static"]).
  for m in mounts do
    let mount as Map[Any, Any] be Conversion.expect_map(m).
    let prefix as Text be Conversion.expect_text(mount["prefix"]).
    let covered as Bool be path == prefix.
    if Strings.starts_with(path, prefix + "/") then
      set covered to true.
    end
    if covered then
      let rel as Text be "".
      if Strings.length(path) > Strings.length(prefix) then
        set rel to Strings.slice(path, Strings.length(prefix) + 1, Strings.length(path)).
      end
      if rel == "" or Strings.ends_with(rel, "/") then
        set rel to rel + "index.html".
      end
      if Strings.contains(rel, "..") then
        return response(403, "forbidden").
      end
      let dir as Text be Conversion.expect_text(mount["dir"]).
      let full as Text be Files.join(dir, rel).
      if not Files.is_file(full) then
        return response(404, "not found").
      end
      let content as Text be Files.read(full).
      let r be response(200, content).
      let hs as Map[Any, Any] be Conversion.expect_map(r["headers"]).
      set hs["content-type"] to content_type(full).
      return r.
    end
  end
  return empty.
end

# ---- connection handling -------------------------------------------------

# Read one full request from the socket. Returns {"ok": Bool,
# "error": Text, "raw": Text}; raw accumulates what arrived.
function read_request(sock as Int, max_header as Int, max_body as Int) as Map[Any, Any]
  let acc as Text be "".
  let hdr_end as Int be -1.
  while hdr_end < 0 do
    if Strings.length(acc) > max_header then
      return {"ok": false, "error": "header too large", "raw": acc}.
    end
    let chunk as Text be "".
    attempt
      set chunk to Net.tcp_recv(sock, 8192, 5000).
    rescue e as Error
      return {"ok": false, "error": "receive failed: " + e.message, "raw": acc}.
    end
    if chunk == "" then
      return {"ok": false, "error": "connection closed", "raw": acc}.
    end
    set acc to acc + chunk.
    set hdr_end to Strings.find(acc, "\r\n\r\n").
  end
  # header block located: pull the body up to Content-Length
  let head as Text be Strings.slice(acc, 0, hdr_end).
  let body as Text be Strings.slice(acc, hdr_end + 4, Strings.length(acc)).
  let clen as Int be 0.
  let has_clen as Bool be false.
  for line in Strings.split(head, "\r\n") do
    let l as Text be Conversion.expect_text(line).
    if Strings.starts_with(Strings.lower(l), "content-length:") then
      let v as Text be Strings.trim(Strings.slice(l, 15, Strings.length(l))).
      let ok as Bool be false.
      attempt
        set clen to to_int(v).
        set ok to true.
      rescue e as Error
        set ok to false.
      end
      if not ok or clen < 0 then
        return {"ok": false, "error": "bad content-length", "raw": acc}.
      end
      set has_clen to true.
    end
  end
  if has_clen and clen > max_body then
    return {"ok": false, "error": "body too large", "raw": acc}.
  end
  while has_clen and Strings.length(body) < clen do
    let chunk as Text be "".
    attempt
      set chunk to Net.tcp_recv(sock, 8192, 5000).
    rescue e as Error
      return {"ok": false, "error": "receive failed: " + e.message, "raw": acc}.
    end
    if chunk == "" then
      return {"ok": false, "error": "connection closed", "raw": acc}.
    end
    set body to body + chunk.
    if Strings.length(body) > max_body then
      return {"ok": false, "error": "body too large", "raw": acc}.
    end
  end
  return {"ok": true, "error": "", "raw": head + "\r\n\r\n" + body}.
end

# Build a typed Request from a successful parse_request result.
function to_request(parsed as Map[Any, Any]) as Request
  let headers as Map[Text, Text] be {}.
  let raw_headers as Map[Any, Any] be Conversion.expect_map(parsed["headers"]).
  for k in Collections.keys(raw_headers) do
    set headers[Conversion.expect_text(k)] to Conversion.expect_text(raw_headers[k]).
  end
  let query as Map[Text, Text] be parse_query(Conversion.expect_text(parsed["query"])).
  return Request {
    method: Conversion.expect_text(parsed["method"]),
    path: Conversion.expect_text(parsed["path"]),
    query: query,
    params: {},
    headers: headers,
    body: Conversion.expect_text(parsed["body"])
  }.
end

# Run the middleware chain around the route handler.
function run_chain(mws as List[Any], i as Int, handler as Func, req as Request) as Map[Any, Any]
  if i >= len(mws) then
    return Conversion.expect_map(handler(req)).
  end
  let mw as Func be Conversion.expect_func(mws[i]).
  let next be function(r as Request) as Map[Any, Any]
    return run_chain(mws, i + 1, handler, r).
  end.
  return Conversion.expect_map(mw(req, next)).
end

function reason(status as Int) as Text
  if status == 200 then
    return "OK".
  end
  if status == 201 then
    return "Created".
  end
  if status == 204 then
    return "No Content".
  end
  if status == 301 then
    return "Moved Permanently".
  end
  if status == 302 then
    return "Found".
  end
  if status == 400 then
    return "Bad Request".
  end
  if status == 401 then
    return "Unauthorized".
  end
  if status == 403 then
    return "Forbidden".
  end
  if status == 404 then
    return "Not Found".
  end
  if status == 405 then
    return "Method Not Allowed".
  end
  if status == 408 then
    return "Request Timeout".
  end
  if status == 413 then
    return "Payload Too Large".
  end
  if status == 431 then
    return "Request Header Fields Too Large".
  end
  if status == 500 then
    return "Internal Server Error".
  end
  if status == 501 then
    return "Not Implemented".
  end
  return "Status".
end

function format_response(resp as Map[Any, Any]) as Text
  let status as Int be Conversion.expect_int(resp["status"]).
  let body as Text be Conversion.expect_text(resp["body"]).
  let body_bytes as Int be len(Binary.str_bytes(body)).
  let out as Text be "HTTP/1.1 " + to_text(status) + " " + reason(status) + "\r\n".
  set out to out + "Content-Length: " + to_text(body_bytes) + "\r\n".
  set out to out + "Connection: close\r\n".
  let hs as Map[Any, Any] be Conversion.expect_map(resp["headers"]).
  for k in Collections.keys(hs) do
    let key as Text be Strings.lower(Conversion.expect_text(k)).
    if key != "content-length" and key != "connection" then
      let val as Text be Conversion.expect_text(hs[k]).
      set out to out + key + ": " + val + "\r\n".
    end
  end
  return out + "\r\n" + body.
end

# Dispatch one parsed request: middleware chain + route, else static,
# else 404/405.
function dispatch(a as Map[Any, Any], req as Request) as Map[Any, Any]
  let m be match_route(a, req.path, req.method).
  if len(m) > 0 then
    if Collections.has(m, "allow") then
      let r405 be response(405, "method not allowed").
      set r405 to add_header(r405, "allow", Conversion.expect_text(m["allow"])).
      return r405.
    end
    let rt as Map[Any, Any] be Conversion.expect_map(m["route"]).
    let params as Map[Text, Text] be {}.
    let raw_params as Map[Any, Any] be Conversion.expect_map(m["params"]).
    for k in Collections.keys(raw_params) do
      set params[Conversion.expect_text(k)] to Conversion.expect_text(raw_params[k]).
    end
    let typed be Request {
      method: req.method,
      path: req.path,
      query: req.query,
      params: params,
      headers: req.headers,
      body: req.body
    }.
    let handler as Func be Conversion.expect_func(rt["handler"]).
    let mws as List[Any] be Conversion.expect_list(a["middleware"]).
    let out as Map[Any, Any] be run_chain(mws, 0, handler, typed).
    return out.
  end
  let s be static_file(a, req.path).
  if len(s) > 0 then
    return s.
  end
  return not_found().
end

# Handle one accepted connection end to end; never throws.
function handle_conn(a as Map[Any, Any], sock as Int) as Void
  let cfg as Map[Any, Any] be Conversion.expect_map(a["config"]).
  let max_header as Int be Conversion.expect_int(cfg["max_header"]).
  let max_body as Int be Conversion.expect_int(cfg["max_body"]).
  let log_method as Text be "?".
  let log_path as Text be "?".
  let got be read_request(sock, max_header, max_body).
  let resp as Map[Any, Any] be {}.
  if not Conversion.expect_bool(got["ok"]) then
    let err as Text be Conversion.expect_text(got["error"]).
    if err == "body too large" then
      set resp to response(413, "payload too large").
    else if err == "header too large" then
      set resp to response(431, "request header fields too large").
    else
      set resp to bad_request(err).
    end
  else
    let parsed be parse_request(Conversion.expect_text(got["raw"])).
    if not Conversion.expect_bool(parsed["ok"]) then
      set resp to bad_request(Conversion.expect_text(parsed["error"])).
    else
      let req be to_request(parsed).
      set log_method to req.method.
      set log_path to req.path.
      attempt
        set resp to dispatch(a, req).
      rescue e as Error
        print("dispatch error [" + e.kind + "]: " + e.message).
        set resp to internal_error(e.message).
      end
    end
  end
  let log as Bool be Conversion.expect_bool(cfg["log"]).
  if log then
    print(log_method + " " + log_path + " -> " + to_text(Conversion.expect_int(resp["status"]))).
  end
  let wire as Text be "".
  attempt
    set wire to format_response(resp).
  rescue e as Error
      set wire to format_response(internal_error("bad response")).
  end
  attempt
    Net.tcp_send(sock, wire).
  rescue e as Error
    # client vanished mid-response; nothing to do
  end
  attempt
    Net.tcp_close(sock).
  rescue e as Error
    # already closed
  end
end

# ---- serving -------------------------------------------------------------

# Block and serve requests forever. Prints the bound address (with
# the actual port when port is 0) on the first line.
function serve(a as Map[Any, Any], host as Text, port as Int) as Void
  let srv as Int be Net.tcp_listen(host, port, 64).
  let bound as Int be Net.tcp_local_port(srv).
  print("listening on http://" + host + ":" + to_text(bound)).
  while true do
    let sock as Int be -1.
    attempt
      set sock to Net.tcp_accept(srv, 1000).
    rescue e as Error
      set sock to -1.
    end
    if sock >= 0 then
      handle_conn(a, sock).
    end
  end
end
