cmake_minimum_required(VERSION 3.25)
project(httpd LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(HTTPD_BUILD_TESTS "Build unit tests (GoogleTest)" ON)
option(HTTPD_BUILD_SPIKES "Build one-off spike programs in spikes/" ON)
option(HTTPD_BUILD_FUZZ "Build the parser fuzz target (fuzz/)" OFF)
option(HTTPD_BUILD_BENCH "Build microbenchmarks (needs Google Benchmark; use Release)" OFF)
option(HTTPD_SANITIZE_THREAD "Use TSan instead of ASan+UBSan in Debug" OFF)

# --- Warningi i sanitizery (wspólne dla wszystkich targetów) -----------------
add_library(httpd_build_flags INTERFACE)
target_compile_options(httpd_build_flags INTERFACE -Wall -Wextra -Wpedantic)

if(HTTPD_SANITIZE_THREAD)
    set(_httpd_san "-fsanitize=thread")
else()
    set(_httpd_san "-fsanitize=address,undefined")
endif()
target_compile_options(httpd_build_flags INTERFACE
        $<$<CONFIG:Debug>:${_httpd_san}>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>)
target_link_options(httpd_build_flags INTERFACE $<$<CONFIG:Debug>:${_httpd_san}>)

# --- pipe2: nie jest POSIX; bez niego Waker robi pipe + fcntl ------------------
include(CheckCXXSymbolExists)
check_cxx_symbol_exists(pipe2 "unistd.h" HTTPD_HAVE_PIPE2)

# --- epoll: natywny na Linuksie, epoll-shim na macOS ------------------------
# Target epoll-shim::epoll-shim pochodzi z configu instalowanego przez Homebrew
# (pkg-config nie jest wymagany).
add_library(httpd_epoll INTERFACE)
if(APPLE)
    find_package(epoll-shim CONFIG REQUIRED)
    get_target_property(_epoll_inc epoll-shim::epoll-shim INTERFACE_INCLUDE_DIRECTORIES)
    # SYSTEM: warningi z nagłówków epoll-shim nie zaśmiecają builda.
    target_include_directories(httpd_epoll SYSTEM INTERFACE ${_epoll_inc})
    target_link_libraries(httpd_epoll INTERFACE epoll-shim::epoll-shim)
endif()

# --- Biblioteka rdzeniowa (wszystko poza main) ------------------------------
add_library(httpd_core STATIC
        src/poller.cpp
        src/waker.cpp
        src/task_queue.cpp
        src/thread_pool.cpp
        src/http_parser.cpp
        src/connection.cpp
        src/worker.cpp
        src/server.cpp)
target_include_directories(httpd_core PUBLIC include)
if(HTTPD_HAVE_PIPE2)
    target_compile_definitions(httpd_core PRIVATE HTTPD_HAVE_PIPE2)
endif()
target_link_libraries(httpd_core PUBLIC httpd_epoll PRIVATE httpd_build_flags)
find_package(Threads REQUIRED)
target_link_libraries(httpd_core PUBLIC Threads::Threads)

# --- Serwer -----------------------------------------------------------------
add_executable(httpd src/main.cpp)
target_link_libraries(httpd PRIVATE httpd_core httpd_build_flags)

# --- Testy ------------------------------------------------------------------
if(HTTPD_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# --- Spike'i (jednorazowe sondy zachowania platformy, nie część serwera) -----
if(HTTPD_BUILD_SPIKES)
    add_executable(epoll_spike spikes/epoll_spike.cpp)
    target_link_libraries(epoll_spike PRIVATE httpd_epoll httpd_build_flags)
endif()

# --- Fuzzing i mikrobenchmarki (domyślnie wyłączone) ---------------------------
if(HTTPD_BUILD_FUZZ)
    enable_testing()
    add_subdirectory(fuzz)
endif()
if(HTTPD_BUILD_BENCH)
    add_subdirectory(bench)
endif()
