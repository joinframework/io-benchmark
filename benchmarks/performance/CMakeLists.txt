# libevent caches CMAKE_RUNTIME_OUTPUT_DIRECTORY to <build>/bin: keep the binaries where run_bench.sh expects them.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})

# one executable per model, scenario and configuration: bench_<model>_<scenario>_<library>.
function(add_io_benches model library header)
    cmake_parse_arguments(ARG "" "" "ADAPTERS;LINK;DEFINITIONS" ${ARGN})
    set(adapters "")
    foreach(adapter ${ARG_ADAPTERS})
        string(APPEND adapters "X(${adapter}) ")
    endforeach()
    string(SUBSTRING ${model} 0 1 initial)
    string(TOUPPER ${initial} initial)
    string(SUBSTRING ${model} 1 -1 rest)
    foreach(scenario pingpong pump post)
        set(target bench_${model}_${scenario}_${library})
        add_executable(${target} bench_${scenario}.cpp $<TARGET_OBJECTS:alloc_stats>)
        target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/benchmarks)
        target_compile_definitions(${target} PRIVATE
            ADAPTER_HEADER="adapters/${model}/${header}"
            BENCH_MODEL=${model}
            BENCH_MODEL_NAME="${initial}${rest}"
            "BENCH_ADAPTERS=${adapters}"
            ${ARG_DEFINITIONS}
        )
        target_link_libraries(${target} PRIVATE benchmark::benchmark Threads::Threads ${ARG_LINK})
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endforeach()
endfunction()

# CPU the io_uring SQPOLL thread of Join is pinned to: a third physical core, apart from LOOP_CPU and BENCH_CPU.
set(SQPOLL_CPU 6 CACHE STRING "CPU of the Join io_uring SQPOLL thread")

# proactor model (completion): the library performs the I/O.
add_io_benches(proactor asio_epoll asio.hpp
    ADAPTERS AsioEpollAdapter
    LINK     Boost::asio
)
add_io_benches(proactor asio_io_uring asio.hpp
    ADAPTERS    AsioIoUringAdapter
    LINK        Boost::asio PkgConfig::LIBURING
    DEFINITIONS BOOST_ASIO_HAS_IO_URING BOOST_ASIO_DISABLE_EPOLL
)
add_io_benches(proactor join_epoll join.hpp
    ADAPTERS JoinEpollAdapter
    LINK     join::epoll
)
add_io_benches(proactor join_io_uring join.hpp
    ADAPTERS    JoinIoUringDefaultAdapter JoinIoUringHybridAdapter JoinIoUringSqpollAdapter
    LINK        join::io_uring
    DEFINITIONS SQPOLL_CPU=${SQPOLL_CPU}
)
add_io_benches(proactor libuv libuv.hpp
    ADAPTERS LibuvAdapter
    LINK     uv_a
)

# reactor model (readiness): the scenario performs the I/O. Asio has no public reactor: it only appears as a proactor.
add_io_benches(reactor join_epoll join.hpp
    ADAPTERS JoinReactorAdapter
    LINK     join::epoll
)
add_io_benches(reactor libev libev.hpp
    ADAPTERS LibevEpollAdapter LibevPollAdapter LibevIoUringAdapter
    LINK     libev::libev
)
add_io_benches(reactor libevent libevent.hpp
    ADAPTERS LibeventEpollAdapter LibeventPollAdapter
    LINK     event_core_static event_pthreads_static
)
add_io_benches(reactor libuv libuv.hpp
    ADAPTERS LibuvReactorAdapter
    LINK     uv_a
)

# ACE provides both models: ACE_Proactor (POSIX AIO on Linux) and ACE_Reactor (ACE_Dev_Poll_Reactor, epoll).
add_io_benches(proactor ace ace.hpp
    ADAPTERS AceProactorAdapter
    LINK     ace::ace
)
add_io_benches(reactor ace ace.hpp
    ADAPTERS AceReactorAdapter
    LINK     ace::ace
)
