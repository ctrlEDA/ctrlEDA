add_library(ctrleda_io STATIC
  src/BoardFile.cpp
  src/Fabrication.cpp
  src/Jobs.cpp
  src/Ipc2581.cpp
  src/Odb.cpp
  src/KicadBoardWrite.cpp
  src/KicadImport.cpp
  src/KicadSchematicWrite.cpp
  src/KicadLegacy.cpp
  src/CadstarBoard.cpp
  src/CadstarSchematic.cpp
  src/DiptraceBoard.cpp
  src/DiptraceSchematic.cpp
  src/EagleImport.cpp
  src/GedaImport.cpp
  src/GedaSchematic.cpp
  src/PadsBinaryBoard.cpp
  src/PadsBinarySchematic.cpp
  src/PadsImport.cpp
  src/PadsSchematic.cpp
  src/PcadImport.cpp
  src/PcadSchematic.cpp
  src/EasyEdaImport.cpp
  src/EasyPcBoard.cpp
  src/EasyPcFile.cpp
  src/EasyPcSchematic.cpp
  src/AllegroImport.cpp
  src/OrcadSchematic.cpp
  src/AltiumImport.cpp
  src/Outputs.cpp
  src/PartSource.cpp
  src/SheetLayout.cpp
  src/Blocks.cpp
  src/Merge.cpp
  src/Simulation.cpp
  src/SmithChart.cpp
  src/GerberView.cpp
  src/Specctra.cpp
  src/CadDrawing.cpp
  src/Dwg.cpp
  src/Style.cpp
  src/Stl.cpp
  src/ModelFile.cpp
  src/TextProject.cpp
  src/View3d.cpp
  src/View3dCut.cpp
  src/Neighbours.cpp
  src/PowerMap.cpp
)
add_library(ctrleda::io ALIAS ctrleda_io)

target_include_directories(ctrleda_io PUBLIC include)
target_link_libraries(ctrleda_io
  PUBLIC ctrleda::core
  PRIVATE nlohmann_json::nlohmann_json)
