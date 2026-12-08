#include <http/details/session.hpp>
#include <http/request.hpp>
#include <http/response.hpp>

namespace http
{
namespace asio = boost::asio;
using tcp = asio::ip::tcp;

/// @brief   Callback invoked when a request completes.
/// @details `ec` is non-zero on failure (connection closed, timeout, parse error);
///          `response` is only meaningful when `ec == 0`. Invoked exactly once per request.
using response_callback = std::function<void(boost::system::error_code, const response &)>;

/// @brief   Callback invoked when an async connect attempt completes.
/// @details `ec` is non-zero on DNS or TCP failure.
using on_connect_callback = std::function<void(boost::system::error_code)>;

/// @brief Client connection strategy.
enum class client_conn_type
{
  sync = 0, ///< Constructor blocks; throws core::http_error on failure.
  async     ///< on_connected(handler) drives connect; requires running io_context.
};
} // namespace http

namespace http::details
{

// ---------------------------------------------------------------------------
// http::client::client_session
// ---------------------------------------------------------------------------

/// @brief   One-shot HTTP client session: connects, sends one request, receives
///          one response, then optionally keeps the socket open for another.
/// @details All HTTP state-machine logic lives in http::session. This class
///          only wires up: resolver, connect strategy (sync/async), the
///          request callback, and the three hooks.
class client_session final : public session<client_session, response, request>
{
private:
  tcp::resolver m_resolver;               ///< DNS resolver used for sync/async connect
  response_callback m_callback;           ///< Callback of the in-flight request (one at a time)
  on_connect_callback m_on_conn_callback; ///< Callback awaited by on_connected()
  std::string m_host;                     ///< Remote host (kept for Host header and reconnect)
  std::uint16_t m_port;                   ///< Remote port (kept for Host header)
  client_conn_type m_conn_type;           ///< Whether connect() is done sync or async

  /// @brief   Private ctor of the client session object.
  /// @details Use create() for client session object creation.
  client_session(asio::io_context &ctx, const std::string &host, const std::uint16_t port,
      const client_conn_type conn_type, http_configuration cfg);

public:
  /// @brief Factory: creates a session bound to the given endpoint.
  /// @param ctx       io_context that will drive async operations.
  /// @param host      Remote host.
  /// @param port      Remote port.
  /// @param conn_type sync or async connect strategy.
  /// @param cfg       Session configuration.
  [[nodiscard]] static pointer create(asio::io_context &ctx, const std::string &host, const std::uint16_t port,
      const client_conn_type conn_type, http_configuration cfg);

  /// @brief Returns the connect strategy chosen at object construction.
  [[nodiscard]] inline client_conn_type get_connect_type() const noexcept
  {
    return m_conn_type;
  }

  /// @brief  Synchronously resolves and connects. Blocks the calling thread.
  /// @throws core::http_error on resolve or connect failure.
  void sync_connect();

  /// @brief   Asynchronously resolves and connects.
  /// @param   handle Invoked once with the final status (resolve or connect error).
  /// @details Caller must pump io_context for the operation to make progress.
  void async_connect(on_connect_callback handle);

  /// @brief   Sends one request; the response is delivered via cb.
  /// @param   req Request to send (moved).
  /// @param   cb  Response callback (may be empty; then the response is dropped).
  /// @details Fills in default Host and Connection headers if absent, then
  ///          hands the write off to the base state machine. Only one request
  ///          can be in flight at a time; the previous callback is overwritten.
  void async_request(write_t req, response_callback cb);

  // --- hooks from http::session ---

  /// @brief   Hook: a full response has been parsed. Invokes the pending callback.
  /// @details Inspects the Connection header to decide keep-alive for the next
  ///          request. Callback is cleared before invocation, so a new request
  ///          may be started from within it (chained requests).
  void on_message_parsed(read_t resp);

  /// @brief Hook: request was fully written. Switch to reading the response.
  void on_write_complete();

  /// @brief Hook: any failure. Shuts the socket down and delivers the error.
  void on_error(boost::system::error_code ec);

  /// @brief Hook: a protocol-level violation was detected by the base state machine
  ///        (oversized response headers or body). Client cannot send an HTTP error
  ///        response back; surface the failure to the caller and close.
  void on_protocol_error(status_code /*code*/, std::string_view /*what*/);

  /// @brief   Cancels a pending request (if any) and closes the underlying socket.
  /// @details A pending response callback (if any) is invoked exactly once with
  ///          `asio::error::operation_aborted` **after** the socket is closed,
  ///          so the caller is not left waiting and observes `is_closed() == true`
  ///          inside the callback. Idempotent.
  void close();

  /// @brief Called exactly once by base shutdown().
  void on_shutdown();
};
} // namespace http::details

namespace http
{
using client_session_ptr = details::client_session::pointer;
} // namespace http
