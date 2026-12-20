include(FetchContent)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    googlebenchmark
    GIT_REPOSITORY https://github.com/google/benchmark.git
    GIT_TAG        v1.10.0
    GIT_SHALLOW    TRUE
)
set(BENCHMARK_ENABLE_TESTING     OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_GTEST_TESTS OFF CACHE BOOL "" FORCE)
set(BENCHMARK_ENABLE_INSTALL     OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googlebenchmark)

# Join: the backend is chosen at compile time (JOIN_HAS_IO_URING), so the core is built twice.
# Point FETCHCONTENT_SOURCE_DIR_JOIN to a local checkout to benchmark uncommitted work.
FetchContent_Declare(
    join
    GIT_REPOSITORY https://github.com/joinframework/join.git
    GIT_TAG        main
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none
)
FetchContent_MakeAvailable(join)
file(STRINGS ${join_SOURCE_DIR}/VERSION JOIN_VERSION LIMIT_COUNT 1)
string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)" _ "${JOIN_VERSION}")
set(JOIN_VERSION_MAJOR ${CMAKE_MATCH_1})
set(JOIN_VERSION_MINOR ${CMAKE_MATCH_2})
set(JOIN_VERSION_PATCH ${CMAKE_MATCH_3})
set(JOIN_GENERATED_DIR ${CMAKE_BINARY_DIR}/join_generated)
configure_file(${join_SOURCE_DIR}/version.hpp.in ${JOIN_GENERATED_DIR}/join/version.hpp)
foreach(backend epoll io_uring)
    add_library(join_core_${backend} STATIC
        ${join_SOURCE_DIR}/core/src/error.cpp
        ${join_SOURCE_DIR}/core/src/reactor.cpp
        ${join_SOURCE_DIR}/core/src/io_operation.cpp
        ${join_SOURCE_DIR}/core/src/mutex.cpp
        ${join_SOURCE_DIR}/core/src/condition.cpp
        ${join_SOURCE_DIR}/core/src/semaphore.cpp
        ${join_SOURCE_DIR}/core/src/thread.cpp
        ${join_SOURCE_DIR}/core/src/thread_pool.cpp
        ${join_SOURCE_DIR}/core/src/mac_address.cpp
        ${join_SOURCE_DIR}/core/src/ip_address.cpp
        ${join_SOURCE_DIR}/core/src/cpu.cpp
        ${join_SOURCE_DIR}/core/src/file.cpp
    )
    target_include_directories(join_core_${backend}
        PUBLIC  ${JOIN_GENERATED_DIR} ${join_SOURCE_DIR}/core/include
        PRIVATE ${join_SOURCE_DIR}/core/src
    )
    target_compile_features(join_core_${backend} PUBLIC cxx_std_20)
    target_link_libraries(join_core_${backend} PUBLIC Threads::Threads)
endforeach()
target_compile_definitions(join_core_io_uring PUBLIC JOIN_HAS_IO_URING)
target_link_libraries(join_core_io_uring PUBLIC PkgConfig::LIBURING)
add_library(join::epoll ALIAS join_core_epoll)
add_library(join::io_uring ALIAS join_core_io_uring)

# Boost.Asio is header-only; the io_uring backend is selected by compile definitions on the adapter.
FetchContent_Declare(
    Boost
    URL https://github.com/boostorg/boost/releases/download/boost-1.92.0/boost-1.92.0-cmake.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(BOOST_INCLUDE_LIBRARIES asio)
set(BOOST_ENABLE_CMAKE      ON)
FetchContent_MakeAvailable(Boost)

FetchContent_Declare(
    libuv
    GIT_REPOSITORY https://github.com/libuv/libuv.git
    GIT_TAG        v1.53.0
    GIT_SHALLOW    TRUE
)
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_TESTS  OFF CACHE BOOL "" FORCE)
set(LIBUV_BUILD_BENCH  OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(libuv)

# libevent 2.1.13 declares cmake_minimum_required < 3.5, which CMake 4 rejects.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_Declare(
    libevent
    GIT_REPOSITORY https://github.com/libevent/libevent.git
    GIT_TAG        release-2.1.13-stable
    GIT_SHALLOW    TRUE
)
set(EVENT__LIBRARY_TYPE      STATIC CACHE STRING "" FORCE)
set(EVENT__DISABLE_OPENSSL   ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_MBEDTLS   ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_TESTS     ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_REGRESS   ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_SAMPLES   ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_BENCHMARK ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_DEBUG_MODE ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(libevent)

# libev ships no CMake build: compile ev.c standalone with every Linux backend enabled.
FetchContent_Declare(
    libev
    URL https://dist.schmorp.de/libev/Attic/libev-4.33.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(libev)
add_library(libev STATIC ${libev_SOURCE_DIR}/ev.c)
add_library(libev::libev ALIAS libev)
target_include_directories(libev SYSTEM PUBLIC ${libev_SOURCE_DIR})
target_compile_definitions(libev
    PUBLIC  EV_STANDALONE=1 EV_MULTIPLICITY=1
    PRIVATE EV_USE_EPOLL=1 EV_USE_POLL=1 EV_USE_SELECT=1 EV_USE_LINUXAIO=1 EV_USE_IOURING=1
            EV_USE_EVENTFD=1 EV_USE_SIGNALFD=1 EV_USE_TIMERFD=1 EV_USE_MONOTONIC=1 EV_USE_REALTIME=0
            EV_USE_NANOSLEEP=1 EV_USE_INOTIFY=0 EV_USE_4HEAP=1 EV_USE_FLOOR=1
            HAVE_SYS_SELECT_H=1 HAVE_CLOCK_SYSCALL=1 HAVE_KERNEL_RWF_T=1 HAVE_LINUX_AIO_ABI_H=1
            HAVE_LINUX_FS_H=1
)
target_compile_options(libev PRIVATE -w)
target_link_libraries(libev PUBLIC m)

# ACE ships its own GNU makefiles: build the static library of ace/ only, with the Linux configuration and the same
# -march=native as the other libraries.
FetchContent_Declare(
    ace
    URL      https://github.com/DOCGroup/ACE_TAO/releases/download/ACE%2BTAO-8_0_6/ACE-8.0.6.tar.bz2
    URL_HASH MD5=67bf9886caecae52f689c3a59fa8f945
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(ace)
set(ACE_ROOT ${ace_SOURCE_DIR})
file(WRITE ${ACE_ROOT}/ace/config.h "#include \"ace/config-linux.h\"\n")
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(ACE_DEBUG 1)
    set(ACE_OPTIMIZE 0)
else()
    set(ACE_DEBUG 0)
    set(ACE_OPTIMIZE 1)
endif()
file(CONFIGURE OUTPUT ${ACE_ROOT}/include/makeinclude/platform_macros.GNU
    CONTENT "static_libs_only = 1\nshared_libs = 0\ndebug = @ACE_DEBUG@\noptimize = @ACE_OPTIMIZE@\ninline = 1\nthreads = 1\ninclude $(ACE_ROOT)/include/makeinclude/platform_linux.GNU\nCCFLAGS += -march=native -w\n"
    @ONLY)
include(ProcessorCount)
ProcessorCount(ACE_JOBS)
add_custom_command(
    OUTPUT  ${ACE_ROOT}/lib/libACE.a
    COMMAND ${CMAKE_COMMAND} -E env ACE_ROOT=${ACE_ROOT} make -C ${ACE_ROOT}/ace realclean
    COMMAND ${CMAKE_COMMAND} -E env ACE_ROOT=${ACE_ROOT} make -C ${ACE_ROOT}/ace -j${ACE_JOBS}
    DEPENDS ${ACE_ROOT}/include/makeinclude/platform_macros.GNU
    COMMENT "Building ACE"
    VERBATIM
)
add_custom_target(ace_build DEPENDS ${ACE_ROOT}/lib/libACE.a)
add_library(ace::ace STATIC IMPORTED GLOBAL)
set_target_properties(ace::ace PROPERTIES
    IMPORTED_LOCATION                    ${ACE_ROOT}/lib/libACE.a
    INTERFACE_INCLUDE_DIRECTORIES        ${ACE_ROOT}
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES ${ACE_ROOT}
    INTERFACE_LINK_LIBRARIES             "Threads::Threads;rt;dl"
)
add_dependencies(ace::ace ace_build)
