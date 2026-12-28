cmake_minimum_required(VERSION 3.25)

project(ClipSoul VERSION 2.2.0 LANGUAGES CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # ClipSoul is marketed as a lightweight tray tool, so optimise the release binary for size:
    # whole-program opt + COMDAT folding + function/data section GC + no incremental link.
    add_compile_options($<$<CONFIG:Release>:/Gy>)
    add_link_options($<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(clipsoul_core
    src/ClipboardFormats.cpp
    src/ContinuousPaste.cpp
    src/HistoryStore.cpp
    src/Hotkey.cpp
    src/PasteModel.cpp
    src/PopupLayout.cpp
    src/ProcessElevation.cpp
    src/SingleInstance.cpp
    src/StartupTask.cpp
    src/StorageConfig.cpp
    src/TextUtil.cpp
    src/TrayIcon.cpp
    src/Update.cpp
)

target_include_directories(clipsoul_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_definitions(clipsoul_core PUBLIC
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if(MSVC)
    target_compile_options(clipsoul_core PUBLIC /utf-8)
endif()

target_link_libraries(clipsoul_core PUBLIC
    winsqlite3
    taskschd
    ole32
    oleaut32
    advapi32
    shell32
    user32
    winhttp
    bcrypt
    version
)

add_executable(clipsoul WIN32
    src/App.cpp
    src/ClipboardCapture.cpp
    src/ClipboardMonitor.cpp
    src/ClipSoulResources.rc
    src/ClipSoul.manifest
    src/PasteController.cpp
    src/PopupWindow.cpp
    src/popup/CaretLocator.cpp
    src/popup/PopupWin32Helpers.cpp
    src/popup/PromptDialogs.cpp
    src/SettingsWindow.cpp
    src/Win32Util.cpp
    src/main.cpp
)

target_include_directories(clipsoul PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_link_libraries(clipsoul PRIVATE
    clipsoul_core
    user32
    shell32
    shlwapi
    d2d1
    dwrite
    dwmapi
    ole32
    oleacc
    uiautomationcore
    windowscodecs
    comctl32
    imm32
)

if(MSVC)
    target_compile_options(clipsoul PRIVATE /utf-8)
    target_link_options(clipsoul PRIVATE "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/src/ClipSoul.manifest")
endif()

enable_testing()

add_executable(clipsoul_tests
    tests/AppSettingsTests.cpp
    tests/ClipboardFormatTests.cpp
    tests/ContinuousPasteTests.cpp
    tests/HistoryStoreTests.cpp
    tests/HotkeyTests.cpp
    tests/PasteModelTests.cpp
    tests/PopupLayoutTests.cpp
    tests/SingleInstanceTests.cpp
    tests/StartupTaskTests.cpp
    tests/TrayIconTests.cpp
    tests/UpdateTests.cpp
    tests/TextUtilTests.cpp
    tests/test_main.cpp
)

target_link_libraries(clipsoul_tests PRIVATE
    clipsoul_core
)

if(MSVC)
    target_compile_options(clipsoul_tests PRIVATE /utf-8)
endif()

add_test(NAME clipsoul_tests COMMAND clipsoul_tests)

# A harmless process fixture exercises updater handoff without starting the clipboard app.
add_executable(clipsoul_update_test_host tests/UpdateTestHost.cpp src/ClipSoulResources.rc)
target_link_libraries(clipsoul_update_test_host PRIVATE clipsoul_core)
add_dependencies(clipsoul_tests clipsoul_update_test_host)
