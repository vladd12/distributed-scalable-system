#include "http/thread_pool.hpp"

#include <algorithm> // std::clamp

namespace
{
constexpr inline std::size_t min_thread_pool_size = 4ull;
constexpr inline std::size_t max_thread_pool_size = 32ull;
} // namespace

namespace http::details
{

// ---------------------------------------------------------------------------
// http::details::detect_shard_count
// ---------------------------------------------------------------------------

std::size_t detect_shard_count() noexcept
{
  const std::size_t hc = static_cast<std::size_t>(std::thread::hardware_concurrency());
  if (hc < min_thread_pool_size)
    return min_thread_pool_size;
  else if (hc > max_thread_pool_size)
    return max_thread_pool_size;
  else
    return hc;
}

// ---------------------------------------------------------------------------
// http::details::thread_pool::shard
// ---------------------------------------------------------------------------

struct thread_pool::shard final
{
  asio::io_context ctx;
  asio::executor_work_guard<asio::io_context::executor_type> guard;
  std::thread thread;
  std::thread::id thread_id;

  inline shard() : guard(asio::make_work_guard(ctx))
  {
    thread = std::thread([this] { ctx.run(); });
    thread_id = thread.get_id();
  }

  inline ~shard()
  {
    guard.reset();
    if (thread.joinable())
      thread.join();
  }

  shard(const shard &) = delete;
  shard &operator=(const shard &) = delete;
};

// ---------------------------------------------------------------------------
// http::details::thread_pool
// ---------------------------------------------------------------------------

thread_pool::thread_pool(size_t size)
{
  size = std::clamp(size, 1ull, max_thread_pool_size);
  m_shards.reserve(size);
  for (std::size_t i = 0; i < size; ++i)
    m_shards.push_back(std::make_unique<shard>());

  {
    std::lock_guard<std::mutex> lock(m_ids_mutex);
    for (auto &s : m_shards)
      m_thread_ids[&s->ctx] = s->thread_id;
  }
}

thread_pool::~thread_pool()
{
  shutdown();
}

asio::io_context &thread_pool::next_shard() noexcept
{
  const auto idx = m_next.fetch_add(1, std::memory_order_relaxed) % m_shards.size();
  return m_shards[idx]->ctx;
}

std::thread::id thread_pool::thread_id_for(asio::io_context &ctx) const
{
  std::lock_guard<std::mutex> lock(m_ids_mutex);
  const auto it = m_thread_ids.find(&ctx);
  return (it != m_thread_ids.end()) ? it->second : std::thread::id {};
}

std::size_t thread_pool::shard_count() const noexcept
{
  return m_shards.size();
}

void thread_pool::shutdown() noexcept
{
  if (m_stopped.exchange(true))
    return; // already stopped

  // Reset work guards so each io_context::run() returns once its pending
  // handlers complete, then join the worker threads.
  for (auto &shard : m_shards)
    shard->guard.reset();

  for (auto &shard : m_shards)
  {
    if (shard->thread.joinable())
      shard->thread.join();
  }
}

// ---------------------------------------------------------------------------
// http::details::default_thread_pool
// ---------------------------------------------------------------------------

thread_pool &default_thread_pool()
{
  static thread_pool instance;
  return instance;
}

} // namespace http::details
