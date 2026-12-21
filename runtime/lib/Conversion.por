# Conversion module: explicit, checked conversions from dynamic values.
# POORIA's static types never flow Any into a concrete type implicitly
# (spec 5.3); these functions perform the conversion at runtime and
# raise a catchable fault on a type mismatch (spec 12.7).
native expect_int(v as Any) as Int.

native expect_num(v as Any) as Num.

native expect_text(v as Any) as Text.

native expect_bool(v as Any) as Bool.

native expect_list(v as Any) as List[Any].

native expect_map(v as Any) as Map[Any, Any].

native expect_func(v as Any) as Func.
