#include "http/details/server_state.hpp"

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

namespace http::details
{
server_state::server_state(asio::io_context &ctx, std::uint16_t port, http_configuration cfg)
    : m_ctx(ctx)
    , m_acceptor(ctx, tcp::endpoint(asio::ip::make_address("0.0.0.0"), port))
    , m_cfg(std::move(cfg))
    , m_waiter(details::create_default_exponential_backoff_waiter(ctx))
    , m_stopped(false)
    , m_drain_done(false)
{
  m_default_handler = [](const request &) { return response::text(status_code::NOT_FOUND, "Not Found"); };
}

std::size_t server_state::route_key_hash::operator()(const route_key &key) const noexcept
{
  static constexpr std::size_t hash_constant = 0x9e3779b9;
  std::size_t h1 = std::hash<int> {}(static_cast<int>(key.method_type));
  std::size_t h2 = std::hash<std::string> {}(key.path);
  return h1 ^ (h2 + hash_constant + (h1 << 6) + (h1 >> 2)); // better hashing
}

void server_state::do_accept()
{
  auto self_weak = weak_from_this();
  m_acceptor.async_accept([self_weak](boost::system::error_code ec, tcp::socket socket) {
    auto self = self_weak.lock();
    if (!self)
      return; // state already destroyed — no-op, socket closed by framework

    if (ec == asio::error::operation_aborted)
      return;

    if (ec)
    {
      if (is_fatal_accept_error(ec))
      {
        // TODO: log fatal accept error
        self->initiate_shutdown();
        return;
      }
      if (is_resource_exhaustion(ec))
      {
        // Wait with exponential backoff, then try accepting again.
        self->m_waiter->wait([self](boost::system::error_code w_ec, bool is_last_try) {
          if (w_ec)
            return; // timer broken
          if (is_last_try)
          {
            // TODO: log exhausted retries
            self->initiate_shutdown();
            return;
          }
          self->do_accept();
        });
        return;
      }
      // Transient errors (connection_aborted, connection_reset, ...) - retry.
      self->do_accept();
      return;
    }

    // Successful accept: reset backoff.
    boost::system::error_code w_ec;
    (void)self->m_waiter->reset(w_ec);
    // TODO: log w_ec if non-zero — socket is still valid.

    // Session callbacks hold weak_ptr<state>: they will no-op if the server
    // has been destroyed by the time they fire.
    auto req_handler = [weak = std::weak_ptr<server_state>(self)](const request &req) -> response {
      auto self = weak.lock();
      if (!self)
        return response::text(status_code::INTERNAL_SERVER_ERROR, "server shutting down");
      return self->dispatch(req);
    };
    auto shutdown_handler = [weak = std::weak_ptr<server_state>(self)](const server_session_ptr &session) {
      if (auto locked = weak.lock())
        locked->untrack_session(session);
    };

    auto session = server_session::create(std::move(socket), req_handler, shutdown_handler, self->m_cfg);

    if (!self->track_session(session))
      return; // stop() raced with accept - discard

    session->start();
    self->do_accept();
  });
}

void server_state::route(method m, const std::string &path, request_handler handler)
{
  m_routes[route_key { m, path }] = std::move(handler);
}

void server_state::set_default_handler(request_handler handler)
{
  m_default_handler = std::move(handler);
}

void server_state::stop()
{
  {
    std::lock_guard lock(m_mutex);
    if (m_stopped)
      return;
    m_stopped = true;
  }
  asio::post(m_ctx, [self_weak = weak_from_this()]() {
    if (auto self = self_weak.lock())
      self->initiate_shutdown();
  });
}

std::size_t server_state::active_sessions() const
{
  std::lock_guard lock(m_mutex);
  return m_sessions.size();
}

bool server_state::is_stopped() const
{
  std::lock_guard lock(m_mutex);
  return m_stopped;
}

response server_state::dispatch(const request &req)
{
  auto it = m_routes.find(route_key { req.line.method_type, req.line.path });
  if (it != m_routes.end())
    return it->second(req);
  return m_default_handler(req);
}

bool server_state::track_session(const server_session_ptr &session)
{
  std::lock_guard lock(m_mutex);
  if (m_stopped)
    return false;
  m_sessions.insert(session);
  return true;
}

void server_state::untrack_session(const server_session_ptr &session)
{
  std::lock_guard lock(m_mutex);
  m_sessions.erase(session);
}

void server_state::initiate_shutdown()
{
  boost::system::error_code ignored;
  m_acceptor.close(ignored);
  (void)m_waiter->cancel(ignored);

  std::unordered_set<server_session_ptr> sessions_to_stop;
  {
    std::lock_guard lock(m_mutex);
    sessions_to_stop = std::move(m_sessions);
    m_sessions.clear();
    m_drain_done = true;
  }

  for (auto &session : sessions_to_stop)
    session->shutdown();
  m_cv.notify_all();
}

} // namespace http::details
