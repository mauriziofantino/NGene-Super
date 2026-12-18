include_guard(GLOBAL)

# Reuse one libusb target and header selection across the native transports.
function(ngene_usb_target)
    if(TARGET ngene_libusb)
        return()
    endif()
    find_path(NGENE_USB_INCLUDE_DIR libusb.h PATH_SUFFIXES libusb-1.0 REQUIRED)
    find_library(NGENE_USB_LIBRARY NAMES usb-1.0 libusb-1.0 REQUIRED)
    add_library(ngene_libusb UNKNOWN IMPORTED GLOBAL)
    set_target_properties(ngene_libusb PROPERTIES IMPORTED_LOCATION "${NGENE_USB_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${NGENE_USB_INCLUDE_DIR}"
        INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${NGENE_USB_INCLUDE_DIR}")
    if(WIN32 AND VCPKG_INSTALLED_DIR AND VCPKG_TARGET_TRIPLET)
        find_library(NGENE_USB_LIBRARY_DEBUG NAMES usb-1.0 libusb-1.0
            PATHS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/lib" NO_DEFAULT_PATH REQUIRED)
        set_target_properties(ngene_libusb PROPERTIES IMPORTED_CONFIGURATIONS "Debug;Release"
            IMPORTED_LOCATION_DEBUG "${NGENE_USB_LIBRARY_DEBUG}"
            IMPORTED_LOCATION_RELEASE "${NGENE_USB_LIBRARY}"
            MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release MAP_IMPORTED_CONFIG_MINSIZEREL Release)
    endif()
endfunction()
