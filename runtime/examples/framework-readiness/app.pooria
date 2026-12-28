# POORIA framework readiness demo: a sequential HTTP server built from
# the language itself - configuration, routing, middleware, JSON
# handlers, sockets. One request at a time (see README for the honest
# limitations).
use "config".
use "router".
use "middleware".
use "handlers".
use Net.
use Strings.
use Collections.
use Conversion.
use JSON.

function reason(status as Int) as Text
  if status == 200 then
    return "OK".
  end
  if status == 201 then
    return "Created".
  end
  if status == 400 then
    return "Bad Request".
  end
  if status == 404 then
    return "Not Found".
  end
  if status == 405 then
    return "Method Not Allowed".
  end
  return "Internal Server Error".
end

# Read one HTTP request head (+ body via Content-Length).
# Returns a request Map or nil when the peer closes or exceeds limits.
function read_request(sock as Int) as Any
  let head as Text be "".
  let split_at as Int be -1.
  while split_at < 0 do
    let chunk as Text be Net.tcp_recv(sock, 4096, 5000).
    if chunk == "" then
      return nil.
    end
    set head to head + chunk.
    set split_at to Strings.find(head, "\r\n\r\n").
    if Strings.length(head) > 65536 then
      return nil.
    end
  end
  let header_block as Text be Strings.slice(head, 0, split_at).
  let rest as Text be Strings.slice(head, split_at + 4, Strings.length(head)).
  let lines as List[Any] be Strings.split(header_block, "\r\n").
  let parts as List[Any] be Strings.split(to_text(lines[0]), " ").
  if len(parts) < 2 then
    return nil.
  end
  let method as Text be to_text(parts[0]).
  let target as Text be to_text(parts[1]).
  let content_length as Int be 0.
  let i as Int be 1.
  while i < len(lines) do
    let line as Text be to_text(lines[i]).
    let c as Int be Strings.find(line, ":").
    if c > 0 then
      let name as Text be Strings.lower(Strings.trim(Strings.slice(line, 0, c))).
      let value as Text be Strings.trim(Strings.slice(line, c + 1, Strings.length(line))).
      if name == "content-length" then
        attempt
          set content_length to to_int(value).
        rescue e as Error
          set content_length to 0.
        end
      end
    end
    set i to i + 1.
  end
  let body as Text be rest.
  while Strings.length(body) < content_length do
    let chunk as Text be Net.tcp_recv(sock, 4096, 5000).
    if chunk == "" then
      return nil.
    end
    set body to body + chunk.
  end
  if Strings.length(body) > content_length then
    set body to Strings.slice(body, 0, content_length).
  end
  return { "method": method, "path": target, "body": body }.
end

function respond(sock as Int, resp as Map[Any, Any]) as Void
  let status as Int be Conversion.expect_int(resp["status"]).
  let body as Text be Conversion.expect_text(resp["body"]).
  let headers as Map[Any, Any] be Conversion.expect_map(resp["headers"]).
  let out as Text be "HTTP/1.1 " + to_text(status) + " " + reason(status) + "\r\nContent-Length: " + to_text(Strings.length(body)) + "\r\nConnection: close\r\n".
  let keys as List[Any] be Collections.keys(headers).
  let i as Int be 0.
  while i < len(keys) do
    let k as Text be to_text(keys[i]).
    set out to out + k + ": " + to_text(headers[k]) + "\r\n".
    set i to i + 1.
  end
  set out to out + "\r\n" + body.
  Net.tcp_send(sock, out).
end

function serve(cfg as Config, r as Router) as Void
  let srv as Int be Net.tcp_listen(cfg.host, cfg.port, 16).
  print("LISTEN " + to_text(Net.tcp_local_port(srv))).
  let dispatcher be function(req as Map[Any, Any]) as Map[Any, Any]
    let target as Text be Conversion.expect_text(req["path"]).
      let params as Map[Text, Text] be {}.
        let idx as Int be router.match(r, Conversion.expect_text(req["method"]), target, params).
          if idx < 0 then
            # path exists with another method -> 405, otherwise 404
            let probe as Map[Text, Text] be {}.
            let qpos as Int be Strings.find(target, "?").
            let path as Text be target.
            if qpos >= 0 then
              set path to Strings.slice(target, 0, qpos).
            end
            let j as Int be 0.
            while j < len(r.routes) do
              if router.match_path(r.routes[j].path, path, probe) then
                return handlers.method_not_allowed(req).
              end
              set j to j + 1.
            end
            return { "status": 404, "body": JSON.stringify({ "error": "not found" }), "headers": { "content-type": "application/json" } }.
          end
              set req["params"] to params.
                let h as Func be r.routes[idx].handler.
                  return Conversion.expect_map(h(req)).
                  end.
  let mws as List[Func] be [middleware.with_logging, middleware.with_powered_by].
  let h as Func be middleware.chain(dispatcher, mws).
  let served as Int be 0.
  let idle as Int be 0.
  while cfg.max_requests == 0 or served < cfg.max_requests do
    let sock as Int be -1.
    attempt
      set sock to Net.tcp_accept(srv, 2500).
      set idle to 0.
    rescue e as Error
      set idle to idle + 1.
      if idle >= 40 then
        print("idle shutdown").
        break.
      end
    end
    if sock > 0 then
      attempt
        let req as Any be read_request(sock).
        if req == nil then
          Net.tcp_close(sock).
        else
          let reqm as Map[Any, Any] be Conversion.expect_map(req).
          let resp as Map[Any, Any] be Conversion.expect_map(h(reqm)).
          respond(sock, resp).
          Net.tcp_close(sock).
          set served to served + 1.
        end
      rescue e as Error
        print("request error: " + e.message).
        Net.tcp_close(sock).
      end
    end
  end
  Net.tcp_close(srv).
  print("served " + to_text(served)).
end

# ---- wiring ------------------------------------------------------------
let cfg as Config be config.load().
let r as Router be router.new_router().
router.add(r, "GET", "/health", handlers.health).
router.add(r, "GET", "/items", handlers.list_items).
router.add(r, "GET", "/items/:id", handlers.get_item).
router.add(r, "POST", "/items", handlers.create_item).
serve(cfg, r).
print("done").
