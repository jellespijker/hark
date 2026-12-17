cmake_minimum_required(VERSION 3.21)
project(hark LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Test)
# openWakeWord's models run on onnxruntime, which Arch packages with a
# pkg-config file.
find_package(PkgConfig REQUIRED)
pkg_check_modules(ONNXRUNTIME REQUIRED IMPORTED_TARGET libonnxruntime)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB hark_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM hark_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(hark_core STATIC ${hark_sources})
target_include_directories(hark_core PUBLIC src)
target_link_libraries(hark_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network
  PkgConfig::ONNXRUNTIME)
target_compile_options(hark_core PUBLIC -Wall -Wextra)

add_executable(hark src/main.cpp src/resources.qrc)
target_link_libraries(hark PRIVATE hark_core)

# The tests read the compiled-in catalogs, so they carry the resources too.
enable_testing()
add_executable(hark_tests tests/hark_tests.cpp src/resources.qrc)
target_link_libraries(hark_tests PRIVATE hark_core Qt6::Test)
add_test(NAME hark_tests COMMAND hark_tests)
# The wake word tests need openWakeWord's published models, which are not ours
# to commit: fetch them once into the build folder, the same way hark does.
add_test(NAME fetch_models COMMAND ${CMAKE_SOURCE_DIR}/bin/fetch-models ${CMAKE_BINARY_DIR}/models)
set_tests_properties(fetch_models PROPERTIES FIXTURES_SETUP models)
set_tests_properties(hark_tests PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen;HARK_TEST_MODELS=${CMAKE_BINARY_DIR}/models"
  FIXTURES_REQUIRED models)

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS hark RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/hark.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/hark.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/hark)
# The bar widget. The shell loads plugins only from ~/.config/omarchy/plugins,
# and refuses a symlinked folder, so it is copied there (see the README).
install(DIRECTORY plugin/ DESTINATION ${CMAKE_INSTALL_DATADIR}/hark/plugin)
