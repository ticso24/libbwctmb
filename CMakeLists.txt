cmake_minimum_required(VERSION 3.31)

project("bwctmb"
	VERSION 0.26
)

set(CMAKE_VERBOSE_MAKEFILE ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED True)

find_package(bwct 0.23 REQUIRED)

add_library(${PROJECT_NAME} STATIC)

# brings the include path and the libraries libbwct needs
target_link_libraries(${PROJECT_NAME} PUBLIC bwct::bwct)

target_sources(${PROJECT_NAME}
	PRIVATE
		src/bwctmb.cc
		src/mbdevice.cc
		src/mbdevice_bwct.cc
)

set(public_headers
	src/bwctmb.h
	src/mbdevice.h
)

set_target_properties(${PROJECT_NAME} PROPERTIES PUBLIC_HEADER "${public_headers}")

include(GNUInstallDirs)

# shipped device files and the directory for local ones, see devices/README.md
target_compile_definitions(${PROJECT_NAME}
	PRIVATE
		BWCTMB_DEVICE_DIR="${CMAKE_INSTALL_FULL_DATADIR}/bwctmb/devices"
		BWCTMB_LOCAL_DEVICE_DIR="${CMAKE_INSTALL_FULL_SYSCONFDIR}/bwctmb/devices"
)
install(DIRECTORY devices/
	DESTINATION ${CMAKE_INSTALL_DATADIR}/bwctmb/devices
	FILES_MATCHING PATTERN "*.json" PATTERN "*.md"
)
install(DIRECTORY DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/bwctmb/devices)

# install the target and create export-set
install(TARGETS ${PROJECT_NAME}
    EXPORT "${PROJECT_NAME}Targets"
    # these get default values from GNUInstallDirs, no need to set them
    #RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} # bin
    #LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} # lib
    #ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} # lib
    # except for public headers, as we want them to be inside a library folder
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/${PROJECT_NAME} # include/SomeLibrary
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} # include
)

# generate and install export file
install(EXPORT "${PROJECT_NAME}Targets"
    FILE "${PROJECT_NAME}Targets.cmake"
    NAMESPACE ${PROJECT_NAME}::
    DESTINATION cmake
)

include(CMakePackageConfigHelpers)

# generate the version file for the config file
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}ConfigVersion.cmake"
    VERSION "${version}"
    COMPATIBILITY AnyNewerVersion
)
# create config file
configure_package_config_file(${CMAKE_CURRENT_SOURCE_DIR}/Config.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}Config.cmake"
    INSTALL_DESTINATION cmake
)
# install config files
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}Config.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME}ConfigVersion.cmake"
    DESTINATION cmake
)
