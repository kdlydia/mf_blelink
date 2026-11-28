set(MF_MIN_VERSION "1.0.0")
set(MF_NEEDS_LILA OFF)

file(GLOB_RECURSE _mf_blelink_sources CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/community/mf_blelink/src/*.cpp"
)

add_library(mf_blelink OBJECT
    ${_mf_blelink_sources}
)

target_include_directories(mf_blelink PUBLIC
    "${CMAKE_SOURCE_DIR}/community/mf_blelink/src"
)

set_target_properties(mf_blelink PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED ON
)

target_link_libraries(mf_blelink PUBLIC MayaFlux::MayaFluxLib)

# BlueZ is reached over D-Bus through libdbus-1, which MayaFlux itself uses on Linux.
if(UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(MF_BLELINK_DBUS REQUIRED IMPORTED_TARGET dbus-1)
    target_link_libraries(mf_blelink PUBLIC PkgConfig::MF_BLELINK_DBUS)
endif()

if(MF_NEEDS_LILA)
    target_link_libraries(mf_blelink PUBLIC MayaFlux::MayaFluxHost)
endif()
