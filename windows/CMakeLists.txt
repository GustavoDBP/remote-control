cmake_minimum_required(VERSION 3.16)
project(RemoteControl LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
  message(FATAL_ERROR "Este programa é só para Windows (use MSVC ou MinGW).")
endif()

add_executable(rcservice
  src/main.cpp
  src/actions.cpp
  src/config.cpp
  src/crypto.cpp
  src/events.cpp
  src/helpers.cpp
  src/log.cpp
  src/server.cpp
  src/service.cpp
  src/session.cpp
  src/sysinfo.cpp
  src/util.cpp
)

target_compile_definitions(rcservice PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 PSAPI_VERSION=2
)

target_link_libraries(rcservice PRIVATE
  ws2_32 wtsapi32 userenv advapi32 bcrypt crypt32 iphlpapi powrprof psapi shell32 ole32
)

if(MSVC)
  target_compile_options(rcservice PRIVATE /W4 /utf-8 /EHsc /permissive-)
  # Executável sem dependência das DLLs do Visual C++.
  set_property(TARGET rcservice PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_compile_options(rcservice PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type)
  target_link_options(rcservice PRIVATE -static -static-libgcc -static-libstdc++)
endif()
