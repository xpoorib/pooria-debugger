# Binary module: byte buffers, random-access binary files, fixed-width
# integer/float encoding with explicit byte order, checksums and hex.
#
# Bytes are List[Int] with every element in 0..255 (validated on every
# boundary). File handles are Int values validated on every call: a
# closed or unknown handle raises a catchable fault, never a crash.
# Per-call bounds: reads <= 4 MiB, writes <= 64 MiB.

# --- file handles ------------------------------------------------------
# mode: "read" | "write" (create/truncate) | "append" | "update".
# open raises "io" on failure; it never returns an invalid handle.

native bin_open(path as Text, mode as Text) as Int.

native bin_close(h as Int) as Void.

native bin_size(h as Int) as Int.

native bin_tell(h as Int) as Int.

# whence: "start" | "current" | "end".
native bin_seek(h as Int, offset as Int, whence as Text) as Void.

# Up to `count` bytes from the current position; empty list at EOF.
native bin_read(h as Int, count as Int) as List[Any].

# Read at an absolute offset without moving the current position.
native bin_read_at(h as Int, offset as Int, count as Int) as List[Any].

# Writes the whole list at the current position; returns bytes written.
native bin_write(h as Int, data as List[Any]) as Int.

# Writes at an absolute offset without moving the current position.
native bin_write_at(h as Int, offset as Int, data as List[Any]) as Int.

native bin_truncate(h as Int, size as Int) as Void.

# flush: stdio buffer -> OS. sync: buffer -> OS -> disk (durable).
native bin_flush(h as Int) as Void.

native bin_sync(h as Int) as Void.

# --- encoding ----------------------------------------------------------
# width in bytes (ints: 1|2|4|8, floats: 4|8); little=True for
# little-endian. Range violations raise a catchable fault; decoding
# never reads past the list and never silently truncates.

native bin_encode_int(value as Int, width as Int, signed as Bool, little as Bool) as List[Any].

native bin_decode_int(data as List[Any], offset as Int, width as Int, signed as Bool, little as Bool) as Int.

native bin_encode_float(value as Num, width as Int, little as Bool) as List[Any].

native bin_decode_float(data as List[Any], offset as Int, width as Int, little as Bool) as Num.

# CRC-32 (IEEE 802.3): crc32 of "123456789" is 3421780262 (0xCBF43926).
native bin_crc32(data as List[Any]) as Int.

# --- text and hex ------------------------------------------------------
# str_bytes: UTF-8 bytes of the text. bytes_str: strict UTF-8 decode
# (faults on invalid sequences). to_hex/from_hex: lowercase, strict.

native bin_str_bytes(text as Text) as List[Any].

native bin_bytes_str(data as List[Any]) as Text.

native bin_to_hex(data as List[Any]) as Text.

native bin_from_hex(hex as Text) as List[Any].

# --- managed buffers ---------------------------------------------------
# List[Int] buffers with a 16 MiB element cap; every operation
# validates all elements are bytes 0..255 (spec 12.10 "Buffers").

native bin_zeros(count as Int) as List[Any].

native bin_slice(data as List[Any], at as Int, count as Int) as List[Any].

native bin_concat(a as List[Any], b as List[Any]) as List[Any].

# Mutates and returns the same buffer.
native bin_append(data as List[Any], byte as Int) as List[Any].

native bin_copy(data as List[Any]) as List[Any].

native bin_equal(a as List[Any], b as List[Any]) as Bool.

# Lexicographic: -1, 0 or 1 (shorter buffer is less on a common prefix).
native bin_compare(a as List[Any], b as List[Any]) as Int.

# --- wrappers ----------------------------------------------------------

function open(path as Text, mode as Text) as Int
  return bin_open(path, mode).
end

function close(h as Int) as Void
  bin_close(h).
end

function size(h as Int) as Int
  return bin_size(h).
end

function tell(h as Int) as Int
  return bin_tell(h).
end

function seek(h as Int, offset as Int, whence as Text) as Void
  bin_seek(h, offset, whence).
end

function read(h as Int, count as Int) as List[Any]
  return bin_read(h, count).
end

function read_at(h as Int, offset as Int, count as Int) as List[Any]
  return bin_read_at(h, offset, count).
end

function write(h as Int, data as List[Any]) as Int
  return bin_write(h, data).
end

function write_at(h as Int, offset as Int, data as List[Any]) as Int
  return bin_write_at(h, offset, data).
end

function truncate(h as Int, size as Int) as Void
  bin_truncate(h, size).
end

function flush(h as Int) as Void
  bin_flush(h).
end

function sync(h as Int) as Void
  bin_sync(h).
end

function encode_int(value as Int, width as Int, signed as Bool, little as Bool) as List[Any]
  return bin_encode_int(value, width, signed, little).
end

function decode_int(data as List[Any], offset as Int, width as Int, signed as Bool, little as Bool) as Int
  return bin_decode_int(data, offset, width, signed, little).
end

function encode_float(value as Num, width as Int, little as Bool) as List[Any]
  return bin_encode_float(value, width, little).
end

function decode_float(data as List[Any], offset as Int, width as Int, little as Bool) as Num
  return bin_decode_float(data, offset, width, little).
end

function crc32(data as List[Any]) as Int
  return bin_crc32(data).
end

function str_bytes(text as Text) as List[Any]
  return bin_str_bytes(text).
end

function bytes_str(data as List[Any]) as Text
  return bin_bytes_str(data).
end

function to_hex(data as List[Any]) as Text
  return bin_to_hex(data).
end

function from_hex(hex as Text) as List[Any]
  return bin_from_hex(hex).
end

function zeros(count as Int) as List[Any]
  return bin_zeros(count).
end

function slice(data as List[Any], at as Int, count as Int) as List[Any]
  return bin_slice(data, at, count).
end

function concat(a as List[Any], b as List[Any]) as List[Any]
  return bin_concat(a, b).
end

function append(data as List[Any], byte as Int) as List[Any]
  return bin_append(data, byte).
end

function copy(data as List[Any]) as List[Any]
  return bin_copy(data).
end

function equal(a as List[Any], b as List[Any]) as Bool
  return bin_equal(a, b).
end

function compare(a as List[Any], b as List[Any]) as Int
  return bin_compare(a, b).
end
