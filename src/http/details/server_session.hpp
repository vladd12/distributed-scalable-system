#pragma once

#include <http/details/session.hpp>
#include <http/request.hpp>
#include <http/response.hpp>
//
#include <boost/asio.hpp>
//
#include <functional>

namespace http
{
namespace asio = boost::asio;
using tcp = asio::ip::tcp;

/// @brief   Synchronous request handler.
/// @details Invoked on the io_context thread. If it throws, the session turns
///          the exception into a 500 response and closes the connection.
///          Should not block the thread - long work must be offloaded elsewhere.
using request_handler = std::function<response(const request &)>;
} // namespace http

namespace http::details
{
/// @brief   One-shot HTTP server session: accepts a socket, reads a request,
///          dispatches it via the route handler, writes the response, then either
///          loops (keep-alive) or shuts down (Connection: close).
/// @details All HTTP state-machine logic lives in http::session. This class
///          only wires up: the request handler and the three hooks.
class server_session final : public session<server_session, request, response>
{
public:
  using shutdown_handler = std::function<void(const pointer &)>;

private:
  request_handler m_req_handler;  ///< User-provided request dispatcher
  shutdown_handler m_on_shutdown; ///< Shutdown callback.

  /// @brief   Private ctor of the server session object.
  /// @details Use create() for server session object creation.
  server_session(tcp::socket socket, request_handler req_handler, shutdown_handler on_shutdown, http_configuration cfg);

public:
  /// @brief Factory: wraps an accepted socket in a server_session.
  /// @param socket  Socket returned by acceptor (moved in).
  /// @param handler Request handler to dispatch to.
  /// @param cfg     Session configuration.
  [[nodiscard]] static pointer create(
      tcp::socket socket, request_handler req_handler, shutdown_handler on_shutdown, http_configuration cfg);

  /// @brief Entry point: starts the first read cycle.
  void start();

  // --- hooks from http::details::session ---

  /// @brief   Hook: a full request has been parsed. Dispatches it and writes the response.
  /// @details Keep-alive defaults to the protocol version (true for HTTP/1.1,
  ///          false otherwise) and is overridden by the incoming Connection
  ///          header if present. Catches handler exceptions into 500 responses
  ///          (which force close) and echoes the effective Connection decision
  ///          in the response.
  void on_message_parsed(read_t req);

  /// @brief Hook: response was fully written. Either loop back to read or close.
  void on_write_complete();

  /// @brief Hook: any failure. Shuts the socket down (server side has nothing to report).
  void on_error(boost::system::error_code);

  /// @brief   Hook: protocol-level violation detected by the base state machine
  ///          (malformed request, oversized headers/body, invalid framing).
  /// @details Sends the corresponding generic HTTP error response (status reason
  ///          phrase, no diagnostic details - those would leak parser internals
  ///          to the peer) and forces connection close. @p what is a diagnostic
  ///          message intended for logging only.
  void on_protocol_error(status_code code, std::string_view what);

  /// @brief Called exactly once by base shutdown().
  void on_shutdown();
};

} // namespace http::details

namespace http
{
using server_session_ptr = details::server_session::pointer;
} // namespace http
