# Middleware: each entry is Func(handler) -> Func(handler), i.e. an
# onion around the dispatcher. Handlers are Func(req) -> resp where
# resp is Map with "status" (Int), "body" (Text), "headers" (Map).
use Conversion.

# chain(handler, [mw1, mw2]) applies mw1 outermost, then mw2.
function chain(handler as Func, mws as List[Func]) as Func
  let h as Func be handler.
  let i as Int be len(mws) - 1.
  while i >= 0 do
    let mw as Func be mws[i].
    set h to Conversion.expect_func(mw(h)).
    set i to i - 1.
  end
  return h.
end

# Logs one line per request after the inner handler runs.
function with_logging(next as Func) as Func
  return function(req as Map[Any, Any]) as Map[Any, Any]
    let resp as Map[Any, Any] be Conversion.expect_map(next(req)).
      print("log " + to_text(req["method"]) + " " + to_text(req["path"]) + " -> " + to_text(resp["status"])).
        return resp.
        end.
end

# Adds a response header on the way out.
function with_powered_by(next as Func) as Func
  return function(req as Map[Any, Any]) as Map[Any, Any]
    let resp as Map[Any, Any] be Conversion.expect_map(next(req)).
      let headers as Map[Any, Any] be Conversion.expect_map(resp["headers"]).
        set headers["x-powered-by"] to "POORIA".
          return resp.
          end.
end
