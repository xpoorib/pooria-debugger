# Strings module: inspection, slicing and transformation.
# All functions work on UTF-8 text; indices are code point indices.

native str_length(t as Text) as Int.
native str_slice(t as Text, start as Int, stop as Int) as Text.
native str_find(haystack as Text, needle as Text) as Int.
native str_replace(t as Text, old as Text, new as Text) as Text.
native str_split(t as Text, sep as Text) as List[Any].
native str_upper(t as Text) as Text.
native str_lower(t as Text) as Text.
native str_trim(t as Text) as Text.
native str_starts_with(t as Text, prefix as Text) as Bool.
native str_ends_with(t as Text, suffix as Text) as Bool.
native str_join(parts as List[Any], sep as Text) as Text.
native str_repeat(t as Text, n as Int) as Text.
native chr(code as Int) as Text.
native ord(t as Text) as Int.

function length(t as Text) as Int
  return str_length(t).
end

function slice(t as Text, start as Int, stop as Int) as Text
  return str_slice(t, start, stop).
end

function find(haystack as Text, needle as Text) as Int
  return str_find(haystack, needle).
end

function contains(t as Text, sub as Text) as Bool
  return str_find(t, sub) >= 0.
end

function replace(t as Text, old as Text, new as Text) as Text
  return str_replace(t, old, new).
end

function split(t as Text, sep as Text) as List[Any]
  return str_split(t, sep).
end

function upper(t as Text) as Text
  return str_upper(t).
end

function lower(t as Text) as Text
  return str_lower(t).
end

function trim(t as Text) as Text
  return str_trim(t).
end

function starts_with(t as Text, prefix as Text) as Bool
  return str_starts_with(t, prefix).
end

function ends_with(t as Text, suffix as Text) as Bool
  return str_ends_with(t, suffix).
end

function join(parts as List[Any], sep as Text) as Text
  return str_join(parts, sep).
end

function repeat(t as Text, n as Int) as Text
  return str_repeat(t, n).
end

function reverse(t as Text) as Text
  let out be "".
  let i as Int be str_length(t) - 1.
  while i >= 0 do
    set out to out + str_slice(t, i, i + 1).
    set i to i - 1.
  end
  return out.
end

function capitalize(t as Text) as Text
  if str_length(t) == 0 then
    return t.
  end
  return str_upper(str_slice(t, 0, 1)) + str_slice(t, 1, str_length(t)).
end

function count(t as Text, sub as Text) as Int
  # An empty needle would never advance `pos` (and find returns 0 for it),
  # so it is defined to match nothing: count is 0.
  if str_length(sub) == 0 then
    return 0.
  end
  let n be 0.
  let pos be 0.
  while true do
    let hit be str_find(str_slice(t, pos, str_length(t)), sub).
    if hit < 0 then
      return n.
    end
    set n to n + 1.
    set pos to pos + hit + str_length(sub).
  end
  return n.
end
