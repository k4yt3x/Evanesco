cmake_minimum_required(VERSION 3.19)

project(Evanesco LANGUAGES CXX)

if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "This project can only be built with Clang.")
endif()
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Build Evanesco as a 64-bit Windows application; the 32-bit payload is cross-compiled.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Concurrent Widgets LinguistTools)
qt_standard_project_setup()

qt_add_executable(Evanesco
    WIN32
    src/aboutdialog.cpp
    src/aboutdialog.h
    src/aboutdialog.ui
    src/autohider.cpp
    src/autohider.h
    src/ipcutils.h
    src/main.cpp
    src/mainwindow.cpp
    src/mainwindow.h
    src/mainwindow.ui
    src/prefdialog.cpp
    src/prefdialog.h
    src/prefdialog.ui
    src/procutils.cpp
    src/procutils.h
    src/randutils.cpp
    src/randutils.h
    src/resources.rc
    src/settings.cpp
    src/settings.h
    src/tempfile.cpp
    src/tempfile.h
    src/windowhider.cpp
    src/windowhider.h
    src/version.h
)

qt_add_resources(Evanesco "resources" PREFIX "/" FILES resources/evanesco.ico)

# Build translations/evanesco_<locale>.qm and embed them under :/i18n for
# QTranslator at start-up.
qt_add_translations(Evanesco TS_FILES translations/evanesco_zh_CN.ts)

target_compile_options(Evanesco PRIVATE $<$<CONFIG:Release>:-Os>)
target_link_options(Evanesco PRIVATE $<$<CONFIG:Release>:-s>)
target_link_libraries(Evanesco PRIVATE Qt::Core Qt::Concurrent Qt::Widgets wbemuuid)

add_subdirectory(lib/invisibilis)
get_filename_component(COMPILER_DIRECTORY "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(INVISIBILIS_X86_COMPILER
    NAMES i686-w64-mingw32-clang++.exe i686-w64-mingw32-clang++
    HINTS "${COMPILER_DIRECTORY}"
    NO_DEFAULT_PATH
)
if(NOT INVISIBILIS_X86_COMPILER)
    message(FATAL_ERROR "The i686 llvm-mingw Clang compiler is needed to build Invisibilis32.dll.")
endif()

set(INVISIBILIS32 "${CMAKE_CURRENT_BINARY_DIR}/Invisibilis32.dll")
set(X86_OPTIMIZATION_FLAG "")
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(X86_OPTIMIZATION_FLAG -Os)
endif()
add_custom_command(
    OUTPUT "${INVISIBILIS32}"
    COMMAND "${INVISIBILIS_X86_COMPILER}" -std=c++17 -shared -Wl,--kill-at ${X86_OPTIMIZATION_FLAG}
        "-I${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/lib/invisibilis/src/invisibilis.cpp"
        -o "${INVISIBILIS32}" -luser32
    DEPENDS lib/invisibilis/src/invisibilis.cpp src/ipcutils.h
    VERBATIM
)
add_custom_target(Invisibilis32Payload ALL DEPENDS "${INVISIBILIS32}")
add_dependencies(Evanesco Invisibilis Invisibilis32Payload)

install(TARGETS Evanesco Invisibilis RUNTIME DESTINATION .)
install(FILES "${INVISIBILIS32}" DESTINATION .)

qt_generate_deploy_app_script(
    TARGET Evanesco
    OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
)
install(CODE "set(QT_DEPLOY_BIN_DIR \".\")")
install(SCRIPT ${deploy_script})

include(CTest)
if(BUILD_TESTING)
    add_executable(window_target64 tests/window_target.cpp)
    target_link_libraries(window_target64 PRIVATE user32)

    set(WINDOW_TARGET32 "${CMAKE_CURRENT_BINARY_DIR}/window_target32.exe")
    add_custom_command(
        OUTPUT "${WINDOW_TARGET32}"
        COMMAND "${INVISIBILIS_X86_COMPILER}" -std=c++17
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/window_target.cpp"
            -o "${WINDOW_TARGET32}" -luser32
        DEPENDS tests/window_target.cpp
        VERBATIM
    )
    add_custom_target(window_target32 ALL DEPENDS "${WINDOW_TARGET32}")

    add_executable(injection_test
        tests/injection_test.cpp
        src/windowhider.cpp src/windowhider.h
        src/procutils.cpp src/procutils.h
        src/tempfile.cpp src/tempfile.h
        src/settings.cpp src/settings.h
    )
    target_include_directories(injection_test PRIVATE src)
    target_link_libraries(injection_test PRIVATE Qt::Core Qt::Widgets)
    add_dependencies(injection_test Evanesco window_target32 window_target64)

    qt_add_executable(prefdialog_test
        tests/prefdialog_test.cpp
        src/prefdialog.cpp src/prefdialog.h src/prefdialog.ui
        src/settings.cpp src/settings.h
        src/randutils.cpp src/randutils.h
    )
    target_include_directories(prefdialog_test PRIVATE src)
    target_link_libraries(prefdialog_test PRIVATE Qt::Core Qt::Widgets)

    add_executable(autohider_test
        tests/autohider_test.cpp
        src/autohider.cpp src/autohider.h
        src/windowhider.cpp src/windowhider.h
        src/procutils.cpp src/procutils.h
        src/tempfile.cpp src/tempfile.h
        src/settings.cpp src/settings.h
    )
    target_include_directories(autohider_test PRIVATE src)
    target_link_libraries(autohider_test PRIVATE Qt::Core Qt::Concurrent wbemuuid ole32 oleaut32)
    add_dependencies(autohider_test Invisibilis Invisibilis32Payload window_target64)

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-work")
    add_test(NAME injection-x64 COMMAND injection_test "$<TARGET_FILE:window_target64>")
    add_test(NAME injection-x86 COMMAND injection_test "${WINDOW_TARGET32}")
    add_test(NAME preferences COMMAND prefdialog_test)
    add_test(NAME autohide COMMAND autohider_test "$<TARGET_FILE:window_target64>")
    set_tests_properties(injection-x64 injection-x86 preferences autohide PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-work"
    )
    set_tests_properties(injection-x64 injection-x86 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    set_tests_properties(autohide PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 70)
    set_tests_properties(preferences PROPERTIES TIMEOUT 10)
endif()
