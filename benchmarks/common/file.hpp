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

#ifndef IO_BENCH_FILE_HPP
#define IO_BENCH_FILE_HPP

// bench.
#include <common/loop.hpp>

// C++.
#include <cstdlib>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <cerrno>

// C.
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>

namespace bench
{
    /// size of the test file.
    inline constexpr uint64_t testFileSize = uint64_t (1) << 30;

    /// block size of the disk scenario.
    inline constexpr size_t blockSize = 4096;

    /**
     * @brief get the path of the test file.
     * @return IO_BENCH_FILE, or /var/tmp/io-benchmark.dat.
     */
    inline const char* testFilePath () noexcept
    {
        const char* path = std::getenv ("IO_BENCH_FILE");
        return path != nullptr && *path != '\0' ? path : "/var/tmp/io-benchmark.dat";
    }

    /**
     * @brief create the test file once, filled with data.
     * @param path file path.
     */
    inline void prepareTestFile (const char* path)
    {
        struct stat st{};
        if (::stat (path, &st) == 0 && static_cast<uint64_t> (st.st_size) == testFileSize)
        {
            return;
        }
        int fd = ::open (path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd == -1)
        {
            fatal ("open test file");
        }
        constexpr size_t chunk = size_t (1) << 20;
        auto data = std::make_unique<char[]> (chunk);
        for (size_t i = 0; i < chunk; ++i)
        {
            data[i] = static_cast<char> ('a' + i % 26);
        }
        for (uint64_t written = 0; written < testFileSize; written += chunk)
        {
            ssize_t n = ::write (fd, data.get (), chunk);
            if (n != static_cast<ssize_t> (chunk))
            {
                fatal ("write test file", n == -1 ? errno : EIO);
            }
        }
        if (::fsync (fd) == -1)
        {
            fatal ("fsync");
        }
        ::close (fd);
    }

    /**
     * @brief read the whole test file into the page cache.
     * @param path file path.
     */
    inline void preloadTestFile (const char* path)
    {
        int fd = ::open (path, O_RDONLY | O_CLOEXEC);
        if (fd == -1)
        {
            fatal ("open test file");
        }
        constexpr size_t chunk = size_t (1) << 20;
        auto data = std::make_unique<char[]> (chunk);
        for (;;)
        {
            ssize_t n = ::read (fd, data.get (), chunk);
            if (n == -1)
            {
                fatal ("read test file");
            }
            if (n == 0)
            {
                break;
            }
        }
        ::close (fd);
    }
}

#endif
