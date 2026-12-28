# Collections module: list/map helpers and generic algorithms.

native list_push(xs as List[Any], v as Any) as List[Any].
native list_pop(xs as List[Any]) as Any.
native list_insert(xs as List[Any], at as Int, v as Any) as List[Any].
native list_remove_at(xs as List[Any], at as Int) as Any.
native list_index_of(xs as List[Any], v as Any) as Int.
native map_keys(m as Map[Any, Any]) as List[Any].
native map_values(m as Map[Any, Any]) as List[Any].
native map_has(m as Map[Any, Any], k as Any) as Bool.
native map_remove(m as Map[Any, Any], k as Any) as Bool.
native cmp(a as Any, b as Any) as Int.
native eq(a as Any, b as Any) as Bool.

function push(xs as List[Any], v as Any) as List[Any]
  return list_push(xs, v).
end

function pop(xs as List[Any]) as Any
  return list_pop(xs).
end

function insert(xs as List[Any], at as Int, v as Any) as List[Any]
  return list_insert(xs, at, v).
end

function remove_at(xs as List[Any], at as Int) as Any
  return list_remove_at(xs, at).
end

function index_of(xs as List[Any], v as Any) as Int
  return list_index_of(xs, v).
end

function contains(xs as List[Any], v as Any) as Bool
  return list_index_of(xs, v) >= 0.
end

function keys(m as Map[Any, Any]) as List[Any]
  return map_keys(m).
end

function values(m as Map[Any, Any]) as List[Any]
  return map_values(m).
end

function has(m as Map[Any, Any], k as Any) as Bool
  return map_has(m, k).
end

function remove(m as Map[Any, Any], k as Any) as Bool
  return map_remove(m, k).
end

function reverse(xs as List[Any]) as List[Any]
  let out be [].
  let i as Int be len(xs) - 1.
  while i >= 0 do
    list_push(out, xs[i]).
    set i to i - 1.
  end
  return out.
end

function concat(a as List[Any], b as List[Any]) as List[Any]
  let out be [].
  for x in a do
    list_push(out, x).
  end
  for x in b do
    list_push(out, x).
  end
  return out.
end

# Sorts the list in place using Collections.cmp and returns it.
function sort(xs as List[Any]) as List[Any]
  let i as Int be 1.
  while i < len(xs) do
    let key be xs[i].
    let j as Int be i - 1.
    while j >= 0 and cmp(xs[j], key) > 0 do
      set xs[j + 1] to xs[j].
      set j to j - 1.
    end
    set xs[j + 1] to key.
    set i to i + 1.
  end
  return xs.
end

function sum(xs as List[Int]) as Int
  let total be 0.
  for x in xs do
    set total to total + x.
  end
  return total.
end

function map_list(xs as List[Any], f as Func) as List[Any]
  let out be [].
  for x in xs do
    list_push(out, f(x)).
  end
  return out.
end

function filter(xs as List[Any], f as Func) as List[Any]
  let out be [].
  for x in xs do
    if f(x) == true then
      list_push(out, x).
    end
  end
  return out.
end

function reduce(xs as List[Any], init as Any, f as Func) as Any
  let acc be init.
  for x in xs do
    set acc to f(acc, x).
  end
  return acc.
end

function any(xs as List[Any], f as Func) as Bool
  for x in xs do
    if f(x) == true then
      return true.
    end
  end
  return false.
end

function all(xs as List[Any], f as Func) as Bool
  for x in xs do
    if f(x) == false then
      return false.
    end
  end
  return true.
end
