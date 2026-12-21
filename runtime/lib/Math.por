# Math module: powers, trigonometry, rounding and comparisons.
# Functions declared `native` are provided by the POORIA runtime;
# everything below is ordinary POORIA code.

native sqrt(x as Num) as Num.
native sin(x as Num) as Num.
native cos(x as Num) as Num.
native tan(x as Num) as Num.
native exp(x as Num) as Num.
native log(x as Num) as Num.
native pow(x as Num, y as Num) as Num.
native atan2(y as Num, x as Num) as Num.
native abs_num(x as Num) as Num.
native iabs(x as Int) as Int.
native floor(x as Num) as Int.
native ceil(x as Num) as Int.
native round(x as Num) as Int.
native trunc(x as Num) as Int.
native min_num(a as Num, b as Num) as Num.
native max_num(a as Num, b as Num) as Num.

fix PI be 3.141592653589793.
fix E be 2.718281828459045.

function abs(x as Num) as Num
  if x < 0.0 then
    return 0.0 - x.
  end
  return x.
end

function min(a as Num, b as Num) as Num
  if a < b then
    return a.
  end
  return b.
end

function max(a as Num, b as Num) as Num
  if a > b then
    return a.
  end
  return b.
end

function clamp(x as Num, lo as Num, hi as Num) as Num
  return min(max(x, lo), hi).
end

function sign(x as Num) as Int
  if x > 0.0 then
    return 1.
  end
  if x < 0.0 then
    return -1.
  end
  return 0.
end
