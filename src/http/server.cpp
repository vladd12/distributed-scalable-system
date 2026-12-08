#include "http/server.hpp"

#include <core/errors.hpp>
#include <utils/strings.hpp>

namespace
{
/// @brief   Returns true if an `async_accept` error means the acceptor itself
///          is broken and retrying is pointless.
/// @details `bad_descriptor` - acceptor is closed/invalid;
///          `access_denied` - missing privileges (port < 1024 without root);
///          other codes signal unsupported address family, unsupported operation,
///          or an internal fault. For these the server should stop accepting rather than spin.
bool is_fatal_accept_error(const boost::system::error_code &ec) noexcept
{
  // clang-format off
  return ec == boost::asio::error::bad_descriptor               ||
         ec == boost::asio::error::access_denied                ||
         ec == boost::asio::error::address_family_not_supported ||
         ec == boost::asio::error::operation_not_supported      ||
         ec == boost::asio::error::fault;
  // clang-format on
}

/// @brief   Returns true if an `async_accept` error is caused by exhausted
///          process resources and a delayed retry may succeed.
/// @details Currently only `no_descriptors` (EMFILE) - the process hit its
///          open-files limit. The accept loop backs off and retries; the
///          situation usually resolves once other sessions are closed.
bool is_resource_exhaustion(const boost::system::error_code &ec) noexcept
{
  return ec == boost::asio::error::no_descriptors; // EMFILE
}
}

namespace http
{

// ---------------------------------------------------------------------------
// http::server
// ---------------------------------------------------------------------------

server::server(asio::io_context &ctx, const std::uint16_t port, http_configuration cfg)
    : m_ctx(ctx)
    , m_acceptor(ctx, tcp::endpoint(asio::ip::make_address("0.0.0.0"), port))
    , m_cfg(std::move(cfg))
    , m_waiter(details::create_default_exponential_backoff_waiter(ctx))
    , m_stopped(false)
{
  m_default_handler = [](const request &) { return response::text(status_code::NOT_FOUND, "Not Found"); };
  do_accept();
}

server::~server() noexcept
{
  // Best-effort: cancel pending async ops. Their handlers run later with
  // `operation_aborted` and return early, but `this` may already be gone —
  // full safety requires the state-pattern refactor (see README).
  boost::system::error_code ignored;
  m_acceptor.cancel(ignored);
  m_acceptor.close(ignored);
  (void)m_waiter->cancel(ignored); // TODO: logging number of canceled operations
}

void server::route(method m, const std::string &path, request_handler handler)
{
  m_routes[route_key { m, path }] = std::move(handler);
}

void server::set_default_handler(request_handler handler)
{
  m_default_handler = std::move(handler);
}

void server::stop()
{
  {
    std::lock_guard<std::mutex> lock(m_sessions_mutex);
    if (m_stopped)
      return;
    m_stopped = true;
  }

  // Schedule the actual shutdown on the io_context thread to avoid racing
  // with in-flight session handlers (m_socket, m_timer, m_handler).
  asio::post(m_ctx, [this] {
    // 1) Stop accepting — cancels the pending async_accept.
    boost::system::error_code ignored;
    m_acceptor.close(ignored);

    // 2) Cancel the backoff waiter if it's mid-retry.
    if (m_waiter)
      (void)m_waiter->cancel(ignored);

    // 3) Shut down every live session.
    std::unordered_set<server_session_ptr> to_stop;
    {
      std::lock_guard<std::mutex> lock(m_sessions_mutex);
      to_stop = std::move(m_active_sessions);
      m_active_sessions.clear();
    }
    for (auto &s : to_stop)
      s->shutdown();
  });
}

std::size_t server::active_sessions() const
{
  std::lock_guard<std::mutex> lock(m_sessions_mutex);
  return m_active_sessions.size();
}

bool server::is_stopped() const
{
  std::lock_guard<std::mutex> lock(m_sessions_mutex);
  return m_stopped;
}

bool server::track_session(const server_session_ptr &session)
{
  std::lock_guard<std::mutex> lock(m_sessions_mutex);
  if (m_stopped)
    return false;
  m_active_sessions.insert(session);
  return true;
}

void server::untrack_session(const server_session_ptr &session)
{
  std::lock_guard<std::mutex> lock(m_sessions_mutex);
  m_active_sessions.erase(session);
}

void server::do_accept()
{
  m_acceptor.async_accept([this](boost::system::error_code ec, tcp::socket socket) {
    if (ec == asio::error::operation_aborted)
      return;

    if (ec)
    {
      if (is_fatal_accept_error(ec))
      {
        // TODO: log fatal accept error
        stop();
        return;
      }
      else if (is_resource_exhaustion(ec))
      {
        // wait some time with backoff logic and try accept another one connection
        m_waiter->wait([this](const boost::system::error_code ec, const bool is_last_try) {
          // case where timer is broken
          if (ec)
            return;

          if (is_last_try)
          {
            // TODO: log exhausted retries.
            stop(); // exit accept loop cleanly; is_stopped() -> true
            return;
          }
          do_accept();
        });
        return;
      }
      // Skip transient errors (connection_aborted, connection_reset, ...) - retry.
      do_accept();
    }
    else
    {
      // TODO: logging number of canceled operations
      (void)m_waiter->reset(ec);
      if (ec)
      {
        // TODO: log error code from waiter, socket is valid
      }

      auto req_handler = [this](const request &req) { return dispatch(req); };
      auto shutdown_handler = [this](const server_session_ptr &s) { untrack_session(s); };
      auto session = details::server_session::create(std::move(socket), req_handler, shutdown_handler, m_cfg);

      if (!track_session(session))
      {
        // stop() raced with accept - discard the session.
        return;
      }

      session->start();
      do_accept();
    }
  });
}

response server::dispatch(const request &req)
{
  auto it = m_routes.find(route_key { req.line.method_type, req.line.path });
  if (it != m_routes.end())
    return it->second(req);
  return m_default_handler(req);
}

std::size_t server::route_key_hash::operator()(const route_key &key) const noexcept
{
  static constexpr std::size_t hash_constant = 0x9e3779b9;
  std::size_t h1 = std::hash<int> {}(static_cast<int>(key.method_type));
  std::size_t h2 = std::hash<std::string> {}(key.path);
  return h1 ^ (h2 + hash_constant + (h1 << 6) + (h1 >> 2)); // better hashing
}

} // namespace http
