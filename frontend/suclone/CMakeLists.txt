find_package(Qt6 REQUIRED COMPONENTS Widgets Network)
find_package(Librist REQUIRED)
find_package(Libsrt REQUIRED)

add_executable(suclone WIN32)
target_sources(
  suclone
  PRIVATE main.cpp BrowserRecordingServer.cpp BrowserRecordingServer.hpp HeadlessLinkCapture.cpp HeadlessLinkCapture.hpp
          LinkQueueWindow.cpp LinkQueueWindow.hpp RecorderWindow.cpp RecorderWindow.hpp RecordingEngine.cpp
          RecordingEngine.hpp RecordingName.hpp SaveChime.hpp SuBrowser.cpp SuBrowser.hpp suclone.manifest
)
# The prebuilt avformat DLL still imports these libraries in the recording-only bundle.
target_link_libraries(suclone PRIVATE Qt::Widgets Qt::Network OBS::libobs Librist::Librist Libsrt::Libsrt user32 version winmm)
target_compile_options(suclone PRIVATE /utf-8)
set_target_properties(suclone PROPERTIES AUTOMOC TRUE OUTPUT_NAME SuClone)

add_dependencies(suclone libobs-d3d11 libobs-winrt)
set_target_properties_obs(suclone PROPERTIES FOLDER frontend)
_bundle_dependencies(suclone)
target_add_resource(suclone "${CMAKE_SOURCE_DIR}/COPYING" "${OBS_DATA_DESTINATION}/licenses")

set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT suclone)
set_target_properties(
  suclone
  PROPERTIES
    VS_DEBUGGER_COMMAND "${OBS_OUTPUT_DIR}/$<CONFIG>/${OBS_EXECUTABLE_DESTINATION}/$<TARGET_FILE_NAME:suclone>"
    VS_DEBUGGER_WORKING_DIRECTORY "${OBS_OUTPUT_DIR}/$<CONFIG>/${OBS_EXECUTABLE_DESTINATION}"
)
