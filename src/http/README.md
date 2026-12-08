# HTTP Library — Roadmap & Handoff Notes

This section is intended as a handoff for anyone (human or AI) picking up
the project. It describes what is done, what is left, and how the code
is organized, so you don't have to reconstruct context from scratch.

## Scope

A self-contained, minimalistic HTTP/1.1 client and server built on
Boost.Asio. No third-party HTTP libraries are used for parsing, framing,
or connection management — only Boost headers and Asio primitives.

## Architecture

- `src/http/{common, headers, request, response}` — protocol primitives
  (enums, header storage, message parsing and serialization).
- `src/http/details/session.hpp` — shared CRTP state machine used by both
  roles (read headers → parse → read body → dispatch → write → loop).
- `src/http/details/{client_session, server_session}` — role-specific
  wiring on top of the CRTP base.
- `src/http/details/server_state` — shared lifetime owner of the acceptor,
  routes, sessions, drain condition variable. `server` holds a
  `shared_ptr<server_state>` and delegates everything to it. Pending async
  handlers capture `weak_ptr<server_state>`, so they never touch a
  destroyed `server`.
- `src/http/details/thread_pool` — fixed-size sharded `io_context` pool,
  one worker thread per shard. Auto-detected size clamped to `[4, 32]`.
  Exposed through `utils::singleton` as `thread_pool::get_instance()`;
  local instances are allowed for tests. `thread_id_for(ctx)` is used
  as a deadlock guard.
- `src/http/details/backoff.hpp` — pluggable async retry driver used by
  the accept loop for `EMFILE`-class errors.

## Done

- ✅ HTTP/1.1 message parsing/serialization with strict
  case-insensitive header storage (`headers_t`).
- ✅ `Content-Length` semantics: mandatory for 200/201/… and for empty
  POST/PUT/PATCH; omitted for 204/304. Duplicate `Content-Length` and
  duplicate `Host` are rejected (RFC 7230 §3.3.2, §5.4).
- ✅ `Host` is mandatory in `request::serialize()`.
- ✅ Keep-alive default per protocol version (RFC 7230 §6.3) both sides.
- ✅ Protocol-error responses: 400 Bad Request / 413 Payload Too Large /
  431 Request Header Fields Too Large — generic reason phrase only, no
  parser internals leaked to the wire.
- ✅ Timeouts, graceful shutdown, idempotent `shutdown()` hook.
- ✅ `server::stop()` / `client::close()`.
- ✅ `server` uses a shared-state pattern:
    - accept loop, session callbacks — `weak_ptr<server_state>`;
    - `~server()` drains synchronously if `ctx.stopped()`, otherwise
      `asio::post` + `cv.wait_for(5s)`.
- ✅ Accept loop:
    - fatal errors → `initiate_shutdown()`;
    - `EMFILE` → exponential backoff with bounded retries;
    - transient errors → immediate retry.
- ✅ `thread_pool` with `detect_shard_count()`, `next_shard()`,
  `thread_id_for()`, `shutdown()`.
- ✅ Tests: backoff, headers, serialize, client/server, integration,
  shutdown, thread_pool.

## Known limitations / TODO

Ordered roughly by impact on the next user (DFS).

### P1 (must be done before DFS)

1. **`client` is not state-pattern yet.** It still holds a raw
   `client_session_ptr` and its callbacks may outlive the client in
   some edge cases. Mirror `server`'s approach: shared `client_state`,
   `weak_ptr` in callbacks, synchronous drain path in `~client()`.
2. **Convenience constructors missing.**
   - `server(port, cfg)` and `client(host, port, ...)` should grab a
     shard from `thread_pool::get_instance().next_shard()`.
   - Existing `server(ctx, port)` / `client(ctx, host, port)` remain
     as secondary overloads for tests and for advanced users who own
     the context.
   - Once available, `~server`/`~client` should use
     `thread_pool::thread_id_for(ctx)` to detect "called from the
     io_context thread" and skip the drain wait in that case
     (fire-and-forget + let the state be destroyed via `weak_ptr`).
3. **Pipelining in `request::parse`.** The current parser consumes the
   entire remaining buffer as body. Under keep-alive, this glues two
   pipelined requests into one. Fix: read exactly `Content-Length`
   bytes for the body and leave trailing data in the buffer for the
   next request.
4. **`client::close()` does not cancel the pending async resolve.**
   If `close()` is called while `on_connected()` is still in flight,
   the resolve handler may still run `asio::async_connect` on a
   closed socket, reopening it. Fix: cancel the resolve and clear
   `m_on_conn_callback` in `close()`.

### P2 (cosmetic / correctness under unusual inputs)

- `Connection: keep-alive, close` (comma-separated tokens): current
  consumer compares the whole value with `"close"`. Must tokenize and
  honor any `close` token. Same on both sides.
- HEAD response with `Content-Length`: RFC 9110 §8.6 permits it only
  when it equals the length the GET response would have had.
  Currently the generated `Content-Length: 0` is misleading if GET
  would return a body.
- `thread_pool` ctor: `std::clamp(size, 1ull, max_thread_pool_size)`
  works on Windows but is not portable to Linux (`size_t` is
  `unsigned long` there, `1ull` is `unsigned long long`). Use
  `std::size_t{1}` instead.
- Documentation drift: when a comment and code disagree, code wins;
  but do fix the comment in the same change.

## Testing

- Every change must keep `http-unit-test` green before commit.
- New behavior requires a new test in `tests/http-unit-test/`.
- Tests are async-oriented; prefer promises/futures + bounded polling
  (`for (...) sleep(5ms)`) over fixed `sleep()` when waiting for a
  cross-thread transition.
- `server_fixture` owns its own `io_context` and `server`. `stop()`
  calls `m_server.reset()` first, then `m_ctx.stop()`, then joins.
  Do **not** access `srv.get()` after `srv.stop()` — `m_server` is
  already null.

## Coding conventions

- Formatting: WebKit-based, see `.clang-format`.
- All public and protected methods documented with Doxygen
  (`@brief`, `@details`, `@param`, `@return`, `@throws`, `@note`,
  `@warning`).
- No exceptions across `io_context::run()` except user handler
  exceptions (those are intentionally allowed to propagate).
- Lifetime: prefer `shared_ptr<state>` + `weak_ptr` in callbacks over
  `[this]` capture; prefer CRTP over virtual dispatch in hot paths.

## Suggested next milestone

**"DFS-ready HTTP."** Concretely:

1. State-pattern in `client` (P1-1).
2. Convenience ctors backed by `thread_pool::get_instance()` (P1-2).
3. Pipelining-safe parser (P1-3).
4. Cancel resolve in `client::close()` (P1-4).
5. Add a smoke test: `http::server` and `http::client` constructed via
   `server(port)` / `client(host, port)` on top of the default pool,
   doing 100 sequential requests with keep-alive, then shutting down
   and draining cleanly.

After that, the layer is ready to be plugged into
`distributed_file_system` — which currently has its own P0 bugs
(deadlock in `lock()`, dangling pointer in `get_metadata()`,
`register_data_node()` collapsing nodes because `node_name` is empty).
Those will be addressed in the DFS milestone, not here.

## TODO Features:
- ~~server: don't shutdown connection after performing request if client passed "Keep-Alive" and "Timeout" headers;~~
- client: queue with requests;
- ~~client: using timeouts in connection class;~~ DONE
- ~~simplify code: http_session and client_session must be one class;~~ DONE
- and much more good things...

## P1 major priority
- ~~http::server::do_accept - busy-loop in case of fatal error:~~ DONE
  - ~~If the m_acceptor is closed/broken (for example, the port is busy after a restart, or resources are running out), async_accept will return an error instantly, and do_accept will be called indefinitely -> 100% CPU.~~
- Need implement graceful shutdown:
  - Neither `http::server` nor `http::client` have `stop()`/`close()`. The only way to stop it is Ctrl+C. It's bad for the daemon (you can't save the state, wait for the connections to complete).
  - Fix: add `void http::server::stop()` -> `m_acceptor.close()` and `void http::client::close()` -> `m_session->shutdown()`.
- `request::parse` ignores pipelining:
  - If there is another request in the buffer after one (HTTP/1.1 pipelining), both will be glued into one body. Right now, the server is always `Connection: close`, so it doesn't fire, but when you add keep-alive, it breaks.
  - Fix: parse by `Content-Length`. Read exactly `min(header_size + content_length, buffer.size())`.
- ~~request::serialize - does not validate the absence of a Host:~~ DONE
  - ~~In HTTP/1.1 Host is required for all requests. If the user forgot, serialize will send it silently without a Host. http::client::async_request adds it, but request::serialize is a public API that can be bypassed.~~
  - ~~Fixed: throw error if there is no Host.~~
- Stop pending connect work when close() runs.
  - `close()` clears only the request callback and calls `shutdown()`. It leaves the resolve started in `async_connect()` (lines 80–97) running, and it leaves `m_on_conn_callback` set. If the resolve completes after `close()`, its handler calls `asio::async_connec`t on `m_socket`. That call closes an open socket and connects it again, so the client can open a connection after it was closed. The success callback then runs as though the client were open.
  - After this happens, later `close()` calls cannot close the reopened socket because `shutdown()` returns at its guard. `is_closed()` reports false, and `async_request()` accepts requests because it checks only `is_open()`.
  - A closed client must not open its socket or report a connection after `close()` returns. Choose the mechanism that enforces this. For example, cancel the pending resolve in `close()`, clear `m_on_conn_callback`, and stop the resolve handler before it calls `asio::async_connect` when the session is closed.

## P2 minor priority
- ~~response::text / response::json - take std::string_view, but copy it to std::string:~~ DONE
  - ~~OK, but if text is a temporary string passed as std::string_view it's UB. std::string_view does not own it. The API is dangerous.~~
  - ~~Fix: accept std::string by value (with move).~~
- ~~headers_t::content_length - does not support duplicate headers:~~ DONE
  - ~~If two Content-Lengths (attacking vector) arrive, headers_t (std::unordered_map) will leave the last one. According to RFC 7230, this must be an error. Now it's being silently overwritten.~~
  - ~~Fix: when duplicating Content-Length/Host — throw core::http_error.~~
- ~~response::serialize — 200 with empty body does not setup Content-Length: 0~~ DONE
  - ~~If body.empty() and there is no Content-Length, nothing is written. For 204 No Content is correct (no body, no Content-Length). But for 200 OK with an empty body, it's wrong: the client must know that there is no body.~~
  - ~~According to RFC 7230 §3.3.2 in the absence of Content-Length and Transfer-Encoding, the client reads the body before EOF. This means that the client will wait for close, but the server will not close in keep—alive.~~
- RFC 9110 §8.6 permits a Content-Length on a HEAD response only when it equals the length the GET response would have had.
  - When GET returns a body, the generated 0 misstates the representation length.
- Preserve `close` in repeated `Connection` fields.
  - For `Connection: keep-alive` followed by `Connection: close`, insertion now discards `close`. The server then keeps the connection open instead of closing it after the response. The previous parser retained `close`.
  - Combine `Connection` options and make its consumers detect the `close` token. Joining values alone is insufficient because the current consumer compares the whole value with `"close"`. Preserve closure whenever any option requests it.
