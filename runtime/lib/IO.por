# IO module: console input and program termination.

native read_line() as Text.
native exit(code as Int) as Void.

function line() as Text
  return read_line().
end

function die(msg as Text) as Void
  print("error: " + msg).
  exit(1).
end
