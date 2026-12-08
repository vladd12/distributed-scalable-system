#pragma once

#include <core/errors.hpp>
#include <http/common.hpp>
//
#include <boost/asio.hpp>
//
#include <istream>
#include <memory>
#include <string>

namespace http::details
{

namespace asio = boost::asio;
using tcp = asio::ip::tcp;

/// @brief   Shared HTTP/1.1 state machine, parameterized by role.
/// @tparam  Derived  CRTP-derived session (client_session or server_session).
/// @tparam  R        Fully-parsed read message type (request for server, response for client).
/// @tparam  W        Write message type (response for server, request for client).
/// @details Base handles: read headers, parse, size checks, read body, timeout,
///          write, shutdown. Derived only decides *what* to do at the three hooks.
///
/// Derived must provide:
///   - using read_t  = R;
///   - using write_t = W;
///   - void on_message_parsed(read_t msg);           // called on fully-read message
///   - void on_write_complete();                     // called after successful write
///   - void on_error(boost::system::error_code ec);  // called on any failure
///   - void on_protocol_error(status_code code, std::string_view what);
///       // called on protocol violation: malformed message, oversized
///       // headers/body, or invalid framing. Server should send the
///       // corresponding HTTP error response and close; client should
///       // report the error to the caller.
///   - void on_shutdown(); // called exactly once when the socket closes
template <typename Derived, typename R, typename W> //
class session : public std::enable_shared_from_this<Derived>
{
public:
  using read_t = R;  ///< Type of incoming message
  using write_t = W; ///< Type of outgoing message
  using pointer = std::shared_ptr<Derived>;

protected:
  tcp::socket m_socket;            ///< Underlying TCP socket
  asio::steady_timer m_timer;      ///< Per-operation timeout timer
  asio::streambuf m_buffer;        ///< Read buffer (header + body capacity)
  http_configuration m_cfg;        ///< Session configuration
  bool m_keep_alive = false;       ///< Whether peer agreed to keep-alive
  bool m_shutdown_invoked = false; ///< Guards on_shutdown() to fire exactly once.

  /// @brief Initializes the session around an already-open (or about-to-open) socket.
  /// @param socket Connected/owned socket (moved in).
  /// @param cfg    Session configuration (moved in).
  session(tcp::socket socket, http_configuration cfg)
      : m_socket(std::move(socket))
      , m_timer(m_socket.get_executor())
      , m_buffer(cfg.max_header_size + cfg.max_body_size)
      , m_cfg(std::move(cfg))
  {
  }

  // To avoid copy session objects.
  session(const session &) = delete;
  session &operator=(const session &) = delete;

  /// @brief   Returns the CRTP-derived instance.
  /// @details Safe for all currently supported call paths (no multiple inheritance).
  [[nodiscard]] inline Derived &derived() noexcept
  {
    return static_cast<Derived &>(*this);
  }

public:
  /// @brief   Cancels pending operations and closes the socket.
  /// @details Idempotent: safe to call multiple times. Clears the timer first
  ///          so a pending timeout cannot fire after the socket is closed.
  ///          Invokes `derived().on_shutdown()` exactly once, on the first call
  ///          that actually transitions to closed state.
  void shutdown()
  {
    if (m_shutdown_invoked)
      return;
    m_shutdown_invoked = true;

    cancel_timer();
    if (m_socket.is_open())
    {
      boost::system::error_code ignored;
      m_socket.cancel(ignored);
      m_socket.shutdown(tcp::socket::shutdown_both, ignored);
      m_socket.close(ignored);
    }
    derived().on_shutdown();
  }

  /// @brief Returns true if the underlying socket is still open.
  [[nodiscard]] inline bool is_open() const noexcept
  {
    return m_socket.is_open();
  }

protected:
  /// @brief   Starts a read cycle (headers -> body -> on_message_parsed).
  /// @details Resets the timeout and initiates async_read_until("\r\n\r\n").
  ///          Should be called from derived::start() (server) or
  ///          on_write_complete (client).
  void do_read()
  {
    start_timer();
    auto self = derived().shared_from_this();
    asio::async_read_until(m_socket, m_buffer, "\r\n\r\n",
        [this, self](boost::system::error_code ec, std::size_t) { on_headers_read(ec); });
  }

  /// @brief   Serializes and writes a message, then calls on_write_complete.
  /// @param   msg Message to serialize and write (request or response).
  /// @details Serialized payload is kept alive by a shared_ptr captured into the
  ///          handler so asio::buffer has stable memory for the whole write.
  void do_write(const write_t &msg)
  {
    auto payload = std::make_shared<const std::string>(msg.serialize());
    start_timer();
    auto self = derived().shared_from_this();
    asio::async_write(
        m_socket, asio::buffer(*payload), [this, self, payload](boost::system::error_code ec, std::size_t) {
          cancel_timer();
          if (ec)
            derived().on_error(ec);
          else
            derived().on_write_complete();
        });
  }

private:
  /// @brief   Called when the header block (up to and including CRLF CRLF) has been read.
  /// @param   ec boost::asio error from async_read_until.
  /// @details Validates header size, parses the message, validates Content-Length
  ///          against max_body_size, and either reads the remaining body or
  ///          immediately dispatches via on_message_parsed.
  void on_headers_read(boost::system::error_code ec)
  {
    cancel_timer();

    if (ec == asio::error::operation_aborted)
      return; // we cancelled (shutdown/timeout)

    if (ec == asio::error::not_found)
    {
      // Streambuf filled up before CRLF CRLF: headers exceed configured capacity.
      // TODO: log error
      derived().on_protocol_error(status_code::LARGE_HEADERS, "HTTP headers exceed configured buffer capacity");
      return;
    }
    if (ec)
    {
      // TODO: log error
      derived().on_error(ec);
      return;
    }

    // Exact header size = position of the CRLF CRLF delimiter + 4.
    constexpr static std::string_view crlf("\r\n\r\n");
    auto data = m_buffer.data();
    auto begin = asio::buffers_begin(data);
    auto end = asio::buffers_end(data);
    auto delim = std::search(begin, end, crlf.begin(), crlf.end());
    // Sanity check; async_read_until should have guaranteed the delimiter.
    if (delim == end)
    {
      // TODO: log error "HTTP message has no CRLF CRLF delimiter"
      derived().on_error(asio::error::invalid_argument);
      return;
    }
    const std::size_t header_size = static_cast<std::size_t>(std::distance(begin, delim)) + 4;
    if (header_size > m_cfg.max_header_size)
    {
      // TODO: log error
      derived().on_protocol_error(status_code::LARGE_HEADERS, "HTTP headers exceed max_header_size");
      return;
    }

    // Narrow try: parse errors -> BAD_REQUEST. Internal defensiveness (delim not
    // found) -> on_error; user handler exceptions propagate to io_context::run().
    read_t msg;
    std::size_t expected = 0;
    try
    {
      std::istream stream(&m_buffer);
      msg = read_t::parse(stream);
      m_buffer.consume(m_buffer.size());
      expected = msg.headers.content_length();
    } catch (const std::exception &ex)
    {
      // Malformed HTTP: bad request line, invalid header, duplicate Content-Length,
      // invalid Content-Length. `ex.what()` is diagnostic only - never sent to the
      // peer (info leak).
      // TODO: log ex.what().
      derived().on_protocol_error(status_code::BAD_REQUEST, ex.what());
      return;
    }

    if (expected > m_cfg.max_body_size)
    {
      // TODO: log error
      derived().on_protocol_error(status_code::LARGE_PAYLOAD, "HTTP body exceed max_body_size");
      return;
    }

    if (msg.body.size() > expected)
    {
      // Pipelining or a malicious peer: body already exceeds declared length.
      // TODO: log error
      derived().on_protocol_error(status_code::BAD_REQUEST, "invalid message framing");
      return;
    }

    const std::size_t remaining = expected - msg.body.size();
    if (remaining > 0)
      do_remaining_read(remaining, std::move(msg));
    else
      derived().on_message_parsed(std::move(msg)); // <-- outside try
  }

  /// @brief Reads exactly `remaining` more body bytes into the buffer.
  /// @param remaining Bytes left to complete the body (per Content-Length).
  /// @param msg       Partially-parsed message; moved into the handler.
  void do_remaining_read(std::size_t remaining, read_t msg)
  {
    start_timer();
    auto self = derived().shared_from_this();
    asio::async_read(m_socket, m_buffer, asio::transfer_exactly(remaining),
        [this, self, msg = std::move(msg)](
            boost::system::error_code ec, std::size_t) mutable { on_body_read(ec, std::move(msg)); });
  }

  /// @brief Appends the just-read body fragment and dispatches the message.
  /// @param ec  boost::asio error from async_read.
  /// @param msg Message whose body is to be completed.
  void on_body_read(boost::system::error_code ec, read_t msg)
  {
    cancel_timer();
    if (!ec)
    {
      msg.body.append(asio::buffers_begin(m_buffer.data()), asio::buffers_end(m_buffer.data()));
      m_buffer.consume(m_buffer.size());
      derived().on_message_parsed(std::move(msg));
    }
    else
      derived().on_error(ec);
  }

  /// @brief   Arms the per-operation timeout for the currently pending async op.
  /// @details On expiry: shutdown + on_error(timed_out). On real error:
  ///          shutdown + on_error(ec). Normal cancellation
  ///          (operation_aborted after a successful async op) is ignored.
  void start_timer()
  {
    m_timer.expires_after(m_cfg.io_timeout);
    auto self = derived().shared_from_this();
    m_timer.async_wait([this, self](boost::system::error_code ec) {
      // normal cancellation - the async op completed successfully
      if (ec == asio::error::operation_aborted)
        return;
      shutdown();
      derived().on_error(ec ? ec : asio::error::timed_out);
    });
  }

  /// @brief Disarms the timeout timer. Safe to call when no timer is armed.
  void cancel_timer()
  {
    boost::system::error_code ignored;
    m_timer.cancel(ignored);
  }
};

} // namespace http::details
