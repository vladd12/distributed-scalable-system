#include "http/server.hpp"

namespace http
{

// ---------------------------------------------------------------------------
// http::server
// ---------------------------------------------------------------------------

server::server(asio::io_context &ctx, const std::uint16_t port, http_configuration cfg)
    : m_state(std::make_shared<details::server_state>(ctx, port, std::move(cfg)))
{
  m_state->do_accept();
}

server::~server() noexcept
{
  auto state = std::move(m_state);
  if (!state)
    return;

  {
    std::lock_guard lock(state->m_mutex);
    state->m_stopped = true;
  }

  // If the io_context is already stopped, posting is pointless: the handler
  // would sit in the queue with a live shared_ptr<state>, outlive us, and be
  // destroyed inside ~io_context — which then destroys acceptor/timer on a
  // half-destroyed service (UB, SEH). Clean up synchronously instead.
  if (state->m_ctx.stopped())
  {
    state->initiate_shutdown();
    return;
  }

  // Schedule cleanup on the io_context thread to avoid racing with in-flight
  // session handlers. If the ctx is not running, the post will never fire and
  // we fall through to the 5s timeout below.
  // Normal path: weak_ptr so the lambda does NOT keep `state` alive.
  asio::post(state->m_ctx, [weak_state = std::weak_ptr<details::server_state>(state)]() {
    if (auto state = weak_state.lock())
      state->initiate_shutdown();
  });

  std::unique_lock lock(state->m_mutex);
  const bool drained = state->m_cv.wait_for(lock, std::chrono::seconds(5), [&] { return state->m_drain_done; });
  // TODO: log if !drained — sessions leak until ctx drains pending handlers.
  (void)drained;
}

void server::route(method m, const std::string &path, request_handler handler)
{
  auto state = m_state;
  if (state)
    state->route(m, path, std::move(handler));
}

void server::set_default_handler(request_handler handler)
{
  auto state = m_state;
  if (state)
    state->set_default_handler(std::move(handler));
}

void server::stop()
{
  auto state = m_state;
  if (state)
    state->stop();
}

std::size_t server::active_sessions() const
{
  auto state = m_state;
  return (state) ? state->active_sessions() : std::size_t { 0 };
}

bool server::is_stopped() const
{
  auto state = m_state;
  return (state) ? state->is_stopped() : true;
}

} // namespace http
