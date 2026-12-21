# Configuration loading: defaults <- optional key=value file <- environment.
# Environment variables win over the file; the file wins over defaults.
use Files.
use Strings.
use Conversion.

type Config { host as Text, port as Int, max_requests as Int }

function load() as Config
  let host as Text be "127.0.0.1".
  let port as Int be 8080.
  let max_requests as Int be 0.
  # optional overlay file: one "key=value" per line, "#" comments
  let path as Text be Files.env_or("POR_APP_CONFIG", "").
  if path != "" then
    if Files.exists(path) then
      let lines as List[Any] be Files.read_lines(path).
      let i as Int be 0.
      while i < len(lines) do
        let line as Text be Strings.trim(Conversion.expect_text(lines[i])).
        let eq as Int be Strings.find(line, "=").
        if eq > 0 then
          let key as Text be Strings.lower(Strings.slice(line, 0, eq)).
          let value as Text be Strings.slice(line, eq + 1, Strings.length(line)).
          if key == "host" then
            set host to value.
          end
          if key == "port" then
            attempt
              set port to to_int(value).
            rescue e as Error
              print("config: ignoring bad port: " + value).
            end
          end
          if key == "max_requests" then
            attempt
              set max_requests to to_int(value).
            rescue e as Error
              print("config: ignoring bad max_requests: " + value).
            end
          end
        end
        set i to i + 1.
      end
    end
  end
  # environment overrides the file
  set host to Files.env_or("POR_APP_HOST", host).
  let port_env as Text be Files.env_or("POR_APP_PORT", "").
  if port_env != "" then
    attempt
      set port to to_int(port_env).
    rescue e as Error
      print("config: ignoring bad POR_APP_PORT: " + port_env).
    end
  end
  let max_env as Text be Files.env_or("POR_APP_MAX", "").
  if max_env != "" then
    attempt
      set max_requests to to_int(max_env).
    rescue e as Error
      print("config: ignoring bad POR_APP_MAX: " + max_env).
    end
  end
  return Config { host: host, port: port, max_requests: max_requests }.
end
