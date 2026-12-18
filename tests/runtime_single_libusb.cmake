cmake_minimum_required(VERSION 3.26)
# A preexisting output DLL must not hide an incompatible SDK copy.
set(fixture "${work}/usb-conflict")
file(MAKE_DIRECTORY "${fixture}/run" "${fixture}/sdk")
file(WRITE "${fixture}/run/ngene.exe" "Executable placeholder")
file(WRITE "${fixture}/run/libusb-1.0.dll" "Previously staged libusb")
file(WRITE "${fixture}/sdk/libusb-1.0.dll" "Different SDK libusb")
execute_process(
    COMMAND "${CMAKE_COMMAND}" "-Dexecutable=${fixture}/run/ngene.exe"
        "-Dsearch=${fixture}/sdk" -Dcheck_usb=ON -P "${source}/cmake/StageRuntime.cmake"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(result EQUAL 0 OR NOT errors MATCHES "Conflicting libusb-1.0.dll builds")
    message(FATAL_ERROR "Conflicting copies were not diagnosed: ${output}\n${errors}")
endif()
file(READ "${fixture}/run/libusb-1.0.dll" staged)
if(NOT staged STREQUAL "Previously staged libusb")
    message(FATAL_ERROR "The conflict check changed the existing DLL")
endif()
