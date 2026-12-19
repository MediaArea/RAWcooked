#pragma once

#include <functional>
#include <future>
#include <mutex>
#include <queue>
#include <thread>
#include <utility>
#include <vector>

#include "SafeQueue.h"

class ThreadPool {
private:
  class ThreadWorker {
  private:
    size_t m_id;
    ThreadPool * m_pool;
  public:
    ThreadWorker(ThreadPool * pool, const size_t id)
      : m_pool(pool), m_id(id) {
    }

    void operator()() {
      if (m_pool->m_thread_init) {
        m_pool->m_thread_init();
      }
      std::function<void()> func;
      bool dequeued;
      for (;;) {
        {
          // Queue is checked and filled under the same lock, so a wake up is not lost
          std::unique_lock<std::mutex> lock(m_pool->m_conditional_mutex);
          m_pool->m_conditional_lock.wait(lock, [this] { return m_pool->m_shutdown || !m_pool->m_queue.empty(); });
          if (m_pool->m_shutdown) {
            return;
          }
          dequeued = m_pool->m_queue.dequeue(func);
        }
        if (dequeued) {
          func();
        }
      }
    }
  };

  bool m_shutdown;
  SafeQueue<std::function<void()>> m_queue;
  std::vector<std::thread> m_threads;
  std::mutex m_conditional_mutex;
  std::condition_variable m_conditional_lock;
  void (*m_thread_init)(); // Called at the start of each thread (e.g. for setting its priority)
public:
  ThreadPool(const size_t n_threads, void (*thread_init)() = nullptr)
    : m_threads(std::vector<std::thread>(n_threads)), m_shutdown(false), m_thread_init(thread_init) {
  }

  ThreadPool(const ThreadPool &) = delete;
  ThreadPool(ThreadPool &&) = delete;

  ThreadPool & operator=(const ThreadPool &) = delete;
  ThreadPool & operator=(ThreadPool &&) = delete;

  // Count of threads
  size_t size() const {
    return m_threads.size();
  }

  // Inits thread pool
  void init() {
    for (size_t i = 0; i < m_threads.size(); ++i) {
      m_threads[i] = std::thread(ThreadWorker(this, i));
    }
  }

  // Waits until threads finish their current task and shutdowns the pool
  void shutdown() {
    {
      std::unique_lock<std::mutex> lock(m_conditional_mutex);
      m_shutdown = true;
    }
    m_conditional_lock.notify_all();
    
    for (size_t i = 0; i < m_threads.size(); ++i) {
      m_threads[i].join();
    }
  }

  // Submit a function to be executed asynchronously by the pool
  template<typename F, typename...Args>
  auto submit(F&& f, Args&&... args) -> std::future<decltype(f(args...))> {
    // Create a function with bounded parameters ready to execute
    std::function<decltype(f(args...))()> func = std::bind(std::forward<F>(f), std::forward<Args>(args)...);
    // Encapsulate it into a shared ptr in order to be able to copy construct / assign 
    auto task_ptr = std::make_shared<std::packaged_task<decltype(f(args...))()>>(func);

    // Wrap packaged task into void function
    std::function<void()> wrapper_func = [task_ptr]() {
      (*task_ptr)(); 
    };

    // Enqueue generic wrapper function
    {
      std::unique_lock<std::mutex> lock(m_conditional_mutex);
      m_queue.enqueue(wrapper_func);
    }

    // Wake up one thread if its waiting
    m_conditional_lock.notify_one();

    // Return future from promise
    return task_ptr->get_future();
  }
};
