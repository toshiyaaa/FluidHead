cmake_minimum_required(VERSION 3.21)

project(FluidHead VERSION 0.10.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(FLUIDHEAD_ASAN "Build with AddressSanitizer (memory error checks, for the tests)" OFF)
if(FLUIDHEAD_ASAN AND MSVC)
    add_compile_options(/fsanitize=address /Zi)
    add_link_options(/DEBUG /INCREMENTAL:NO)
endif()

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Network Svg Test Widgets)
qt_standard_project_setup()

set(FLUIDHEAD_STAGE "beta")   # empty for a final release; the tag is v<version>[-<stage>]
set(FLUIDHEAD_COPYRIGHT "Copyright (C) 2026 TOSHIYA INOUE")
configure_file(src/version.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/version.h" @ONLY)

# Motion engine, model and camera drivers (no widgets): shared by the app and the tests.
qt_add_library(fluidhead_core STATIC
    src/core/Types.h src/core/Types.cpp
    src/core/Lang.h src/core/Lang.cpp
    src/core/Ease.h src/core/Ease.cpp
    src/core/Model.h src/core/Model.cpp
    src/core/History.h src/core/History.cpp
    src/core/SpeedQuantizer.h src/core/SpeedQuantizer.cpp
    src/core/Executor.h src/core/Executor.cpp
    src/core/Calibrator.h src/core/Calibrator.cpp
    src/drivers/CameraDriver.h src/drivers/CameraDriver.cpp
    src/drivers/ViscaDriver.h src/drivers/ViscaDriver.cpp
    src/drivers/PanasonicHttp.h src/drivers/PanasonicHttp.cpp
    src/drivers/PanasonicDriver.h src/drivers/PanasonicDriver.cpp
    src/drivers/PanasonicPtzDriver.h src/drivers/PanasonicPtzDriver.cpp
    src/drivers/SimDriver.h src/drivers/SimDriver.cpp
    src/drivers/DriverFactory.h src/drivers/DriverFactory.cpp
    src/drivers/CameraInfo.h src/drivers/CameraInfo.cpp
    src/deck/DeckProtocol.h src/deck/DeckProtocol.cpp
)
target_include_directories(fluidhead_core PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(fluidhead_core PUBLIC Qt6::Core Qt6::Network)
if(WIN32)
    target_link_libraries(fluidhead_core PRIVATE iphlpapi ws2_32)  # hardware address of a camera
endif()

# The user interface: shared by the app and its tests.
set(FLUIDHEAD_UI
    src/ui/MainWindow.h src/ui/MainWindow.cpp src/ui/MainWindowDeck.cpp
    src/ui/QuickPanel.h src/ui/QuickPanel.cpp
    src/ui/DeckDialog.h src/ui/DeckDialog.cpp
    src/deck/DeckDevice.h src/deck/DeckHid.cpp
    src/deck/DeckRender.h src/deck/DeckRender.cpp
    src/deck/DeckSettings.h src/deck/DeckSettings.cpp
    src/deck/DeckController.h src/deck/DeckController.cpp
    src/ui/TimelineWidget.h src/ui/TimelineWidget.cpp
    src/ui/CurveEditor.h src/ui/CurveEditor.cpp
    src/ui/LivePanel.h src/ui/LivePanel.cpp
    src/ui/LookPanel.h src/ui/LookPanel.cpp
    src/ui/PadWidget.h src/ui/PadWidget.cpp
    src/ui/FramingView.h src/ui/FramingView.cpp
    src/ui/FramingWindow.h src/ui/FramingWindow.cpp
    src/ui/CameraDialog.h src/ui/CameraDialog.cpp
    src/ui/HistoryDialog.h src/ui/HistoryDialog.cpp
    src/ui/LanguageDialog.h src/ui/LanguageDialog.cpp
    src/ui/Style.h src/ui/Theme.h src/ui/Theme.cpp
)
qt_add_executable(FluidHead WIN32 src/main.cpp ${FLUIDHEAD_UI})
qt_add_resources(FluidHead theme PREFIX "/theme" BASE src/ui/theme FILES
    src/ui/theme/fluidhead.qss src/ui/theme/check.svg src/ui/theme/up.svg src/ui/theme/down.svg)
qt_add_resources(FluidHead icon PREFIX "/" BASE assets/icon FILES assets/icon/fluidhead.ico)
# Japanese texts of Qt's own dialogs and buttons.
get_filename_component(QT_TRANSLATIONS "${Qt6_DIR}/../../../translations" ABSOLUTE)
qt_add_resources(FluidHead i18n PREFIX "/i18n" BASE "${QT_TRANSLATIONS}" FILES "${QT_TRANSLATIONS}/qtbase_ja.qm")
target_link_libraries(FluidHead PRIVATE fluidhead_core Qt6::Svg Qt6::Widgets)

qt_add_executable(fluidhead_tests tests/tests.cpp)
target_link_libraries(fluidhead_tests PRIVATE fluidhead_core)

# Operates the real window (off screen, virtual cameras only).
qt_add_executable(fluidhead_ui_tests tests/ui_tests.cpp ${FLUIDHEAD_UI})
target_link_libraries(fluidhead_ui_tests PRIVATE fluidhead_core Qt6::Svg Qt6::Test Qt6::Widgets)
qt_add_resources(fluidhead_ui_tests theme_for_tests PREFIX "/theme" BASE src/ui/theme FILES
    src/ui/theme/fluidhead.qss src/ui/theme/check.svg src/ui/theme/up.svg src/ui/theme/down.svg)

add_executable(fluidhead_deck_tests tests/deck_protocol_tests.cpp)
target_link_libraries(fluidhead_deck_tests PRIVATE fluidhead_core)
foreach(t FluidHead fluidhead_ui_tests)
    target_link_libraries(${t} PRIVATE hid setupapi)  # Stream Deck
endforeach()
foreach(t fluidhead_core FluidHead fluidhead_tests fluidhead_ui_tests fluidhead_deck_tests)
    target_compile_definitions(${t} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(${t} PRIVATE /utf-8 /W4 /permissive-)
    endif()
endforeach()
if(WIN32)
    target_link_libraries(FluidHead PRIVATE winmm)
    configure_file(src/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/generated/app.rc" @ONLY)
    target_sources(FluidHead PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/app.rc")
endif()
