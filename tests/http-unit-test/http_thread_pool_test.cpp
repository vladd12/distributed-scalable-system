#include <boost/asio/post.hpp>
//
#include <gtest/gtest.h>
#include <http/thread_pool.hpp>
//
#include <atomic>
#include <chrono>
#include <future>

using namespace std::chrono_literals;

TEST(thread_pool_test, reports_at_least_one_shard)
{
  http::details::thread_pool pool;
  EXPECT_GE(pool.shard_count(), 1u);
}

TEST(thread_pool_test, next_shard_rotates_across_shards)
{
  http::details::thread_pool pool;
  if (pool.shard_count() < 2)
    GTEST_SKIP() << "pool has only one shard";

  auto &a = pool.next_shard();
  auto &b = pool.next_shard();
  EXPECT_NE(&a, &b);
}

TEST(thread_pool_test, next_shard_visits_every_shard)
{
  http::details::thread_pool pool;
  const auto n = pool.shard_count();

  std::vector<http::details::asio::io_context *> seen;
  seen.reserve(n);
  for (std::size_t i = 0; i < n; ++i)
    seen.push_back(&pool.next_shard());

  // Exactly n distinct shards, none repeated.
  std::sort(seen.begin(), seen.end());
  EXPECT_EQ(std::unique(seen.begin(), seen.end()), seen.end());
}

TEST(thread_pool_test, thread_id_for_returns_real_thread_id)
{
  http::details::thread_pool pool;
  auto &ctx = pool.next_shard();
  const auto id = pool.thread_id_for(ctx);
  EXPECT_NE(id, std::thread::id {});
}

TEST(thread_pool_test, thread_id_for_unknown_context_returns_default)
{
  http::details::thread_pool pool;
  http::details::asio::io_context foreign_ctx;
  EXPECT_EQ(pool.thread_id_for(foreign_ctx), std::thread::id {});
}

TEST(thread_pool_test, posted_handler_runs_on_worker_thread)
{
  http::details::thread_pool pool;
  auto &ctx = pool.next_shard();

  std::promise<std::thread::id> done;
  auto fut = done.get_future();
  http::details::asio::post(ctx, [&done] { done.set_value(std::this_thread::get_id()); });

  ASSERT_EQ(fut.wait_for(2s), std::future_status::ready);
  EXPECT_EQ(fut.get(), pool.thread_id_for(ctx));
}

TEST(thread_pool_test, all_shards_service_handlers)
{
  http::details::thread_pool pool;
  const auto n = pool.shard_count();

  std::atomic<int> completed { 0 };
  for (std::size_t i = 0; i < n; ++i)
    http::details::asio::post(pool.next_shard(), [&completed] { completed.fetch_add(1); });

  // Wait for all handlers to run.
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (completed.load() < static_cast<int>(n) && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);

  EXPECT_EQ(completed.load(), static_cast<int>(n));
}

TEST(thread_pool_test, shutdown_is_idempotent)
{
  http::details::thread_pool pool;
  EXPECT_NO_THROW(pool.shutdown());
  EXPECT_NO_THROW(pool.shutdown());
  EXPECT_NO_THROW(pool.shutdown());
}

TEST(thread_pool_test, destructor_runs_shutdown)
{
  // If dtor didn't join threads, this test would leak threads (visible under
  // ASan/TSan as leaks and under valgrind as "still reachable").
  EXPECT_NO_THROW({ http::details::thread_pool pool; });
}

TEST(thread_pool_test, default_thread_pool_is_singleton)
{
  auto &a = http::details::default_thread_pool();
  auto &b = http::details::default_thread_pool();
  EXPECT_EQ(&a, &b);
}

TEST(thread_pool_test, shutdown_drains_pending_handlers)
{
  // Post a handler that signals a promise, then call shutdown. The handler
  // must run before shutdown returns — work_guard reset lets run() finish,
  // but pending handlers are still processed.
  http::details::thread_pool pool;
  auto &ctx = pool.next_shard();

  std::promise<void> done;
  auto fut = done.get_future();
  http::details::asio::post(ctx, [&done] { done.set_value(); });

  pool.shutdown();
  EXPECT_EQ(fut.wait_for(0s), std::future_status::ready);
}
