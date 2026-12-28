use HTTP.
use Conversion.
use JSON.
use Files.

let base as Text be "http://127.0.0.1:" + Files.env_or("POR_API_PORT", "0").

function envelope(r as Map[Any, Any]) as Map[Any, Any]
  return Conversion.expect_map(JSON.parse(Conversion.expect_text(r["body"]))).
end

function data_obj(r as Map[Any, Any]) as Map[Any, Any]
  return Conversion.expect_map(envelope(r)["data"]).
end

let c1 be HTTP.post(base + "/api/items", "{\"name\":\"Keyboard\",\"price\":79}").
if Conversion.expect_int(c1["status"]) != 201 then
  print("DBG c1 status=" + to_text(Conversion.expect_int(c1["status"])) + " body=[" + Conversion.expect_text(c1["body"]) + "]").
end
print(to_text(Conversion.expect_int(c1["status"])) + " " + to_text(Conversion.expect_int(data_obj(c1)["id"]))).

let c2 be HTTP.post(base + "/api/items", "{\"name\":\"Mouse\",\"price\":25}").
print(to_text(Conversion.expect_int(c2["status"])) + " " + to_text(Conversion.expect_int(data_obj(c2)["id"]))).

let lst be HTTP.get(base + "/api/items").
print(to_text(Conversion.expect_int(lst["status"])) + " " + to_text(len(Conversion.expect_list(envelope(lst)["data"])))).

let g1 be HTTP.get(base + "/api/items/1").
print(to_text(Conversion.expect_int(g1["status"])) + " " + Conversion.expect_text(data_obj(g1)["name"])).

let u1 be HTTP.put(base + "/api/items/1", "{\"name\":\"Keyboard\",\"price\":69}").
print(to_text(Conversion.expect_int(u1["status"])) + " " + to_text(Conversion.expect_int(data_obj(u1)["price"]))).

let g2 be HTTP.get(base + "/api/items/1").
print(to_text(Conversion.expect_int(g2["status"])) + " " + to_text(Conversion.expect_int(data_obj(g2)["price"]))).

let d1 be HTTP.delete(base + "/api/items/1").
print(to_text(Conversion.expect_int(d1["status"]))).

let g3 be HTTP.get(base + "/api/items/1").
print(to_text(Conversion.expect_int(g3["status"]))).

let m1 be HTTP.post(base + "/api/items", "{}").
print(to_text(Conversion.expect_int(m1["status"]))).

let b1 be HTTP.post(base + "/api/items", "{oops").
print(to_text(Conversion.expect_int(b1["status"]))).

let n1 be HTTP.get(base + "/nope").
print(to_text(Conversion.expect_int(n1["status"]))).

let h1 be HTTP.get(base + "/api/health").
print(to_text(Conversion.expect_int(h1["status"])) + " " + Conversion.expect_text(data_obj(h1)["status"])).
