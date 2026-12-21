# Teams-to-HDMIOutput-Tool - offers the HDMI outputs of a PC to Microsoft Teams as video hardware outputs
# Copyright (c) 2026 Reto Haberthuer
cmake_minimum_required(VERSION 3.21)
project(TeamsToHdmiOutputTool VERSION 0.5.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
if(NOT WIN32)
  message(FATAL_ERROR "Teams-to-HDMIOutput-Tool is a Windows program")
endif()

option(THDMI_BUILD_TESTS "Build tests" ON)

# ------------------------------------------------------------------ virtual device (COM DLL loaded by Teams)
# No Qt, static C runtime: the DLL runs inside the Teams process and must not depend on anything there.
add_library(TeamsHdmiOutputDevice SHARED
  src/device/Device.cpp src/device/Device.h
  src/device/Log.cpp src/device/Log.h
  src/device/dllmain.cpp
  src/device/Chain.cpp src/device/Chain.h
  src/device/DeckLinkNames.h
  src/common/SharedProtocol.h
  third_party/decklink/DeckLinkAPI_i.c
  src/device/device.def
)
configure_file(resources/dll.rc.in ${CMAKE_CURRENT_BINARY_DIR}/dll.rc @ONLY)
target_sources(TeamsHdmiOutputDevice PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/dll.rc)
target_include_directories(TeamsHdmiOutputDevice PRIVATE third_party/decklink)
target_compile_definitions(TeamsHdmiOutputDevice PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(TeamsHdmiOutputDevice PRIVATE ole32 oleaut32 uuid shell32 advapi32)
set_target_properties(TeamsHdmiOutputDevice PROPERTIES PREFIX "") # MinGW would add "lib"
if(MSVC)
  set_property(TARGET TeamsHdmiOutputDevice PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_compile_options(TeamsHdmiOutputDevice PRIVATE /W3 /utf-8)
else()
  target_compile_options(TeamsHdmiOutputDevice PRIVATE -Wall -O2)
  target_link_options(TeamsHdmiOutputDevice PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# ------------------------------------------------------------------ program (Qt 6, LGPL modules, dynamic)
find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Network LinguistTools)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(OUTPUT_SOURCES
  src/app/output/Convert.cpp src/app/output/Convert.h
  src/app/output/Displays.cpp src/app/output/Displays.h
  src/app/output/AudioOutput.cpp src/app/output/AudioOutput.h
  src/app/output/OutputEngine.cpp src/app/output/OutputEngine.h src/app/output/Shader.h
  src/app/output/DeviceSetup.cpp src/app/output/DeviceSetup.h
  src/app/output/ResourceMonitor.cpp src/app/output/ResourceMonitor.h src/app/output/PictureArea.h
  src/app/output/AudioSource.h src/app/output/Ndi.cpp src/app/output/Ndi.h
)
set(APP_SOURCES
  src/app/main.cpp
  src/app/ui/MainWindow.cpp src/app/ui/MainWindow.h
  src/app/ui/SettingsDialog.cpp src/app/ui/SettingsDialog.h
  src/app/ui/Language.cpp src/app/ui/Language.h
  src/app/ui/Updater.cpp src/app/ui/Updater.h
  src/app/ui/UpdateDialog.cpp src/app/ui/UpdateDialog.h
  src/app/api/ApiServer.cpp src/app/api/ApiServer.h
  resources/app.qrc
)
configure_file(resources/app.rc.in ${CMAKE_CURRENT_BINARY_DIR}/app.rc @ONLY)
list(APPEND APP_SOURCES ${CMAKE_CURRENT_BINARY_DIR}/app.rc)

add_executable(TeamsToHdmiOutputTool ${APP_SOURCES} ${OUTPUT_SOURCES})
target_link_libraries(TeamsToHdmiOutputTool PRIVATE Qt6::Widgets Qt6::Network d3d11 dxgi d3dcompiler ole32 shell32
                      advapi32 gdi32 user32 ksuser avrt pdh psapi) # ksuser: KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, avrt: MMCSS, pdh: GPU counters
target_compile_definitions(TeamsToHdmiOutputTool PRIVATE THDMI_VERSION="${PROJECT_VERSION}" UNICODE _UNICODE NOMINMAX)
# NDI SDK headers only (MIT); the NDI Runtime is loaded at run time if installed
target_include_directories(TeamsToHdmiOutputTool PRIVATE third_party/ndi)
set_target_properties(TeamsToHdmiOutputTool PROPERTIES OUTPUT_NAME "Teams-to-HDMIOutput-Tool" WIN32_EXECUTABLE ON)
if(MSVC)
  target_compile_options(TeamsToHdmiOutputTool PRIVATE /W3 /utf-8)
else()
  target_compile_options(TeamsToHdmiOutputTool PRIVATE -Wall -O2)
endif()

qt_add_translations(TeamsToHdmiOutputTool
  TS_FILES translations/teamshdmioutput_de.ts
  SOURCES ${APP_SOURCES} ${OUTPUT_SOURCES}
  RESOURCE_PREFIX /i18n
  LUPDATE_OPTIONS -no-obsolete)

install(TARGETS TeamsToHdmiOutputTool TeamsHdmiOutputDevice RUNTIME DESTINATION . LIBRARY DESTINATION .)
install(FILES LICENSE.txt THIRD_PARTY_NOTICES.txt DESTINATION .)
set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION .)
set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
include(InstallRequiredSystemLibraries)

# ------------------------------------------------------------------ tests
if(THDMI_BUILD_TESTS)
  enable_testing()
  add_executable(thdmi_tests tests/test_device.cpp src/app/output/Convert.cpp third_party/decklink/DeckLinkAPI_i.c)
  target_include_directories(thdmi_tests PRIVATE third_party/decklink)
  target_compile_definitions(thdmi_tests PRIVATE UNICODE _UNICODE NOMINMAX)
  target_link_libraries(thdmi_tests PRIVATE ole32 oleaut32 uuid d3d11 d3dcompiler)
  if(MSVC)
    target_compile_options(thdmi_tests PRIVATE /utf-8)
  endif()
  add_dependencies(thdmi_tests TeamsHdmiOutputDevice)
  # loads the DLL directly (no registration needed) and plays a short clip through it
  add_test(NAME virtual_device COMMAND thdmi_tests $<TARGET_FILE:TeamsHdmiOutputDevice>)

  # REST API: real HTTP requests on a free port of 127.0.0.1, no window
  add_executable(thdmi_api_tests tests/test_api.cpp src/app/api/ApiServer.cpp src/app/api/ApiServer.h)
  target_link_libraries(thdmi_api_tests PRIVATE Qt6::Core Qt6::Network)
  set_target_properties(thdmi_api_tests PROPERTIES WIN32_EXECUTABLE OFF)
  add_test(NAME rest_api COMMAND thdmi_api_tests)
  # Qt DLLs are found through PATH (build.ps1 puts the Qt bin folder on it)
  set_tests_properties(rest_api PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

  # resource measurement (CPU, RAM, GPU counters of Windows), no window
  add_executable(thdmi_resource_tests tests/test_resources.cpp src/app/output/ResourceMonitor.cpp)
  target_compile_definitions(thdmi_resource_tests PRIVATE UNICODE _UNICODE NOMINMAX)
  target_link_libraries(thdmi_resource_tests PRIVATE dxgi pdh psapi)
  add_test(NAME resources COMMAND thdmi_resource_tests)
  set_tests_properties(resources PROPERTIES TIMEOUT 30)

  # NDI: loader without runtime, source names; loopback measurement only with THDMI_NDI_LOOPBACK=1
  add_executable(thdmi_ndi_tests tests/test_ndi.cpp src/app/output/Ndi.cpp)
  target_include_directories(thdmi_ndi_tests PRIVATE third_party/ndi)
  target_compile_definitions(thdmi_ndi_tests PRIVATE UNICODE _UNICODE NOMINMAX)
  add_test(NAME ndi COMMAND thdmi_ndi_tests)
  set_tests_properties(ndi PROPERTIES TIMEOUT 60)
endif()
