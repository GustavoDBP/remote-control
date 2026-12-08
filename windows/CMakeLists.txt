cmake_minimum_required(VERSION 3.16)
project(RemoteControl LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)

# Versão do programa. O CI passa -DRC_VERSION=1.2.<número do build>.
set(RC_VERSION "1.2.0" CACHE STRING "Versão do Remote Control")
string(REPLACE "." ";" _rc_parts "${RC_VERSION}")
list(GET _rc_parts 0 RC_VERSION_MAJOR)
list(GET _rc_parts 1 RC_VERSION_MINOR)
list(GET _rc_parts 2 RC_VERSION_PATCH)
configure_file(src/version_gen.h.in "${CMAKE_CURRENT_BINARY_DIR}/version_gen.h" @ONLY)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
  message(FATAL_ERROR "Este programa é só para Windows (use MSVC ou MinGW).")
endif()

# Módulo da tela de login (credential provider). Vai dentro do .exe e é extraído na instalação.
add_library(RemoteControlCP SHARED cp/provider.cpp cp/provider.def)
set_target_properties(RemoteControlCP PROPERTIES PREFIX "")
target_compile_definitions(RemoteControlCP PRIVATE UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(RemoteControlCP PRIVATE secur32 advapi32 ole32 uuid)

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
  src/updater.cpp
  src/users.cpp
  src/logonbridge.cpp
  src/util.cpp
  src/resources.rc
  third_party/qrcodegen.cpp
)

# Recurso 300 = RemoteControlCP.dll.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/cpdll_$<CONFIG>.rc"
     CONTENT "300 RCDATA \"$<TARGET_FILE:RemoteControlCP>\"\n")
target_sources(RemoteControl PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cpdll_$<CONFIG>.rc")
add_dependencies(RemoteControl RemoteControlCP)

target_include_directories(RemoteControl PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" src)

target_compile_definitions(RemoteControl PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00 WINVER=0x0A00 PSAPI_VERSION=2
)

target_link_libraries(RemoteControl PRIVATE
  ws2_32 wtsapi32 userenv advapi32 bcrypt crypt32 iphlpapi powrprof psapi
  shell32 ole32 oleaut32 comctl32 comdlg32 uuid winhttp netapi32
)

if(MSVC)
  target_compile_options(RemoteControl PRIVATE /W4 /utf-8 /EHsc /permissive-)
  # O manifesto vem do resources.rc.
  target_link_options(RemoteControl PRIVATE /MANIFEST:NO)
  # Executável sem dependência das DLLs do Visual C++.
  set_property(TARGET RemoteControl RemoteControlCP PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_options(RemoteControlCP PRIVATE /W4 /utf-8 /EHsc)
else()
  target_compile_options(RemoteControlCP PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type)
  target_link_options(RemoteControlCP PRIVATE -static -static-libgcc -static-libstdc++)
  target_compile_options(RemoteControl PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type)
  target_link_options(RemoteControl PRIVATE -static -static-libgcc -static-libstdc++)
endif()
