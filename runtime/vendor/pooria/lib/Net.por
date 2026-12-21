# Net module: blocking TCP sockets (spec 12.9).
#
# Sockets are Int handles. Every operation is blocking with an explicit
# timeout in milliseconds (timeout_ms <= 0 waits indefinitely); errors
# raise catchable faults with kind "net". Handles are validated by the
# OS on every call - using a closed handle faults instead of touching
# an unrelated descriptor. These are synchronous primitives: a program
# cannot both serve and talk on the same thread (see ASYNC_RUNTIME for
# the staged foundation).
native tcp_listen(host as Text, port as Int, backlog as Int) as Int.

native tcp_connect(host as Text, port as Int, timeout_ms as Int) as Int.

native tcp_accept(server as Int, timeout_ms as Int) as Int.

native tcp_send(sock as Int, data as Text) as Int.

native tcp_recv(sock as Int, max_bytes as Int, timeout_ms as Int) as Text.

native tcp_close(sock as Int) as Bool.

native tcp_set_timeout(sock as Int, timeout_ms as Int) as Bool.

native tcp_local_port(sock as Int) as Int.
