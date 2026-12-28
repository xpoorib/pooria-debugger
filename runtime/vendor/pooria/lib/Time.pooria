# Time module: wall clock, monotonic clock and sleeping.

native now_ms() as Int.
native clock_s() as Num.
native sleep_ms(ms as Int) as Void.
native date_map() as Map[Any, Any].

function now() as Int
  return now_ms().
end

function clock() as Num
  return clock_s().
end

function sleep(ms as Int) as Void
  sleep_ms(ms).
end

# A map of the local date and time:
# year, month (1-12), day, hour, minute, second, weekday (0 = Sunday).
function date() as Map[Any, Any]
  return date_map().
end

# Seconds elapsed since a reading of Time.clock().
function elapsed(start as Num) as Num
  return clock_s() - start.
end
