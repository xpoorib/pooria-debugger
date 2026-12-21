# debug_demo.por - a small program to try the debugger on.
#
#   cd runtime && make
#   ./pordbg -b 12 ../examples/debug_demo.por
#
# Breakpoints worth trying: 4 (inside fib), 9 (inside make_counter's closure),
# 12 (the loop body), 15 (the final print).

function fib(n as Int) as Int
  if n < 2 then
    return n.
  end
  return fib(n - 1) + fib(n - 2).
end

type Point { x as Int, y as Int }

function make_counter(start as Int) as Func
  let n be start.
  return function() as Int
    set n to n + 1.
    return n.
  end.
end

let total be 0.
for i from 1 to 8 do
  set total to total + fib(i).
end

let counter be make_counter(10).
let a be counter().
let b be counter().

let p be Point {x: total, y: to_int(to_text(a)) + to_int(to_text(b))}.
let xs be [1, 2, 3, 4].

print("fib sum 1..8 = " + to_text(total)).
print("counter: " + to_text(a) + ", " + to_text(b)).
print("point: " + to_text(p.x) + "," + to_text(p.y)).
print(xs).
