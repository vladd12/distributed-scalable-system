#include "http/details/server_session.hpp"

#include <utils/strings.hpp>

namespace http::details
{

server_session::server_session(
    tcp::socket socket, request_handler req_handler, shutdown_handler on_shutdown, http_configuration cfg)
    : session(std::move(socket), std::move(cfg))
    , m_req_handler(std::move(req_handler))
    , m_on_shutdown(std::move(on_shutdown))
{
}

server_session::pointer server_session::create(
    tcp::socket socket, request_handler req_handler, shutdown_handler on_shutdown, http_configuration cfg)
{
  return std::shared_ptr<server_session>(
      new server_session(std::move(socket), std::move(req_handler), std::move(on_shutdown), std::move(cfg)));
}

void server_session::start()
{
  do_read();
}

void server_session::on_message_parsed(read_t req)
{
  m_keep_alive = (req.line.version == http_version);
  auto it = req.headers.find("Connection");
  if (it != req.headers.end())
    m_keep_alive = utils::to_lower(it->second) != "close";

  write_t resp;
  try
  {
    resp = m_req_handler(req);
  } catch (const std::exception &ex)
  {
    resp = response::text(status_code::INTERNAL_SERVER_ERROR, std::string(ex.what()));
    m_keep_alive = false;
  }

  resp.headers["Connection"] = m_keep_alive ? "keep-alive" : "close";
  do_write(resp);
}

void server_session::on_write_complete()
{
  if (m_keep_alive)
    do_read();
  else
    shutdown();
}

void server_session::on_error(boost::system::error_code)
{
  shutdown();
}

void server_session::on_protocol_error(status_code code, std::string_view what)
{
  // TODO: log at warn/error level with `what` and peer endpoint.
  (void)what;

  m_keep_alive = false;
  auto resp = response::text(code, std::string(status_text_for(code)));
  resp.headers["Connection"] = "close";
  do_write(resp);
}

void server_session::on_shutdown()
{
  if (m_on_shutdown)
    m_on_shutdown(shared_from_this());
}

} // namespace http::details
