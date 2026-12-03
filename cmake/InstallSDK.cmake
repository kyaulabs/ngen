include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(BUILD_SHARED_LIBS)
  message(FATAL_ERROR "NGEN_INSTALL_SDK supports only source-built static NGEN libraries")
endif()

set(ngen_sdk_cmake_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NGEN")
set(ngen_sdk_include_dir "${CMAKE_INSTALL_INCLUDEDIR}/ngen")
set(ngen_sdk_doc_dir "${CMAKE_INSTALL_DATADIR}/doc/ngen")

function(ngen_sdk_headers target)
  target_sources(${target} PUBLIC FILE_SET HEADERS BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/engine"
    FILES ${ARGN})
  set_target_properties(${target} PROPERTIES EXPORT_NO_SYSTEM ON)
endfunction()

ngen_sdk_headers(ngen_core engine/core/entities.hpp engine/core/values.hpp)
ngen_sdk_headers(ngen_jobs engine/jobs/jobs.hpp)
ngen_sdk_headers(ngen_simulation engine/simulation/simulation.hpp)
set_target_properties(ngen_options PROPERTIES EXPORT_NAME detail_options)
set_target_properties(ngen_core PROPERTIES EXPORT_NAME core)
set_target_properties(ngen_jobs PROPERTIES EXPORT_NAME jobs)
set_target_properties(ngen_simulation PROPERTIES EXPORT_NAME simulation)
install(TARGETS ngen_options ngen_core ngen_jobs ngen_simulation EXPORT NGENCoreTargets
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  FILE_SET HEADERS DESTINATION "${ngen_sdk_include_dir}")
install(EXPORT NGENCoreTargets NAMESPACE NGEN:: DESTINATION "${ngen_sdk_cmake_dir}")

if(TARGET ngen_assets)
  ngen_sdk_headers(ngen_assets engine/assets/package.hpp)
  set_target_properties(ngen_assets PROPERTIES EXPORT_NAME assets)
  install(TARGETS ngen_assets EXPORT NGENAssetsTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${ngen_sdk_include_dir}")
  install(EXPORT NGENAssetsTargets NAMESPACE NGEN:: DESTINATION "${ngen_sdk_cmake_dir}")
endif()

if(TARGET ngen_flight_sdk)
  ngen_sdk_headers(ngen_coordinates engine/world/coordinates/position.hpp)
  set_target_properties(ngen_flight_sdk PROPERTIES EXPORT_NAME flight EXPORT_NO_SYSTEM ON)
  foreach(target IN ITEMS coordinates physics flight travel)
    set_target_properties(ngen_${target} PROPERTIES EXPORT_NAME detail_${target})
  endforeach()
  # Static link closure only. The native physics, pilot and travel headers stay private.
  install(TARGETS ngen_flight_sdk ngen_coordinates ngen_physics ngen_flight ngen_travel
    EXPORT NGENFlightTargets ARCHIVE DESTINATION "${ngen_sdk_lib_dir}"
    FILE_SET HEADERS DESTINATION "${ngen_sdk_include_dir}")
  install(EXPORT NGENFlightTargets NAMESPACE NGEN:: DESTINATION "${ngen_sdk_cmake_dir}")
endif()

if(TARGET ngen_multiplayer_sdk)
  ngen_sdk_headers(ngen_transport engine/net/transport/session.hpp engine/net/dev/issuer.hpp)
  ngen_sdk_headers(ngen_flight_protocol engine/net/protocol/pilot.hpp)
  ngen_sdk_headers(ngen_replication engine/net/replication/channel.hpp engine/net/replication/interest.hpp)
  set_target_properties(ngen_multiplayer_sdk PROPERTIES EXPORT_NAME multiplayer EXPORT_NO_SYSTEM ON)
  foreach(target IN ITEMS transport flight_protocol replication pilot_authority pilot_prediction)
    set_target_properties(ngen_${target} PROPERTIES EXPORT_NAME detail_${target})
  endforeach()
  install(TARGETS ngen_multiplayer_sdk ngen_transport ngen_flight_protocol ngen_replication
    ngen_pilot_authority ngen_pilot_prediction EXPORT NGENMultiplayerTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${ngen_sdk_include_dir}")
  install(EXPORT NGENMultiplayerTargets NAMESPACE NGEN:: DESTINATION "${ngen_sdk_cmake_dir}")
  install(FILES licenses/gamenetworkingsockets/LICENSE DESTINATION "${ngen_sdk_doc_dir}/licenses"
    RENAME gamenetworkingsockets.txt)
endif()

if(TARGET ngen_render)
  ngen_sdk_headers(ngen_render_contract engine/render/capabilities.hpp)
  ngen_sdk_headers(ngen_render engine/render/context.hpp engine/render/environment.hpp
    engine/render/mesh.hpp engine/render/resources.hpp engine/render/shader_contract.hpp
    engine/render/surface.hpp)
  set_target_properties(ngen_render_contract PROPERTIES EXPORT_NAME render_contract)
  set_target_properties(ngen_render PROPERTIES EXPORT_NAME renderer)
  set_target_properties(ngen_vma PROPERTIES EXPORT_NAME detail_vma)
  install(TARGETS ngen_render_contract ngen_render ngen_vma EXPORT NGENRendererTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${ngen_sdk_include_dir}")
  install(EXPORT NGENRendererTargets NAMESPACE NGEN:: DESTINATION "${ngen_sdk_cmake_dir}")
  install(FILES docs/evidence/M2/gpu-resources/licenses/vma.txt
    DESTINATION "${ngen_sdk_doc_dir}/licenses")
endif()

# Conan adds its generators directory to CMAKE_PREFIX_PATH. Keep install-only
# config inputs out of that search path until the matching target files exist.
set(ngen_sdk_config_stage "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/NGENInstall")
configure_package_config_file(cmake/NGENConfig.cmake.in "${ngen_sdk_config_stage}/NGENConfig.cmake"
  INSTALL_DESTINATION "${ngen_sdk_cmake_dir}")
write_basic_package_version_file("${ngen_sdk_config_stage}/NGENConfigVersion.cmake"
  COMPATIBILITY ExactVersion)
install(FILES "${ngen_sdk_config_stage}/NGENConfig.cmake"
  "${ngen_sdk_config_stage}/NGENConfigVersion.cmake" DESTINATION "${ngen_sdk_cmake_dir}")
install(FILES LICENSE DESTINATION "${ngen_sdk_doc_dir}")
