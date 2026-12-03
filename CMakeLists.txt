cmake_minimum_required(VERSION 3.22)
project(PocketKeysV3 VERSION 3.0.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# core/ is plain C++17 with no JUCE dependency: the app (Android, desktop) and the VST include it.
add_library(pk_core INTERFACE)
target_include_directories(pk_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/core)

add_executable(PKFxTest tests/FxTest.cpp)
target_link_libraries(PKFxTest PRIVATE pk_core)
if(NOT MSVC)
  target_compile_options(PKFxTest PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

enable_testing()
add_test(NAME fx COMMAND PKFxTest ${CMAKE_CURRENT_SOURCE_DIR}/tests/out)

# Desktop build of the app (same Main.cpp as Android) for fast iteration on the Mac/PC.
# Android itself is built from app/PocketKeys.jucer -> app/Builds/Android (JUCE's CMake has no Android support).
option(PK_BUILD_APP "Build the desktop app (needs third_party/JUCE)" ON)
if(PK_BUILD_APP AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE/CMakeLists.txt)
  add_subdirectory(third_party/JUCE EXCLUDE_FROM_ALL)
  juce_add_gui_app(PocketKeysApp PRODUCT_NAME "PocketKeys" COMPANY_NAME "PocketKeys" BUNDLE_ID com.pocketkeys.midi VERSION 3.0.0)
  juce_generate_juce_header(PocketKeysApp)
  target_sources(PocketKeysApp PRIVATE app/Source/Main.cpp app/Source/engine/SampleBank.cpp app/Source/engine/SamplerEngine.cpp)
  juce_add_binary_data(PkAppData SOURCES app/Resources/pocketkeys.pkbank)
  set_target_properties(PkAppData PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_compile_definitions(PocketKeysApp PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_MP3AUDIOFORMAT=1 JUCE_APPLICATION_NAME_STRING="PocketKeys" JUCE_APPLICATION_VERSION_STRING="3.0.0")
  target_link_libraries(PocketKeysApp PRIVATE pk_core PkAppData juce::juce_audio_formats juce::juce_dsp juce::juce_audio_utils juce::juce_gui_basics
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
endif()
