#include "http/details/client_session.hpp"

#include <utils/strings.hpp>

namespace http::details
{
client_session::client_session(asio::io_context &ctx, const std::string &host, const std::uint16_t port,
    const client_conn_type conn_type, http_configuration cfg)
    : session(tcp::socket(ctx), std::move(cfg)), m_resolver(ctx), m_host(host), m_port(port), m_conn_type(conn_type)
{
}

client_session::pointer client_session::create(asio::io_context &ctx, const std::string &host, const std::uint16_t port,
    const client_conn_type conn_type, http_configuration cfg)
{
  return std::shared_ptr<client_session>(new client_session(ctx, host, port, conn_type, std::move(cfg)));
}

void client_session::sync_connect()
{
  boost::system::error_code ec;
  auto results = m_resolver.resolve(m_host, std::to_string(m_port), ec);
  if (ec)
  {
    shutdown();
    throw core::http_error(ec.message());
  }
  asio::connect(m_socket, results, ec);
  if (ec)
  {
    shutdown();
    throw core::http_error(ec.message());
  }
}

void client_session::async_connect(on_connect_callback handle)
{
  m_on_conn_callback = std::move(handle);
  m_resolver.async_resolve(m_host, std::to_string(m_port), //
      [self = shared_from_this()](boost::system::error_code ec, tcp::resolver::results_type results) {
        // on resolving
        if (ec)
        {
          if (self->m_on_conn_callback)
            self->m_on_conn_callback(ec);
        }
        else
        {
          asio::async_connect(self->m_socket, results, //
              [self = self](boost::system::error_code ec, tcp::endpoint) {
                // on connection
                if (self->m_on_conn_callback)
                  self->m_on_conn_callback(ec);
              });
        }
      });
}

void client_session::async_request(write_t req, response_callback cb)
{
  if (!is_open())
  {
    if (cb)
      cb(asio::error::not_connected, {});
    return;
  }

  if (!req.headers.contains("Host"))
    req.headers["Host"] = m_host + ":" + std::to_string(m_port);
  if (!req.headers.contains("Connection"))
    req.headers["Connection"] = "Keep-Alive";

  m_callback = std::move(cb);
  do_write(req);
}

void client_session::on_message_parsed(read_t resp)
{
  m_keep_alive = (resp.line.version == http_version);
  auto it = resp.headers.find("Connection");
  if (it != resp.headers.end())
    m_keep_alive = utils::to_lower(it->second) != "close";

  auto cb = std::move(m_callback);
  m_callback = nullptr;
  if (cb)
    cb({}, std::move(resp));

  if (!m_keep_alive)
    shutdown();
}

void client_session::on_write_complete()
{
  do_read();
}

void client_session::on_error(boost::system::error_code ec)
{
  auto cb = std::move(m_callback);
  m_callback = nullptr;
  shutdown();
  if (cb)
    cb(ec, {});
}

void client_session::on_protocol_error(status_code /*code*/, std::string_view /*what*/)
{
  on_error(asio::error::invalid_argument);
}

void client_session::close()
{
  auto cb = std::move(m_callback);
  m_callback = nullptr;
  shutdown();
  if (cb)
    cb(asio::error::operation_aborted, {});
}

void client_session::on_shutdown()
{
  // No lifecycle tracking on the client side; nothing to do.
}

} // namespace http::details
