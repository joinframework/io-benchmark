add_library(alloc_stats OBJECT common/alloc.cpp)
target_include_directories(alloc_stats PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

add_subdirectory(performance)
