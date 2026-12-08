#pragma once

#include <http/details/server_state.hpp>

namespace http
{

namespace asio = boost::asio;
using tcp = asio::ip::tcp;

/// @brief   Minimalistic HTTP/1.1 server built on boost::asio.
/// @details Accepts connections in a loop; one server_session per connection.
///          Routing is by exact (method, path) match — no prefix or pattern matching.
///          Not thread-safe: all methods should be called from the io_context thread.
class server final
{
public:
  /// @brief  Constructs the server and begins accepting connections.
  /// @param  ctx   The io_context that drives async operations.
  /// @param  port  The TCP port to listen on (all interfaces, 0.0.0.0).
  /// @throws boost::system::system_error if the port cannot be bound (e.g. busy).
  explicit server(asio::io_context &ctx, const std::uint16_t port, http_configuration cfg = {});

  ~server() noexcept;

  // To avoid copy client objects.
  server(const server &) = delete;
  server &operator=(const server &) = delete;

  /// @brief   Registers a handler for a specific HTTP method and path.
  /// @details Matching is exact: `"/foo"` does not match `"/foo/bar"` or `"/foo?x=1"`.
  ///          Registering the same (method, path) twice silently overwrites the previous handler.
  void route(method m, const std::string &path, request_handler handler);

  /// @brief   Sets a fallback handler for requests that match no route.
  /// @details Default (until overridden) responds 404 Not Found.
  void set_default_handler(request_handler handler);

  /// @brief   Gracefully stops the server.
  /// @details Stops accepting new connections (closes the acceptor) and
  ///          cancels all active sessions (closes their sockets). Idempotent.
  /// @note    The actual socket cleanup happens on the io_context thread:
  ///          this method schedules the work via `asio::post` and returns
  ///          immediately. The caller must continue running `io_context::run()`
  ///          after `stop()` returns, until `active_sessions() == 0` AND no
  ///          further handlers are pending; only then is it safe to destroy
  ///          the io_context and the server object.
  /// @note    The server object must outlive all its sessions. Destroying the
  ///          server while a session is still alive results in dangling
  ///          `this` in the session's shutdown callback.
  void stop();

  /// @brief Returns the number of currently active sessions.
  [[nodiscard]] std::size_t active_sessions() const;

  /// @brief Returns true if stop() has been called, either explicitly by the
  ///        user or internally (fatal accept error / exhausted accept retries).
  [[nodiscard]] bool is_stopped() const;

private:
  std::shared_ptr<details::server_state> m_state;
};

} // namespace http

using http_server_t = ::http::server;
