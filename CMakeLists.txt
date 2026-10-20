cmake_minimum_required(VERSION 3.16)
project(mini_redis VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# ASan + UBSan no build de teste. Desligar em medições de desempenho (fase 8).
option(MR_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)

if(MR_ENABLE_SANITIZERS)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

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
)
target_include_directories(mini_redis_core
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
)

enable_testing()

add_executable(mini-redis-tests
    tests/main.c
    tests/test_foundation.c
    tests/test_hashtable.c
    tests/test_datastore.c
    tests/test_parser.c
)
target_link_libraries(mini-redis-tests PRIVATE mini_redis_core)

add_executable(mini-redis-server src/main.c)
target_link_libraries(mini-redis-server PRIVATE mini_redis_core)

add_executable(mini-redis-cli client/main.c)
target_link_libraries(mini-redis-cli PRIVATE mini_redis_core)

add_test(NAME foundation COMMAND mini-redis-tests foundation)
add_test(NAME hashtable COMMAND mini-redis-tests hashtable)
add_test(NAME datastore COMMAND mini-redis-tests datastore)
add_test(NAME parser COMMAND mini-redis-tests parser)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(
        NAME integration_tcp
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/tests/integration_tcp.py
                $<TARGET_FILE:mini-redis-server>
                $<TARGET_FILE:mini-redis-cli>
    )
else()
    message(STATUS "Python3 nao encontrado; teste integration_tcp desativado")
endif()
