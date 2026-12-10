add_subdirectory(common)
add_subdirectory(msg)
add_subdirectory(thymio-device-manager)
add_executable(tst_compiler compiler.cpp thymio-device-manager/runner.cpp)
target_link_libraries(tst_compiler PRIVATE asebacompiler catch2)
add_test(NAME compiler COMMAND tst_compiler)
add_test(NAME dependency-build-environment COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/test_build_dependency.py")
add_executable(protocol-probe protocol.cpp)
target_link_libraries(protocol-probe PRIVATE thymio-flatbuffers Boost::asio)
if(WIN32)
  target_link_libraries(protocol-probe PRIVATE ws2_32)
endif()
add_test(NAME daemon-smoke COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/smoke.py"
  "$<TARGET_FILE:thymio-device-manager>" "$<TARGET_FILE:protocol-probe>" "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/flatbuffers-v1")
set_tests_properties(daemon-smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)

if(APPLE)
  add_test(NAME discovery-interop COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/discovery_interop.py"
    "$<TARGET_FILE:thymio-device-manager>" "$<TARGET_FILE:protocol-probe>")
  set_tests_properties(discovery-interop PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(tst_usb_context usb_context.cpp)
  target_link_libraries(tst_usb_context PRIVATE thymio-device-manager-lib)
  target_link_options(tst_usb_context PRIVATE
    "LINKER:--wrap=libusb_init_context"
    "LINKER:--wrap=libusb_get_device_list"
    "LINKER:--wrap=libusb_free_device_list"
    "LINKER:--wrap=libusb_submit_transfer"
    "LINKER:--wrap=libusb_clear_halt"
    "LINKER:--wrap=libusb_open"
    "LINKER:--wrap=libusb_close"
    "LINKER:--wrap=libusb_reset_device"
    "LINKER:--wrap=libusb_kernel_driver_active"
    "LINKER:--wrap=libusb_claim_interface"
    "LINKER:--wrap=libusb_get_device_descriptor"
    "LINKER:--wrap=libusb_ref_device"
    "LINKER:--wrap=libusb_unref_device"
    "LINKER:--wrap=libusb_get_active_config_descriptor"
    "LINKER:--wrap=libusb_free_config_descriptor"
    "LINKER:--wrap=libusb_control_transfer"
    "LINKER:--wrap=libusb_exit"
    "LINKER:--wrap=libusb_handle_events_timeout")
  add_test(NAME usb-init-failure COMMAND tst_usb_context)
  add_test(NAME usb-enumeration-retry COMMAND tst_usb_context --enumeration)
  add_test(NAME usb-transfer-errors COMMAND tst_usb_context --transfer-errors)
  add_test(NAME usb-wireless-discovery COMMAND tst_usb_context --wireless-discovery)
  add_test(NAME usb-hotplug-access COMMAND tst_usb_context --hotplug-access)
  set_tests_properties(usb-init-failure usb-enumeration-retry usb-transfer-errors
    usb-wireless-discovery usb-hotplug-access PROPERTIES TIMEOUT 10)
endif()

add_executable(firmware-probe firmware_probe.cpp)
target_link_libraries(firmware-probe PRIVATE thymio-device-manager-lib)
add_test(NAME firmware-https COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/firmware_https.py"
  "$<TARGET_FILE:firmware-probe>" "$<TARGET_FILE:protocol-probe>" "${TDM_DEPS_PREFIX}/bin/openssl${CMAKE_EXECUTABLE_SUFFIX}")
set_tests_properties(firmware-https PROPERTIES TIMEOUT 120)
