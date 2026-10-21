cmake_minimum_required(VERSION 3.16)
project(mini_redis VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# ASan + UBSan no build de teste. Desligar em medições de desempenho (fase 8).
# TSan vai num build separado: não combina com ASan.
option(MR_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(MR_ENABLE_TSAN "Enable ThreadSanitizer in a separate build" OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)

if(MR_ENABLE_SANITIZERS AND MR_ENABLE_TSAN)
    message(FATAL_ERROR "ASan e TSan nao podem ser ligados no mesmo build")
endif()

if(MR_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

if(MR_ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
endif()

find_package(Threads REQUIRED)

add_library(mini_redis_core
    src/common/status.c
    src/common/alloc.c
    src/common/log.c
    src/common/bytes.c
    src/core/value.c
    src/core/hashtable.c
    src/core/datastore.c
    src/commands/parser.c
    src/commands/executor.c
    src/network/network.c
    src/network/server.c
    src/persistence/snapshot.c
    src/config/config.c
)
target_include_directories(mini_redis_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(mini_redis_core PUBLIC Threads::Threads)

enable_testing()

add_executable(mini-redis-tests
    tests/main.c
    tests/test_foundation.c
    tests/test_hashtable.c
    tests/test_datastore.c
    tests/test_parser.c
    tests/test_concurrency.c
    tests/test_cache.c
    tests/test_types.c
    tests/test_snapshot.c
    tests/test_stats.c
    tests/test_admin.c
    tests/test_config.c
)
target_link_libraries(mini-redis-tests PRIVATE mini_redis_core)

add_executable(mini-redis-server src/main.c)
target_link_libraries(mini-redis-server PRIVATE mini_redis_core)

add_executable(mini-redis-cli client/main.c)
target_link_libraries(mini-redis-cli PRIVATE mini_redis_core)

add_executable(mini-redis-benchmark benchmark/main.c)
target_link_libraries(mini-redis-benchmark PRIVATE mini_redis_core)

add_test(NAME foundation COMMAND mini-redis-tests foundation)
add_test(NAME hashtable COMMAND mini-redis-tests hashtable)
add_test(NAME datastore COMMAND mini-redis-tests datastore)
add_test(NAME parser COMMAND mini-redis-tests parser)
add_test(NAME concurrency COMMAND mini-redis-tests concurrency)
add_test(NAME cache COMMAND mini-redis-tests cache)
add_test(NAME types COMMAND mini-redis-tests types)
add_test(NAME snapshot COMMAND mini-redis-tests snapshot)
add_test(NAME stats COMMAND mini-redis-tests stats)
add_test(NAME admin COMMAND mini-redis-tests admin)
add_test(NAME config COMMAND mini-redis-tests config)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(
        NAME integration_tcp
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/integration_tcp.py
                $<TARGET_FILE:mini-redis-server>
                $<TARGET_FILE:mini-redis-cli>
    )
    add_test(
        NAME integration_concurrency
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/integration_concurrency.py
                $<TARGET_FILE:mini-redis-server>
    )
    add_test(
        NAME integration_snapshot
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/integration_snapshot.py
                $<TARGET_FILE:mini-redis-server>
    )
    add_test(
        NAME integration_benchmark
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/integration_benchmark.py
                $<TARGET_FILE:mini-redis-server>
                $<TARGET_FILE:mini-redis-benchmark>
    )
    set_tests_properties(integration_tcp integration_concurrency integration_snapshot integration_benchmark PROPERTIES RUN_SERIAL TRUE)
else()
    message(STATUS "Python3 nao encontrado; testes de integracao desativados")
endif()
