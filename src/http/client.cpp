#include "http/client.hpp"

#include <http/details/session.hpp>
#include <utils/strings.hpp>

namespace http
{

// ---------------------------------------------------------------------------
// http::client
// ---------------------------------------------------------------------------

client::client(asio::io_context &ctx, const std::string &host, const std::uint16_t port,
    const client_conn_type conn_type, http_configuration cfg)
    : m_host(host), m_session(details::client_session::create(ctx, host, port, conn_type, std::move(cfg)))
{
  if (m_session->get_connect_type() == client_conn_type::sync)
    m_session->sync_connect();
}

void client::on_connected(on_connect_callback handler)
{
  if (m_session->get_connect_type() == client_conn_type::async)
    m_session->async_connect(std::move(handler));
}

void client::close()
{
  m_session->close();
}

bool client::is_closed() const
{
  return !m_session->is_open();
}

void client::get(const std::string &path, const headers_t &headers, response_callback handler)
{
  request req { { method::GET, path, "HTTP/1.1" }, headers, {} };
  async_request(std::move(req), std::move(handler));
}

void client::post(const std::string &path, const headers_t &headers, const std::string &body, response_callback handler)
{
  request req { { method::POST, path, "HTTP/1.1" }, headers, body };
  async_request(std::move(req), std::move(handler));
}

void client::put(const std::string &path, const headers_t &headers, const std::string &body, response_callback handler)
{
  request req { { method::PUT, path, "HTTP/1.1" }, headers, body };
  async_request(std::move(req), std::move(handler));
}

void client::delete_(const std::string &path, const headers_t &headers, response_callback handler)
{
  request req { { method::DELETE_, path, "HTTP/1.1" }, headers, {} };
  async_request(std::move(req), std::move(handler));
}

void client::async_request(request req, response_callback handler)
{
  m_session->async_request(std::move(req), std::move(handler));
}

} // namespace http
