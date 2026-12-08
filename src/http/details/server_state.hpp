#include <http/details/backoff.hpp>
#include <http/details/server_session.hpp>
//
#include <unordered_set>

namespace http::details
{
/// @brief   Shared state owned by `server`. Holds everything that must outlive
///          any single method call: acceptor, routes, sessions, condition variable.
/// @details Pending async handlers capture `shared_ptr<state>` (for the accept
///          loop) or `weak_ptr<state>` (for session callbacks). This guarantees
///          they never touch a destroyed `server`.
struct server_state final : public std::enable_shared_from_this<server_state>
{
private:
  /// @brief   Key for exact-match routing: (method, path).
  /// @details `path` is compared verbatim (no normalization — send "/Health" and
  ///          "/health" are different keys). Query string is part of the path.
  struct route_key
  {
    method method_type; ///< HTTP method.
    std::string path;   ///< Request target as received (including query, if any).
    bool operator==(const route_key &other) const = default;
  };

  /// @brief Hash combiner for route_key.
  struct route_key_hash
  {
    std::size_t operator()(const route_key &key) const noexcept;
  };

public:
  asio::io_context &m_ctx;                                                 ///< Reference to the owning io_context.
  tcp::acceptor m_acceptor;                                                ///< Listening socket (0.0.0.0).
  std::unordered_map<route_key, request_handler, route_key_hash> m_routes; ///< Routes by (method, path).
  request_handler m_default_handler;                                       ///< Fallback if no route matches.
  http_configuration m_cfg;                                                ///< HTTP configuration for server sessions.
  std::shared_ptr<exponential_backoff_waiter<asio::chrono::microseconds>> m_waiter; ///< Backoff async waiter.

  mutable std::mutex m_mutex;
  std::unordered_set<server_session_ptr> m_sessions;
  std::condition_variable m_cv;
  bool m_stopped;
  bool m_drain_done;

  /// @brief  Constructs the server state.
  /// @param  ctx   The io_context that drives async operations.
  /// @param  port  The TCP port to listen on (all interfaces, 0.0.0.0).
  /// @throws boost::system::system_error if the port cannot be bound (e.g. busy).
  server_state(asio::io_context &ctx, std::uint16_t port, http_configuration cfg);

  /// @brief   Accepts the next incoming connection and starts a server_session for it.
  void do_accept();

  void route(method m, const std::string &path, request_handler handler);
  void set_default_handler(request_handler handler);
  void stop();
  std::size_t active_sessions() const;
  bool is_stopped() const;

  /// @brief   Routes a parsed request to the matching handler.
  /// @param   req Parsed request; lookup key is (req.line.method_type, req.line.path).
  /// @return  Response produced by the matched handler or by the default handler.
  [[nodiscard]] response dispatch(const request &req);

  /// @brief  Registers a session for lifecycle tracking.
  /// @return true if the session was registered; false if the server is
  ///         stopping (caller must discard the session).
  [[nodiscard]] bool track_session(const server_session_ptr &session);

  /// @brief   Removes a session from the active set, called from the session's shutdown path.
  void untrack_session(const server_session_ptr &session);

  void initiate_shutdown();
};

} // namespace http::details
