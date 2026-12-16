# The renderer needs only position welding and spatial meshlets. Keep its
# offline dependency private, even when a host also uses meshoptimizer.
set(VERA_MESHOPT_SOURCE "" CACHE PATH "Use a full meshoptimizer checkout and enable cluster diagnostics")
if(VERA_MESHOPT_SOURCE)
  if(NOT TARGET meshoptimizer)
    set(MESHOPT_INSTALL OFF)
    add_subdirectory("${VERA_MESHOPT_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/meshoptimizer" EXCLUDE_FROM_ALL)
  endif()
  set(vera_meshopt_target meshoptimizer)
elseif(VERA_OPT_CLAS OR VERA_OPT_HITORDER)
  set(vera_meshopt_dir "${CMAKE_CURRENT_SOURCE_DIR}/third_party/meshoptimizer")
  add_library(vera_meshopt STATIC
    "${vera_meshopt_dir}/src/clusterizer.cpp"
    "${vera_meshopt_dir}/src/indexgenerator.cpp")
  target_include_directories(vera_meshopt SYSTEM INTERFACE "${vera_meshopt_dir}/src")
  set_target_properties(vera_meshopt PROPERTIES
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON POSITION_INDEPENDENT_CODE ON)
  set(vera_meshopt_target vera_meshopt)
  install(FILES "${vera_meshopt_dir}/LICENSE.md" DESTINATION share/licenses/vera/meshoptimizer)
endif()

if(VERA_OPT_CLAS OR VERA_OPT_HITORDER)
  target_sources(vera PRIVATE src/cluster_data.cpp)
  target_link_libraries(vera PRIVATE ${vera_meshopt_target})
endif()

if(VERA_MESHOPT_SOURCE)
  add_executable(vera-cluster-study EXCLUDE_FROM_ALL tools/cluster_study.cpp)
  target_link_libraries(vera-cluster-study PRIVATE vera_assets meshoptimizer glm::glm)
  vera_shader(decodeCluster decode_cluster decodeCluster compute)
  add_executable(vera-cluster-device EXCLUDE_FROM_ALL tools/cluster_study.cpp src/core.cpp "${gen}/decodeCluster.hpp")
  target_compile_definitions(vera-cluster-device PRIVATE VERA_CLUSTER_DEVICE=1)
  target_include_directories(vera-cluster-device PRIVATE src "${gen}")
  target_link_libraries(vera-cluster-device PRIVATE vera_assets meshoptimizer glm::glm Vulkan::Vulkan)
endif()

if(vera_meshopt_target AND BUILD_TESTING)
  add_executable(cluster-data-test tests/cluster_data.cpp src/cluster_data.cpp)
  target_include_directories(cluster-data-test PRIVATE src include)
  target_link_libraries(cluster-data-test PRIVATE ${vera_meshopt_target} glm::glm)
  add_test(NAME cluster-data COMMAND cluster-data-test)
endif()
