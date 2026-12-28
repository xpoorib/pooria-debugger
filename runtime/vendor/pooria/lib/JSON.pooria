# JSON module: parse and serialize JSON values (spec 12.8).
#
# parse(text)          Text -> Any; faults with kind "json" on invalid
#                      input (depth-limited, UTF-8 + surrogate aware).
# stringify(value)     Any -> Text; faults with kind "json" when the
#                      value is not representable (functions, errors,
#                      modules) or nested deeper than 64 levels.
# stringify_pretty     same, 2-space indented.
# valid(text)          Text -> Bool; never faults on Text input.
#
# Numbers: integral JSON numbers within +/-9e15 become Int, everything
# else Num. Objects become Map values; read them dynamically
# (d["key"] yields Any) or narrow with Conversion.expect_map /
# expect_list / expect_int and friends.
native json_parse(text as Text) as Any.

native json_stringify(value as Any) as Text.

native json_stringify_pretty(value as Any) as Text.

native json_valid(text as Text) as Bool.

function parse(text as Text) as Any
  return json_parse(text).
end

function stringify(value as Any) as Text
  return json_stringify(value).
end

function stringify_pretty(value as Any) as Text
  return json_stringify_pretty(value).
end

function valid(text as Text) as Bool
  return json_valid(text).
end
