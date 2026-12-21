# Descriptive statistics: mean, variance and standard deviation.
use Math.
use Collections.

function mean(xs as List[Int]) as Num
  let total as Int be Collections.sum(xs).
  let t as Num be total.
  let n as Num be len(xs).
  return t / n.
end

function variance(xs as List[Int]) as Num
  let m be mean(xs).
  let acc be 0.0.
  for x in xs do
    let xv as Num be x.
    let d be xv - m.
    set acc to acc + d * d.
  end
  let count as Num be len(xs).
  return acc / count.
end

let data as List[Int] be [4, 8, 6, 5, 3, 9, 2, 7, 5, 6].
print("n      = " + to_text(len(data))).
print("mean   = " + to_text(mean(data))).
print("var    = " + to_text(variance(data))).
print("stddev = " + to_text(Math.sqrt(variance(data)))).
