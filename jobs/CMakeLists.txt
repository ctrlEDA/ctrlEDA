add_library(ctrleda_jobs STATIC
  src/Run.cpp
)
add_library(ctrleda::jobs ALIAS ctrleda_jobs)

target_include_directories(ctrleda_jobs PUBLIC include)
target_link_libraries(ctrleda_jobs
  PUBLIC ctrleda::core
  PRIVATE ctrleda::io ctrleda::drc ctrleda::step nlohmann_json::nlohmann_json)
