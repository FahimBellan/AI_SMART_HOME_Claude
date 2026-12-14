# Domi smart home system - host build (Domi Hub, CLI, simulator, unit tests).
# Device firmware is built with arduino-cli: see tools/domi.py and docs/09_Install_and_Test.md.
cmake_minimum_required(VERSION 3.16)
project(domi VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(DOMI_WITH_TLS "Build the hub with HTTPS client support (firmware download)" ON)
option(DOMI_SANITIZE "Build with address/undefined sanitizers (tests)" OFF)
option(DOMI_BUILD_TESTS "Build unit tests" ON)

set(WARN -Wall -Wextra -Wshadow -Wno-unused-parameter)
if(DOMI_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

# ---------------------------------------------------------------- shared C core
file(GLOB DOMICORE_SRC ${CMAKE_SOURCE_DIR}/common/src/*.c)
add_library(domicore STATIC ${DOMICORE_SRC})
target_include_directories(domicore PUBLIC ${CMAKE_SOURCE_DIR}/common/src)
target_compile_definitions(domicore PUBLIC DOMI_WITH_STRINGS)
target_compile_options(domicore PRIVATE ${WARN} -Wconversion -Wno-sign-conversion)

# ---------------------------------------------------------------- hub daemon
set(HUB_SRC
  main_unit/src/log.cpp
  main_unit/src/event_loop.cpp
  main_unit/src/config.cpp
  main_unit/src/transport.cpp
  main_unit/src/bus.cpp
  main_unit/src/model.cpp
  main_unit/src/faults.cpp
  main_unit/src/hub.cpp
  main_unit/src/engine.cpp
  main_unit/src/firmware.cpp
  main_unit/src/local_gpio.cpp
  main_unit/src/api.cpp)
add_library(domihub STATIC ${HUB_SRC})
target_include_directories(domihub PUBLIC main_unit/src third_party)
target_compile_definitions(domihub PUBLIC DOMI_HUB_VERSION="${PROJECT_VERSION}")
target_link_libraries(domihub PUBLIC domicore Threads::Threads)
target_compile_options(domihub PRIVATE ${WARN})
if(DOMI_WITH_TLS)
  find_package(OpenSSL)
  if(OpenSSL_FOUND)
    target_compile_definitions(domihub PUBLIC CPPHTTPLIB_OPENSSL_SUPPORT)
    target_link_libraries(domihub PUBLIC OpenSSL::SSL OpenSSL::Crypto)
  else()
    message(WARNING "OpenSSL not found: HTTPS firmware download disabled (apt install libssl-dev)")
  endif()
endif()

add_executable(domid main_unit/src/main.cpp)
target_link_libraries(domid PRIVATE domihub)

# ---------------------------------------------------------------- CLI
add_executable(domictl main_unit/cli/domictl.cpp)
target_include_directories(domictl PRIVATE third_party main_unit/src)
target_compile_definitions(domictl PRIVATE DOMI_HUB_VERSION="${PROJECT_VERSION}")
target_link_libraries(domictl PRIVATE Threads::Threads)

# ---------------------------------------------------------------- simulator
add_executable(domi-sim sim/domi_sim.c sim/sim_hal.c)
target_link_libraries(domi-sim PRIVATE domicore)
target_compile_options(domi-sim PRIVATE ${WARN})

# ---------------------------------------------------------------- tests
if(DOMI_BUILD_TESTS)
  enable_testing()
  add_executable(test_common tests/unit/test_common.c)
  target_link_libraries(test_common PRIVATE domicore)
  target_compile_options(test_common PRIVATE -Wno-unused-function)
  add_test(NAME common COMMAND test_common)

  add_executable(test_hub tests/unit/test_hub.cpp)
  target_link_libraries(test_hub PRIVATE domihub)
  add_test(NAME hub COMMAND test_hub)

  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND)
    add_test(NAME integration
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/integration/test_system.py
                     --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(integration PROPERTIES TIMEOUT 300)
  endif()
endif()

# ---------------------------------------------------------------- install (Raspberry Pi)
include(GNUInstallDirs)
install(TARGETS domid domictl RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY main_unit/web/ DESTINATION ${CMAKE_INSTALL_DATADIR}/domi/www)
install(FILES main_unit/systemd/domid.service DESTINATION lib/systemd/system)
install(FILES main_unit/config/domid.example.json DESTINATION ${CMAKE_INSTALL_DATADIR}/domi)
