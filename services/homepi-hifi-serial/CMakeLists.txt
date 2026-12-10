cmake_minimum_required(VERSION 3.16)
project(homepi-hifi-serial VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(UDEV REQUIRED libudev)
find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

set(HOMEPI_LOGGING_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../core/logging/cpp")
set(HOMEPI_EVENTS_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../core/events/cpp")

add_subdirectory(${HOMEPI_EVENTS_CPP} ${CMAKE_BINARY_DIR}/homepi_core_events)

add_executable(homepi-hifi-serial
  src/main.cpp
  src/config-loader.cpp
  src/serial-path-resolver.cpp
  src/serial-port.cpp
  src/command-queue.cpp
  src/command-dispatcher.cpp
  src/events-command-subscriber.cpp
  src/protocol-encoder.cpp
  src/protocol-parser.cpp
  src/state-repository.cpp
  src/sync-engine.cpp
  src/event-publisher.cpp
  src/service-health-emitter.cpp
  src/unix-api-server.cpp
  src/serial-link-monitor.cpp
)

target_include_directories(homepi-hifi-serial PRIVATE
  include
  ${HOMEPI_LOGGING_CPP}/include
  ${HOMEPI_EVENTS_CPP}/include
  ${UDEV_INCLUDE_DIRS}
)

target_link_libraries(homepi-hifi-serial PRIVATE
  homepi_core_events
  ${UDEV_LIBRARIES}
  SQLite::SQLite3
  Threads::Threads
)

target_compile_options(homepi-hifi-serial PRIVATE -Wall -Wextra -Wpedantic)

install(TARGETS homepi-hifi-serial RUNTIME DESTINATION bin)

enable_testing()
add_executable(homepi-hifi-serial-protocol-test
  tests/protocol-test.cpp
  src/protocol-encoder.cpp
  src/protocol-parser.cpp
)
target_include_directories(homepi-hifi-serial-protocol-test PRIVATE include)
target_compile_options(homepi-hifi-serial-protocol-test PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME protocol COMMAND homepi-hifi-serial-protocol-test)

set(HOMEPI_RUNTIME_CPP "${CMAKE_CURRENT_SOURCE_DIR}/../../core/runtime/cpp")
add_executable(homepi-hifi-recovery-budget-test tests/recovery-budget-test.cpp)
target_include_directories(homepi-hifi-recovery-budget-test PRIVATE
  ${HOMEPI_RUNTIME_CPP}/include
)
add_test(NAME recovery-budget COMMAND homepi-hifi-recovery-budget-test)

add_executable(homepi-hifi-serial-link-gate-test
  tests/serial-link-gate-test.cpp
)
target_include_directories(homepi-hifi-serial-link-gate-test PRIVATE include)
add_test(NAME serial-link-gate COMMAND homepi-hifi-serial-link-gate-test)
