/**
 * MIT License
 *
 * Copyright (c) 2026 Mathieu Rabine
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#ifndef IO_BENCH_LOOP_HPP
#define IO_BENCH_LOOP_HPP

// C++.
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <thread>
#include <cerrno>
#include <cstdio>
#include <ctime>

// C.
#include <pthread.h>
#include <unistd.h>
#include <sched.h>

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define IO_BENCH_PAUSE() _mm_pause ()
#elif defined(__aarch64__)
#define IO_BENCH_PAUSE() asm volatile ("yield")
#else
#define IO_BENCH_PAUSE()
#endif

namespace bench
{
    /**
     * @brief abort the benchmark.
     * @param what failed operation.
     * @param err error number.
     */
    [[noreturn]] inline void fatal (const char* what, int err = errno)
    {
        std::fprintf (stderr, "fatal: %s: %s\n", what, std::strerror (err));
        std::abort ();
    }

    /**
     * @brief read a CPU from an environment variable.
     * @param name environment variable.
     * @param fallback CPU if unset.
     * @return CPU, negative to disable pinning.
     */
    inline int envCpu (const char* name, int fallback)
    {
        const char* value = std::getenv (name);
        return value ? std::atoi (value) : fallback;
    }

    /**
     * @brief get the CPU of the event loop thread.
     * @return LOOP_CPU, default 2.
     */
    inline int loopCpu ()
    {
        return envCpu ("LOOP_CPU", 2);
    }

    /**
     * @brief get the CPU of the benchmark thread.
     * @return BENCH_CPU, default 4.
     */
    inline int benchCpu ()
    {
        return envCpu ("BENCH_CPU", 4);
    }

    /**
     * @brief get the CPU of the background poster thread.
     * @return POSTER_CPU, default 7.
     */
    inline int posterCpu ()
    {
        return envCpu ("POSTER_CPU", 7);
    }

    /**
     * @brief pin the calling thread.
     * @param cpu CPU, ignored if negative.
     */
    inline void pinSelf (int cpu)
    {
        if (cpu < 0)
        {
            return;
        }
        cpu_set_t set;
        CPU_ZERO (&set);
        CPU_SET (cpu, &set);
        if (int err = pthread_setaffinity_np (pthread_self (), sizeof (set), &set))
        {
            fatal ("pthread_setaffinity_np", err);
        }
    }

    /**
     * @brief one-shot completion flag.
     */
    class Done final
    {
    public:
        /**
         * @brief create instance.
         */
        Done () = default;

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        Done (const Done& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        Done& operator= (const Done& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        Done (Done&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        Done& operator= (Done&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~Done () = default;

        /**
         * @brief clear the flag.
         */
        void reset () noexcept
        {
            _flag.store (0, std::memory_order_relaxed);
        }

        /**
         * @brief set the flag and wake the waiter.
         */
        void set () noexcept
        {
            _flag.store (1, std::memory_order_release);
            _flag.notify_one ();
        }

        /**
         * @brief wait for the flag.
         */
        void wait () noexcept
        {
            const auto deadline = std::chrono::steady_clock::now () + std::chrono::milliseconds (1);
            do
            {
                for (int i = 0; i < 64; ++i)
                {
                    if (_flag.load (std::memory_order_acquire))
                    {
                        return;
                    }
                    IO_BENCH_PAUSE ();
                }
            }
            while (std::chrono::steady_clock::now () < deadline);
            while (!_flag.load (std::memory_order_acquire))
            {
                _flag.wait (0, std::memory_order_acquire);
            }
        }

    private:
        /// completion flag.
        std::atomic<uint32_t> _flag{0};
    };

    /**
     * @brief pinned thread running an event loop.
     */
    class LoopThread final
    {
    public:
        /**
         * @brief create instance.
         */
        LoopThread () = default;

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        LoopThread (const LoopThread& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        LoopThread& operator= (const LoopThread& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        LoopThread (LoopThread&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        LoopThread& operator= (LoopThread&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~LoopThread ()
        {
            join ();
        }

        /**
         * @brief start the loop thread.
         * @param fn loop function.
         */
        template <typename Fn>
        void start (Fn&& fn)
        {
            pinSelf (benchCpu ());
            std::atomic<bool> ready{false};
            _thread = std::thread ([this, &ready, fn = std::forward<Fn> (fn)] () mutable {
                pinSelf (loopCpu ());
                _tid = gettid ();
                if (int err = pthread_getcpuclockid (pthread_self (), &_clock))
                {
                    fatal ("pthread_getcpuclockid", err);
                }
                ready.store (true, std::memory_order_release);
                fn ();
            });
            while (!ready.load (std::memory_order_acquire))
            {
                std::this_thread::yield ();
            }
        }

        /**
         * @brief wait for the loop thread to end.
         */
        void join ()
        {
            if (_thread.joinable ())
            {
                _thread.join ();
            }
        }

        /**
         * @brief get the CPU time of the loop thread.
         * @return CPU time in seconds.
         */
        double cpuSeconds () const noexcept
        {
            timespec ts{};
            clock_gettime (_clock, &ts);
            return static_cast<double> (ts.tv_sec) + static_cast<double> (ts.tv_nsec) * 1e-9;
        }

        /**
         * @brief get the kernel thread id of the loop thread.
         * @return thread id.
         */
        pid_t tid () const noexcept
        {
            return _tid;
        }

    private:
        /// loop thread.
        std::thread _thread;

        /// CPU clock of the loop thread.
        clockid_t _clock{};

        /// kernel thread id of the loop thread.
        pid_t _tid{};
    };
}

#endif
