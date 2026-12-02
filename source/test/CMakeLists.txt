INCLUDE_DIRECTORIES (
    ${STAR_EXTERN_INCLUDES}
    ${STAR_CORE_INCLUDES}
    ${STAR_BASE_INCLUDES}
    ${STAR_PLATFORM_INCLUDES}
    ${STAR_GAME_INCLUDES}
    # Set later in the top-level list than add_subdirectory(test), so spell it
    # out rather than relying on the variable. Only texture_atlas_test.cpp
    # needs it, and only for a header-only template.
    ${PROJECT_SOURCE_DIR}/application
  )

# Add top-level test directory so  gtest-all.cc can find its own include file
INCLUDE_DIRECTORIES (.)

SET (star_core_tests_SOURCES
      gtest/gtest-all.cc

      core_tests_main.cpp

      algorithm_test.cpp
      block_allocator_test.cpp
      blocks_along_line_test.cpp
      cellular_light_array_test.cpp
      ${PROJECT_SOURCE_DIR}/base/StarCellularLightArray.cpp
      btree_database_test.cpp
      btree_test.cpp
      byte_array_test.cpp
      clock_test.cpp
      color_test.cpp
      compression_test.cpp
      container_test.cpp
      encode_test.cpp
      file_test.cpp
      hash_test.cpp
      host_address_test.cpp
      image_scaling_test.cpp
      ref_ptr_test.cpp
      json_test.cpp
      json_intern_test.cpp
      flat_hash_test.cpp
      formatted_json_test.cpp
      line_test.cpp
      lua_test.cpp
      lua_json_test.cpp
      math_test.cpp
      multi_table_test.cpp
      net_states_test.cpp
      ordered_map_test.cpp
      ordered_set_test.cpp
      periodic_test.cpp
      poly_test.cpp
      random_test.cpp
      rect_test.cpp
      texture_atlas_test.cpp
      tooltip_layout_test.cpp
      hud_layout_test.cpp
      mobile_interface_scale_test.cpp
      serialization_test.cpp
      static_vector_test.cpp
      small_vector_test.cpp
      sha_test.cpp
      shell_parse.cpp
      string_test.cpp
      strong_typedef_test.cpp
      thread_test.cpp
      worker_pool_test.cpp
      variant_test.cpp
      vlq_test.cpp
    )
ADD_EXECUTABLE (core_tests
  $<TARGET_OBJECTS:star_extern> $<TARGET_OBJECTS:star_core>
  ${star_core_tests_SOURCES})
# zlib is the reference implementation for compatibility with existing saves
# and peers. The engine itself calls only zlib-ng's native, prefixed API.
FIND_PACKAGE(ZLIB REQUIRED)
TARGET_LINK_LIBRARIES (core_tests ${STAR_EXT_LIBS} ZLIB::ZLIB)
ADD_TEST (NAME core_tests WORKING_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY} COMMAND ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/core_tests)

SET (star_game_tests_SOURCES
      gtest/gtest-all.cc

      game_tests_main.cpp

      StarTestUniverse.cpp
      assets_test.cpp
      function_test.cpp
      item_test.cpp
      root_test.cpp
      server_test.cpp
      spawn_test.cpp
      stat_test.cpp
      system_world_test.cpp
      tile_array_test.cpp
      world_geometry_test.cpp
      universe_connection_test.cpp
    )
ADD_EXECUTABLE (game_tests
  $<TARGET_OBJECTS:star_extern> $<TARGET_OBJECTS:star_core> $<TARGET_OBJECTS:star_base> $<TARGET_OBJECTS:star_game>
  ${star_game_tests_SOURCES})
TARGET_LINK_LIBRARIES (game_tests ${STAR_EXT_LIBS})
ADD_TEST (NAME game_tests WORKING_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY} COMMAND ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/game_tests)

SET_TESTS_PROPERTIES(core_tests PROPERTIES
                     LABELS "NoAssets")

IF (STAR_PLATFORM_MOBILE AND STAR_PLATFORM_PC)
  SET(launcher_test_gui_libs ${STAR_EXT_GUI_LIBS})
  # Mapping/storage tests never initialize the optional desktop services.
  # Do not make them depend on Steam/Discord runtime libraries on macOS.
  LIST(REMOVE_ITEM launcher_test_gui_libs ${STEAM_API_LIBRARY} ${DISCORD_API_LIBRARY})
  ADD_EXECUTABLE(mobile_controls_tests
    $<TARGET_OBJECTS:star_extern> $<TARGET_OBJECTS:star_core>
    gtest/gtest-all.cc core_tests_main.cpp mobile_controls_test.cpp
    ../application/mobile/StarMobileControls.cpp)
  TARGET_LINK_LIBRARIES(mobile_controls_tests ${STAR_EXT_LIBS} ${launcher_test_gui_libs})
  ADD_TEST(NAME mobile_controls_tests WORKING_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
    COMMAND ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/mobile_controls_tests)
  SET_TESTS_PROPERTIES(mobile_controls_tests PROPERTIES LABELS "NoAssets" TIMEOUT 120)

  ADD_EXECUTABLE(launcher_support_tests
    $<TARGET_OBJECTS:star_extern> $<TARGET_OBJECTS:star_core>
    gtest/gtest-all.cc core_tests_main.cpp launcher_support_test.cpp
    ../application/mobile/StarMobileLauncherSupport.cpp)
  TARGET_LINK_LIBRARIES(launcher_support_tests ${STAR_EXT_LIBS} ${launcher_test_gui_libs})
  ADD_TEST(NAME launcher_support_tests WORKING_DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
    COMMAND ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/launcher_support_tests)
  SET_TESTS_PROPERTIES(launcher_support_tests PROPERTIES LABELS "NoAssets" TIMEOUT 120)
ENDIF ()
