# HTTP module: HTTP client (spec 12.9).
#
# http(s) URLs are fetched with the system curl binary (no shell - the
# URL and headers are passed as an argv vector); file:// URLs and plain
# paths are read directly. Only http://, https:// and file:// are
# accepted - any other scheme faults instead of being read as a path.
# Redirects are followed. timeout_ms is rounded up to whole seconds for
# http(s) (curl granularity) and 0 means the library default (30s).
native http_request(method as Text, url as Text, headers as Map[Any, Any], body as Text, timeout_ms as Int) as Map[Any, Any].

function get(url as Text) as Map[Any, Any]
  return http_request("GET", url, {}, "", 30000).
end

function post(url as Text, body as Text) as Map[Any, Any]
  return http_request("POST", url, {}, body, 30000).
end

function put(url as Text, body as Text) as Map[Any, Any]
  return http_request("PUT", url, {}, body, 30000).
end

function delete(url as Text) as Map[Any, Any]
  return http_request("DELETE", url, {}, "", 30000).
end
