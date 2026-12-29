find_package(Catch2 3 CONFIG QUIET)
if(NOT Catch2_FOUND)
  include(FetchContent)
  FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.5.4
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(Catch2)
  list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
endif()

add_executable(ctrleda_tests
  main.cpp
  test_geometry.cpp
  test_board.cpp
  test_shape.cpp
  test_power.cpp
  test_logo.cpp
  test_pins.cpp
  test_easyeda.cpp
  test_io.cpp
  test_drc.cpp
  test_stitch.cpp
  test_blocks.cpp
  test_merge.cpp
  test_barcode.cpp
  test_ellipse.cpp
  test_smith.cpp
  test_kicad_export.cpp
  test_like_kicad.cpp
  test_text_boards.cpp
  test_text_schematics.cpp
  test_allegro.cpp
  test_orcad.cpp
  test_diptrace.cpp
  test_cadstar.cpp
  test_easypc.cpp
  test_layer_forms.cpp
  test_weights.cpp
  test_directives.cpp
  test_chains.cpp
  test_jobs.cpp
  test_partsource.cpp
  test_pads_binary.cpp
  test_fabrication.cpp
  test_router.cpp
  test_schematic.cpp
  test_zones.cpp
  test_3d.cpp
  test_surfaces.cpp
  test_mcp.cpp
  test_consistency.cpp
)
target_link_libraries(ctrleda_tests PRIVATE ctrleda::core ctrleda::io ctrleda::drc ctrleda::jobs ctrleda::step ctrleda::route
  ctrleda::mcp nlohmann_json::nlohmann_json Catch2::Catch2)

ctrleda_utf8_paths(ctrleda_tests)
target_compile_definitions(ctrleda_tests PRIVATE CTRLEDA_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")

include(Catch)
catch_discover_tests(ctrleda_tests PROPERTIES SKIP_RETURN_CODE 4)   # what Catch2 returns when a test is skipped
