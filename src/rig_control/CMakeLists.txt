add_library(fdv_rig_control STATIC
    HamlibRigController.cpp
    SerialPortRigController.cpp
    SerialPortInRigController.cpp
    SerialPortOutRigController.cpp
    TciClient.cpp
    TciRigController.cpp
    K4Protocol.cpp
    K4Transport.cpp
    K4Tls.cpp
    K4AudioCodec.cpp
    K4TxGuard.cpp
    K4RigController.cpp
    LinkAudioDevice.cpp
)

target_include_directories(fdv_rig_control PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../audio)

if(HAMLIB_ADD_DEPENDENCY)
add_dependencies(fdv_rig_control hamlib)
endif(HAMLIB_ADD_DEPENDENCY)

if(WIN32)
# Add OmniRig support on Windows
add_subdirectory(omnirig)
target_link_libraries(fdv_rig_control PUBLIC fdv_rig_control_omnirig)
endif(WIN32)

target_link_libraries(fdv_rig_control PUBLIC FreeDVBackend::fdv_util ${CMAKE_DL_LIBS})
target_compile_options(fdv_rig_control PRIVATE ${WARNINGS_AS_ERRORS_FLAGS})

# LinkAudioDevice.cpp includes audio/IAudioDevice.h, which pulls in wxWidgets
# (AudioDeviceSpecification.h -> wx/string.h). Give this library the same
# wxWidgets include/dependency setup the audio library uses.
if(BOOTSTRAP_WXWIDGETS)
    add_dependencies(fdv_rig_control wx::core wx::base wx::aui wx::html wx::net wx::adv wx::propgrid)
    # For that file only: on Windows they include UNICODE, which the serial port
    # code isn't written for.
    set_source_files_properties(LinkAudioDevice.cpp PROPERTIES COMPILE_DEFINITIONS "${WXBUILD_BUILD_DEFS}")
    target_include_directories(fdv_rig_control PRIVATE ${WXBUILD_INCLUDES})
else(BOOTSTRAP_WXWIDGETS)
    target_include_directories(fdv_rig_control PRIVATE ${wxWidgets_INCLUDE_DIRS})
endif(BOOTSTRAP_WXWIDGETS)

if(UNITTEST)
if(WIN32)
    DefineFreeDVUnitTest(rig_control OmniRigControllerTest fdv_rig_control_omnirig ole32 oleaut32)
    target_include_directories(OmniRigControllerTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/..)
endif(WIN32)
    # The gate is header-only: no controller, and no hamlib, in it.
    DefineFreeDVUnitTest(rig_control CallbackGateTest fdv_rig_control)

if(HAMLIB_ADD_DEPENDENCY)
    # Hamlib is being built as part of FreeDV.
    DefineFreeDVUnitTest(rig_control HamlibRigControllerTest fdv_rig_control hamlib)
else(HAMLIB_ADD_DEPENDENCY)
    DefineFreeDVUnitTest(rig_control HamlibRigControllerTest fdv_rig_control ${HAMLIB_LIBRARY})
endif(HAMLIB_ADD_DEPENDENCY)
target_include_directories(HamlibRigControllerTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/..)

if(NOT WIN32)
    # Uses a pseudo-terminal in place of a serial port.
    DefineFreeDVUnitTest(rig_control SerialPortRigControllerTest fdv_rig_control)
    target_include_directories(SerialPortRigControllerTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/..)
endif(NOT WIN32)
endif(UNITTEST)
