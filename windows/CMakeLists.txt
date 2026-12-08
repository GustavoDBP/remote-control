cmake_minimum_required(VERSION 3.16)
project(RemoteControl LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
  message(FATAL_ERROR "Este programa é só para Windows (use MSVC ou MinGW).")
endif()

# Um único .exe: janela de configuração, serviço e auxiliares.
add_executable(RemoteControl WIN32
  src/main.cpp
  src/actions.cpp
  src/config.cpp
  src/crypto.cpp
  src/events.cpp
  src/gui.cpp
  src/helpers.cpp
  src/log.cpp
  src/server.cpp
  src/service.cpp
  src/session.cpp
  src/setup.cpp
  src/sysinfo.cpp
  src/util.cpp
  src/resources.rc
  third_party/qrcodegen.cpp
)

target_compile_definitions(RemoteControl PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 PSAPI_VERSION=2
)

target_link_libraries(RemoteControl PRIVATE
  ws2_32 wtsapi32 userenv advapi32 bcrypt crypt32 iphlpapi powrprof psapi
  shell32 ole32 oleaut32 comctl32 comdlg32 uuid
)

if(MSVC)
  target_compile_options(RemoteControl PRIVATE /W4 /utf-8 /EHsc /permissive-)
  # O manifesto vem do resources.rc.
  target_link_options(RemoteControl PRIVATE /MANIFEST:NO)
  # Executável sem dependência das DLLs do Visual C++.
  set_property(TARGET RemoteControl PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
else()
  target_compile_options(RemoteControl PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type)
  target_link_options(RemoteControl PRIVATE -static -static-libgcc -static-libstdc++)
endif()
