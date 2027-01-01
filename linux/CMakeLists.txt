cmake_minimum_required(VERSION 3.21)
project(hexpert LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Quick QuickControls2 Network Widgets Svg Test Concurrent DBus)
find_package(LayerShellQt REQUIRED)
find_package(tomlplusplus 3 REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-unix-2.0)
pkg_check_modules(ATSPI REQUIRED IMPORTED_TARGET atspi-2)
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb)
pkg_get_variable(PROTOCOLS wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
foreach(protocol ext-idle-notify ext-foreign-toplevel-list ext-image-capture-source ext-image-copy-capture ext-data-control ext-workspace)
    set(xml "${PROTOCOLS}/staging/${protocol}/${protocol}-v1.xml")
    set(header "${protocol}-v1-client-protocol.h")
    set(source "${protocol}-v1-protocol.c")
    add_custom_command(OUTPUT ${header} ${source}
        COMMAND ${WAYLAND_SCANNER} client-header "${xml}" ${header}
        COMMAND ${WAYLAND_SCANNER} private-code "${xml}" ${source}
        DEPENDS "${xml}" VERBATIM)
    list(APPEND generated_protocols ${header} ${source})
endforeach()
foreach(protocol wlr-virtual-pointer virtual-keyboard)
    set(xml "${CMAKE_CURRENT_SOURCE_DIR}/protocols/${protocol}-unstable-v1.xml")
    set(header "${protocol}-unstable-v1-client-protocol.h")
    set(source "${protocol}-unstable-v1-protocol.c")
    add_custom_command(OUTPUT ${header} ${source}
        COMMAND ${WAYLAND_SCANNER} client-header "${xml}" ${header}
        COMMAND ${WAYLAND_SCANNER} private-code "${xml}" ${source}
        DEPENDS "${xml}" VERBATIM)
    list(APPEND generated_protocols ${header} ${source})
endforeach()
find_program(CARGO cargo REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(preset_source "${CMAKE_CURRENT_SOURCE_DIR}/../Sources/HexpertCore/Presets.swift")
add_custom_command(OUTPUT meeting-presets.generated.h
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/presets.py"
        "${preset_source}" "${CMAKE_CURRENT_BINARY_DIR}/meeting-presets.generated.h"
    DEPENDS scripts/presets.py "${preset_source}" VERBATIM)

foreach(file assistant meeting private)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/../Sources/HexpertCore/Instructions/${file}.md")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" ${file}_instructions)
endforeach()
configure_file(src/instructions.generated.h.in instructions.generated.h @ONLY)

add_custom_target(decide
  COMMAND ${CARGO} build --locked --release --bin hexpert-decide --target-dir "${CMAKE_BINARY_DIR}/cargo"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_BINARY_DIR}/cargo/release/hexpert-decide" "${CMAKE_BINARY_DIR}/hexpert-decide"
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/.."
  VERBATIM)

# Keep the version in step with scripts/build-app.sh.
set(hex_version 3.9.1)
if(CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    set(hex_arch x64)
    set(hex_sha256 5efbdb767a7fab0c07316f09d6379ee8f064ff2b62a8f57d1e6fdda9e1f73b09)
elseif(CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    set(hex_arch arm64)
    set(hex_sha256 45e67e84c66a3ac6edbd8a421025f16b08745d559b974fcf6925d5fea8de7bd2)
else()
    message(FATAL_ERROR "Hex, the speech engine, has no build for ${CMAKE_SYSTEM_PROCESSOR}.")
endif()
set(hex_dir "${CMAKE_BINARY_DIR}/hex-${hex_version}")
if(NOT EXISTS "${hex_dir}")
    message(STATUS "Downloading Hex ${hex_version}")
    file(DOWNLOAD "https://github.com/anomalyco/hex/releases/download/v${hex_version}/hex-${hex_version}-linux-${hex_arch}.deb"
        "${hex_dir}.deb" EXPECTED_HASH SHA256=${hex_sha256})
    file(ARCHIVE_EXTRACT INPUT "${hex_dir}.deb" DESTINATION "${hex_dir}.unpacked")
    file(ARCHIVE_EXTRACT INPUT "${hex_dir}.unpacked/data.tar.gz" DESTINATION "${hex_dir}.unpacked")
    file(RENAME "${hex_dir}.unpacked/usr" "${hex_dir}")
    file(REMOVE_RECURSE "${hex_dir}.deb" "${hex_dir}.unpacked")
endif()
file(CREATE_LINK "${hex_dir}/bin/hex" "${CMAKE_BINARY_DIR}/hex" SYMBOLIC)

add_library(hexpert_core STATIC
    src/annotation.cpp src/annotationlook.cpp src/annotator.cpp src/presets.cpp meeting-presets.generated.h src/instructions.cpp src/questiondetector.cpp src/replytext.cpp
    src/actions.cpp src/toolbroker.cpp src/localtask.cpp src/localworkflow.cpp src/desktopplan.cpp
    src/accessibility.cpp src/screencontext.cpp src/inputguard.cpp ${generated_protocols} src/calendar.cpp
    src/computeruse.cpp src/computerbatch.cpp src/appfocus.cpp src/windowcapture.cpp src/windowframe.cpp src/windowgesture.cpp src/virtualpointer.cpp src/screenreader.cpp
    src/autostart.cpp src/callwatch.cpp src/setupneeds.cpp src/spokenanswer.cpp src/sending.cpp src/monitor.cpp src/monitors.cpp src/habits.cpp src/chimes.cpp src/knowledge.cpp
    src/background.cpp src/hiddendesktop.cpp
    src/integrations.cpp src/actionjob.cpp src/overlayposition.cpp src/windowdriver.cpp src/webfield.cpp src/clipboard.cpp src/inputmethod.cpp src/terminal.cpp
    src/settings.cpp src/tray.cpp src/backend.cpp src/apps.cpp src/theme.cpp src/translator.cpp src/vocabulary.cpp
    src/speech.cpp src/speechcatalog.cpp src/hexservice.cpp src/modelstore.cpp src/transcriber.cpp src/listener.cpp src/audiometer.cpp src/microphone.cpp src/ownvoice.cpp src/othersound.cpp src/media.cpp src/headsetmusic.cpp src/workspaces.cpp
    src/history.cpp src/agentsession.cpp src/assistant.cpp src/replyboard.cpp src/providers.cpp src/providerregistry.cpp src/texttarget.cpp src/desktop.cpp
    src/meeting.cpp src/meetingarchive.cpp src/speechsegments.cpp src/voicesegmenter.cpp src/voicegate.cpp src/decisionstore.cpp src/router.cpp src/download.cpp
    src/control.cpp src/commands.cpp src/hexfollower.cpp src/routinglog.cpp src/filepicker.h src/portalfilepicker.cpp)
target_include_directories(hexpert_core PUBLIC src PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(hexpert_core PUBLIC Qt6::Widgets Qt6::Quick Qt6::QuickControls2 Qt6::Network LayerShellQt::Interface
    PRIVATE Qt6::Svg Qt6::Concurrent Qt6::DBus PkgConfig::GIO PkgConfig::ATSPI PkgConfig::WAYLAND PkgConfig::XCB tomlplusplus::tomlplusplus)
target_compile_options(hexpert_core PUBLIC -Wall -Wextra)
add_dependencies(hexpert_core decide)
add_executable(hexpert src/main.cpp src/resources.qrc)
target_link_libraries(hexpert PRIVATE hexpert_core Qt6::DBus)

add_library(hexpert_sway MODULE src/swaycompat.c)
set_target_properties(hexpert_sway PROPERTIES PREFIX "" OUTPUT_NAME hexpert-sway)
target_link_libraries(hexpert_sway PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(hexpert hexpert_sway)

enable_testing()
# In their own folder, tests use their stand-in hex instead of the bundled one.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
file(MAKE_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
foreach(program hexpert hexpert-decide)
    file(CREATE_LINK "${CMAKE_BINARY_DIR}/${program}" "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${program}" SYMBOLIC)
endforeach()
add_executable(hexpert_tests tests/hexpert_tests.cpp src/resources.qrc)
add_dependencies(hexpert_tests hexpert)
target_link_libraries(hexpert_tests PRIVATE hexpert_core Qt6::Test)
add_test(NAME hexpert_tests COMMAND hexpert_tests)
set(qt_tests hexpert_tests)
foreach(test annotation calendar integrations overlayposition texttarget windowdriver windowcapture accessibility screenreader habits agentsession localtask
             desktopplan atspidriver screencontext microphone headsetmusic hexpath vocabulary windowframe computerbatch appfocus
             windowgesture chimes presets instructions questiondetector knowledge replytext replyboard history speechlanguage monitor terminal)
    add_executable(${test}_test tests/${test}_test.cpp)
    target_link_libraries(${test}_test PRIVATE hexpert_core Qt6::Test)
    add_test(NAME ${test}_test COMMAND ${test}_test)
    list(APPEND qt_tests ${test}_test)
endforeach()
add_dependencies(localtask_test hexpert)
add_dependencies(desktopplan_test hexpert)
add_dependencies(agentsession_test hexpert)
target_link_libraries(texttarget_test PRIVATE PkgConfig::ATSPI PkgConfig::GIO)
target_link_libraries(headsetmusic_test PRIVATE Qt6::DBus)
target_link_libraries(accessibility_test PRIVATE PkgConfig::GIO)
target_sources(chimes_test PRIVATE src/resources.qrc)
target_link_libraries(atspidriver_test PRIVATE PkgConfig::ATSPI PkgConfig::GIO)
target_link_libraries(windowframe_test PRIVATE PkgConfig::ATSPI PkgConfig::GIO)
add_test(NAME commands COMMAND python3 "${CMAKE_CURRENT_SOURCE_DIR}/tests/commands.py" $<TARGET_FILE:hexpert>)
set_tests_properties(commands PROPERTIES TIMEOUT 30)
set_tests_properties(${qt_tests}
    PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;HYPRLAND_INSTANCE_SIGNATURE=")

include(GNUInstallDirs)
install(TARGETS hexpert RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS hexpert_sway LIBRARY DESTINATION lib/hexpert)
install(PROGRAMS "${CMAKE_BINARY_DIR}/hexpert-decide" DESTINATION ${CMAKE_INSTALL_BINDIR})
install(PROGRAMS "${hex_dir}/bin/hex" DESTINATION lib/hexpert)
install(DIRECTORY "${hex_dir}/share/licenses/hex" DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/hexpert)
install(FILES share/hexpert.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES ../assets/hexpert-1024.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512@2/apps RENAME hexpert.png)
install(FILES ../LICENSE Omarchy-LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/hexpert)
