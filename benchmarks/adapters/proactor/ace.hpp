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

#ifndef IO_BENCH_ADAPTERS_PROACTOR_ACE_HPP
#define IO_BENCH_ADAPTERS_PROACTOR_ACE_HPP

// bench.
#include <common/proactor_scenarios.hpp>

// Libraries.
#include <ace/Message_Block.h>
#include <ace/Time_Value.h>
#include <ace/Asynch_IO.h>
#include <ace/Init_ACE.h>
#include <ace/Proactor.h>

// C++.
#include <cstdint>
#include <atomic>
#include <memory>
#include <vector>

// C.
#include <unistd.h>

namespace bench
{
    /**
     * @brief ACE process initialization.
     */
    struct AceInit
    {
        /**
         * @brief create instance.
         */
        AceInit ()
        {
            static const int initialized = ACE::init ();
            static_cast<void> (initialized);
        }
    };

    /**
     * @brief ACE POSIX AIO proactor adapter, regular files only.
     */
    class AceProactorAdapter final
    {
    public:
        /// library and backend.
        static constexpr const char* name = "ace/posix_aio";

        /**
         * @brief posted task.
         */
        struct Task : TaskBase, ACE_Handler
        {
            /**
             * @brief run the task.
             * @param tv expiry time.
             * @param act asynchronous completion token.
             */
            void handle_time_out ([[maybe_unused]] const ACE_Time_Value& tv, [[maybe_unused]] const void* act) override
            {
                fn (this);
            }
        };

        /**
         * @brief adopted regular file.
         */
        struct File : ACE_Handler
        {
            AceProactorAdapter* owner = nullptr; /**< owning adapter. */
            int fd = -1;                         /**< file descriptor. */
            ACE_Asynch_Read_File reader;         /**< ACE file reader. */
            ACE_Message_Block mb;                /**< read buffer. */
            IoCallback cb = nullptr;             /**< read callback. */
            void* ctx = nullptr;                 /**< read callback context. */

            /**
             * @brief report a read completion.
             * @param result read result.
             */
            void handle_read_file (const ACE_Asynch_Read_File::Result& result) override
            {
                if (owner->_stopping.load (std::memory_order_relaxed))
                {
                    return;
                }
                cb (ctx, result.success () ? static_cast<ssize_t> (result.bytes_transferred ())
                                           : -static_cast<ssize_t> (result.error ()));
            }
        };

        /**
         * @brief create instance.
         */
        AceProactorAdapter ()
        {
            _thread.start ([this] {
                _proactor.proactor_run_event_loop ();
            });
        }

        /**
         * @brief copy constructor.
         * @param other other object to copy.
         */
        AceProactorAdapter (const AceProactorAdapter& other) = delete;

        /**
         * @brief copy assignment operator.
         * @param other other object to copy.
         * @return current object.
         */
        AceProactorAdapter& operator= (const AceProactorAdapter& other) = delete;

        /**
         * @brief move constructor.
         * @param other other object to move.
         */
        AceProactorAdapter (AceProactorAdapter&& other) = delete;

        /**
         * @brief move assignment operator.
         * @param other other object to move.
         * @return current object.
         */
        AceProactorAdapter& operator= (AceProactorAdapter&& other) = delete;

        /**
         * @brief destroy instance.
         */
        ~AceProactorAdapter ()
        {
            _stopping.store (true, std::memory_order_relaxed);
            _proactor.proactor_end_event_loop ();
            _thread.join ();
            for (auto& file : _files)
            {
                ::close (file->fd);
            }
            _files.clear ();
        }

        /**
         * @brief get the loop thread.
         * @return loop thread.
         */
        const LoopThread& thread () const noexcept
        {
            return _thread;
        }

        /**
         * @brief run a task on the loop.
         * @param task task.
         * @return true if posted.
         */
        bool post (Task& task)
        {
            return _proactor.schedule_timer (task, nullptr, ACE_Time_Value::zero) != -1;
        }

        /**
         * @brief adopt a regular file.
         * @param fd file descriptor, closed by the adapter.
         * @return file.
         */
        File* file (int fd)
        {
            auto file = std::make_unique<File> ();
            file->owner = this;
            file->fd = fd;
            if (file->reader.open (*file, fd, nullptr, &_proactor) != 0)
            {
                fatal ("ace asynch open");
            }
            _files.push_back (std::move (file));
            return _files.back ().get ();
        }

        /**
         * @brief read a file at an offset.
         * @param f file.
         * @param data destination buffer.
         * @param size bytes to read.
         * @param offset file offset.
         * @param cb read callback.
         * @param ctx callback context.
         */
        void read (File* f, char* data, size_t size, uint64_t offset, IoCallback cb, void* ctx)
        {
            f->cb = cb;
            f->ctx = ctx;
            f->mb.base (data, size, ACE_Message_Block::DONT_DELETE);
            f->mb.reset ();
            if (f->reader.read (f->mb, size, static_cast<unsigned long> (offset & 0xffffffff),
                                static_cast<unsigned long> (offset >> 32)) == -1)
            {
                fatal ("ace read");
            }
        }

        /**
         * @brief submit the queued operations.
         */
        void flush () noexcept
        {
        }

    private:
        /// ACE process initialization.
        AceInit _init;

        /// event loop.
        ACE_Proactor _proactor;

        /// completions dropped.
        std::atomic<bool> _stopping{false};

        /// files.
        std::vector<std::unique_ptr<File>> _files;

        /// loop thread.
        LoopThread _thread;
    };
}

#endif
