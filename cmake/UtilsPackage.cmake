# 安装/导出；只被拥有 target 的目录（utils/）调用
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

function(utils_install_library target)
  # FILE_SET 在这里安装，所以不用再 install(DIRECTORY ...) —— 也就不会把三方头带进 include
  install(TARGETS ${target} EXPORT utilsTargets
    FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

  install(EXPORT utilsTargets
    FILE utilsTargets.cmake
    NAMESPACE utils::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/utils)

  configure_package_config_file(
    "${PROJECT_SOURCE_DIR}/cmake/utilsConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/utilsConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/utils)

  write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/utilsConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

  install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/utilsConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/utilsConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/utils)
endfunction()