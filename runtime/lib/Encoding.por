# Encoding module: text<->bytes codecs. Hex also remains available as
# Binary.to_hex/from_hex (spec 12.10); this module is the home for
# additional codecs. Base64 is RFC 4648 with strict, canonical
# decoding: bad alphabet, bad padding, bad length or non-canonical
# trailing bits all raise a catchable fault - never silent truncation.
use Binary.

native b64_encode(data as List[Any]) as Text.

native b64_decode(text as Text) as List[Any].

# --- base64 ------------------------------------------------------------

function base64_encode(data as List[Any]) as Text
  return b64_encode(data).
end

function base64_decode(text as Text) as List[Any]
  return b64_decode(text).
end

# --- hex ---------------------------------------------------------------

function hex_encode(data as List[Any]) as Text
  return Binary.to_hex(data).
end

function hex_decode(text as Text) as List[Any]
  return Binary.from_hex(text).
end
