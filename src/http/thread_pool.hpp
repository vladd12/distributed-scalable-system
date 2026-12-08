#pragma once

#include <utils/singleton.hpp>
//
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
//
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace http::details
{

namespace asio = boost::asio;

/// @brief Detects the default thread pool size that depends on the hardware.
[[nodiscard]] std::size_t detect_shard_count() noexcept;

/// @brief   Fixed-size pool of io_contexts, one per worker thread.
/// @details The number of shards equals std::thread::hardware_concurrency(),
///          clamped to [4, 32]. Pass explicit @p size to override (only
///          recommended for tests).
/// @note    Not copyable, not movable.
/// @note    shutdown() blocks until all worker threads have joined. Pending
///          handlers that never complete will block shutdown() indefinitely -
///          drain all components before shutting the pool down.
/// @note    NOT a true singleton: the class can be instantiated multiple
///          times. `get_instance()` returns the process-wide instance;
///          constructing a local thread_pool spawns **additional** worker
///          threads with their own io_contexts. Use local instances only
///          in tests; in production use `thread_pool::get_instance()`.
class thread_pool final : public utils::singleton<thread_pool>
{
public:
  /// @brief Constructs the pool, auto-detecting the shard count.
  /// @param size Number of shards. Clamped to [1, max_thread_pool_size].
  ///             Defaults to the auto-detected value; override only for tests.
  thread_pool(std::size_t size = detect_shard_count());
  ~thread_pool();

  thread_pool(const thread_pool &) = delete;
  thread_pool &operator=(const thread_pool &) = delete;
  thread_pool(thread_pool &&) = delete;
  thread_pool &operator=(thread_pool &&) = delete;

  /// @brief Returns the next shard in round-robin order.
  [[nodiscard]] asio::io_context &next_shard() noexcept;

  /// @brief   Returns the id of the thread servicing @p ctx, or a
  ///          default-constructed id if @p ctx is not owned by this pool.
  /// @details Used by components to detect "am I being destroyed from my
  ///          own io_context thread?" and avoid self-deadlock.
  [[nodiscard]] std::thread::id thread_id_for(asio::io_context &ctx) const;

  /// @brief Returns the number of shards (and worker threads) in the pool.
  [[nodiscard]] std::size_t shard_count() const noexcept;

  /// @brief Stops all worker threads and joins them. Idempotent.
  void shutdown() noexcept;

private:
  struct shard;
  std::vector<std::unique_ptr<shard>> m_shards;
  std::atomic<std::size_t> m_next { 0 };
  mutable std::mutex m_ids_mutex;
  std::unordered_map<asio::io_context *, std::thread::id> m_thread_ids;
  std::atomic<bool> m_stopped { false };

  /// @brief For integration testing purposes only.
  friend struct thread_pool_test_access;
};

} // namespace http::details
