# ctrlEDA

Free, open-source software for designing printed circuit boards on Windows, Linux and macOS. Two things have been in its core from the first day: an **autorouter** and an **MCP server**, through which an AI agent can do everything on a board (placement, nets, routing, rule checks, outputs).

Status: **usable, before version 1.0**. Schematics with hierarchical sheets and simulation, a board with manual routing, buses, differential pairs and length tuning, an autorouter, copper pours, design rule checks, a 3D view, libraries, current and temperature analysis of the board, import from KiCad, Altium, EAGLE and EasyEDA, boards of Allegro, schematics of OrCAD Capture, boards and schematics of DipTrace, CADSTAR, Easy-PC, DesignSpark PCB, PADS, P-CAD and gEDA, manufacturing outputs and an MCP server. The file format may still change between 0.x versions; older files keep opening.

Up to version 0.8.0 the program was called ctrlBOARD. Its files keep their extensions, `.ctrlboard` and `.ctrllib`.

- Specification and plan: [docs/SPECIFICATION.md](docs/SPECIFICATION.md)
- What is still to be done: [docs/OPEN.md](docs/OPEN.md)
- Example projects: [examples/](examples/README.md), also in the folder `examples` beside the installed program

## Structure

| Folder | What it holds | Depends on |
| --- | --- | --- |
| `libraries/` | Libraries that come with the program: the basic one with 3D models and the common parts of ctrlLIBRARY ([ctrlEDA_library](https://github.com/ctrlEDA/ctrlEDA_library)), a git submodule, as `examples` is: clone with `--recurse-submodules`. All other libraries are packs to download. | – |
| `core/` | The board (layers, nets, footprints, tracks, vias, copper pours, rules), exact copper outlines, connectivity; solids, mechanical parts, dimensions and collisions; the schematic and its nets. Plain C++20. | nothing |
| `io/` | `.ctrlboard` and `.ctrllib` files (JSON), project import from KiCad, Altium, EAGLE and EasyEDA, boards of Allegro, schematics of OrCAD Capture, boards and schematics of DipTrace, CADSTAR, Easy-PC, DesignSpark PCB, PADS, P-CAD and gEDA, DXF, SVG, 3D pictures and PNG, STL, Gerber and Excellon (writing and reading), ODB++, IPC-2581, Specctra, BOM, placement files, simulation with ngspice. | `core` |
| `step/` | Reading and writing STEP (Open CASCADE), reading VRML, finding 3D models. | `core`, Open CASCADE |
| `drc/` | Design rule checks. | `core` |
| `route/` | The autorouter. | `core` |
| `mcp/` | The Model Context Protocol server over the board. | everything above |
| `cli/` | `ctrleda-cli`, a tool without a window that runs the MCP server. | `mcp` |
| `app/` | The desktop application in Qt 6: board canvas, panels, MCP server over the open board. | everything above, Qt 6 |
| `tests/` | Unit tests (Catch2). | everything above |

A layer calls only the layers below it. Only `app/` uses Qt.

## Building

### Core, MCP server and tests (without Qt)

CMake 3.24+ and a C++20 compiler are enough (Visual Studio 2022, GCC 13+, Clang 16+, Xcode 15+).

```
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

### Application

Qt 6 is needed as well (modules Widgets, Svg, Network). Reading STEP files (3D models of parts) needs Open CASCADE; when CMake does not find it, the program is built without it and still shows the models already stored in libraries and boards.

```
cmake --preset qt -DCMAKE_PREFIX_PATH=<path to Qt, e.g. C:/Qt/6.10.0/msvc2022_64>
cmake --build --preset qt
ctest --preset qt
```

CI makes the packages when started by hand (Actions → CI → Run workflow) and for a version tag; they are among the artifacts of the run and, for a version, in the release:

- **Windows** – a folder (zip) and the installer `ctrlEDA-<version>-windows-x64-setup.exe`.
- **Linux** – `ctrlEDA-<version>-linux-x86_64.AppImage`: one file with Qt and Open CASCADE; `chmod +x` and run it.
- **Debian 13, Ubuntu 24.04 and newer** – `ctrleda_<version>_amd64.deb`: `sudo apt install ./ctrleda_<version>_amd64.deb`.
- **Fedora, openSUSE Tumbleweed** – `ctrleda-<version>-1.x86_64.rpm`: `sudo dnf install ./ctrleda-<version>-1.x86_64.rpm` or `sudo zypper install --allow-unsigned-rpm ./ctrleda-<version>-1.x86_64.rpm`. Both packages hold the same files as the AppImage, in `/opt/ctrleda`; they add the menu entry, the file type `.ctrlboard` and the commands `ctrlEDA` and `ctrleda-cli`. They are not signed.
- **macOS** – `ctrlEDA-<version>-macos-arm64.dmg`: drag ctrlEDA.app to Applications. It is not signed with an Apple account, so open it the first time with a right click → Open.

## The window

| Action | How |
| --- | --- |
| Pan | right or middle mouse button |
| Zoom | wheel; the point under the cursor stays in place |
| Whole board | Home |
| Select | click; S switches to the Select tool |
| Move a part | drag with the left button (0.05 mm grid) |
| Rotate by 90° | R |
| Flip to the other side | F |
| Delete | Delete |
| Draw a track | X, then click a pad, a via or the end of a track; V places a via and changes the layer; F finishes the rest; Esc or the right button ends it |
| Place a footprint from the library | A |
| Fields of a part | the table in the Properties panel; the last empty row adds a field, an empty value removes it |
| Autorouter | F9 |
| Design rule check | F10 |
| Undo, redo | Ctrl+Z, Ctrl+Y or Ctrl+Shift+Z |
| 3D and back to 2D | Alt+3 (or 3) and 2, or the 3D button |
| 3D: turn the view | drag with the left button beside the parts |
| 3D: move a part or a mechanical part | drag with the left button |
| Dimension | D, then click the first and the second thing (part, enclosure, board) near the edge to measure from; with Shift the height. A double click on a dimension gives it a value and moves the part |
| Collision check | F11 |

The default keys are those of KiCad. They can be changed in the settings, which also offer the keys of Altium Designer and EAGLE and the original keys of ctrlEDA.

**3D** is the same board, not a separate viewer: the button switches the canvas and the view stays in place. The 3D menu inserts an enclosure from the library, an enclosure made to measure or an STL model (not shown in 2D and never sent to production), adds dimensions between the board, parts and mechanical parts, and checks collisions. In 3D a part is its model from a STEP file; assign it in Properties or in the library editor. A part without a model is not drawn in 3D. "3D models from the library" adds models to the parts of older boards.

The **Schematic** tab is the schematic editor. The same keys work there as on the board:

| Action | How |
| --- | --- |
| Place a part | A, search in the library, then a click for each one; R rotates, Esc ends |
| Wire | W or X; a click starts it, the next click makes a corner; it ends on a pin or a wire, with a double click or Esc |
| Bus | B |
| Net name | L, then click a wire or a pin |
| Move | drag; the wires on the pins go with the part |
| Rotate, mirror, delete | R, F, Delete |
| Edit a part | double click: reference, value, footprint |
| Schematic check | F10 |
| Update the board | F8 |

Panels: Layers (the eye shows or hides a layer, the selected row is the layer you draw on), Nets (a click highlights the net), Properties of the selected part, Problems (a click shows the problem on the board). The language and the colour scheme are in the View menu.

The **Library** tab edits footprints and symbols. The list with the search is on the left (your own parts are bold and first), the drawing in the middle, the table of pads or pins on the right. Move a pad or a pin by dragging or type it in the table; "Pads in a pattern" adds a row, two rows or four sides at once, "Rectangle from a pin list" makes a symbol from text. Saved parts go to your own library (`own.ctrllib` in the data of the program); the libraries that come with the program are not changed.

### An AI agent over the open board

Once started, the application listens at the address shown in the status bar, by default `http://127.0.0.1:8765/mcp` (this computer only). An agent that connects there works on the board open in the window: its changes are seen at once and can be undone with Ctrl+Z.

Only an agent that sends the key is let in. **Tools → AI Agent (MCP)**, or a click on the address in the status bar, shows the address, the key and the finished entry for the settings of an MCP client; a new key can be made there (the old one stops working) and access can be turned off:

```json
{
  "mcpServers": {
    "ctrleda": {
      "type": "http",
      "url": "http://127.0.0.1:8765/mcp",
      "headers": { "Authorization": "Bearer KEY" }
    }
  }
}
```

## Working through MCP

Without a window: `ctrleda-cli mcp` runs the MCP server on standard input and output, with its own board in memory. An MCP client that starts local programs takes it like this:

```json
{
  "mcpServers": {
    "ctrleda": {
      "command": "C:/path/to/ctrleda-cli.exe",
      "args": ["mcp"]
    }
  }
}
```

Lengths are in millimetres, X goes right, Y up, angles counter-clockwise.

| Tool | What it does |
| --- | --- |
| `board_new`, `board_open`, `board_save`, `board_info` | New board, open, save, overview of the board and its nets. |
| `board_outline_set`, `screw_holes_add`, `edge_connector_add`, `footprint_to_edge` | Board outline or cut-out (rectangle, circle, polygon, corner radius), screw holes, an edge connector (PCI Express x1 to x16 or your own) with its tongue in the outline, a part to the board edge. |
| `kicad_project_import`, `altium_project_import`, `eagle_project_import`, `easyeda_project_import`, `cadence_project_import`, `diptrace_project_import`, `cadstar_project_import`, `easypc_project_import` | A whole project from another program, schematic and board; from EasyEDA both Standard (.json, .zip) and Pro (.epro, .epro2). |
| `power_rail_set`, `power_rail_list`, `part_heat_set`, `power_analyse` | Supplies and the current of parts; voltage drop, current density and board temperature as numbers, findings and a picture. |
| `logo_add` | A logo from a picture (PNG, JPEG, BMP, GIF, SVG) on the silkscreen, mask or another layer. |
| `export_pins` | Microcontroller pins from the schematic as a header `board.h` (Arduino, ESP-IDF, STM32 HAL, Pico SDK, AVR) or JSON. |
| `rules_set` | Board rules: clearances, widths, vias, limits of the manufacturer, rules with conditions in the language of KiCad and the severity of findings. |
| `net_class_set`, `net_class_remove` | Net classes with their own clearance, track width and via. |
| `library_import_kicad`, `library_open`, `library_save`, `library_list` | Footprint library: import from KiCad, the own format `.ctrllib`. |
| `library_categories`, `part_info` | Categories of parts, footprints and 3D models; a part as a whole (symbol + footprint + 3D model). |
| `footprint_define` | Your own footprint from a list of pads. |
| `footprint_place`, `footprint_update`, `footprint_remove`, `footprint_list` | Parts on the board with their value and fields for the BOM; `locked` locks a part. |
| `sch_annotate` | Numbers the parts of the schematic: the new ones, or all again from the top left; the footprints on the board follow. |
| `keepout_add`, `keepout_remove` | An area without copper: pours avoid it, the autorouter puts nothing there, the check reports tracks in it. |
| `teardrops_add`, `teardrops_remove` | Teardrops: wider copper where a track ends in a pad or via. |
| `footprint_align`, `footprint_distribute`, `footprint_array` | Align parts by an edge or the middle, space them evenly, make an array of copies. |
| `symbol_list`, `symbol_define`, `symbol_import_kicad` | Schematic symbols: built-in (R, C, L, D, LED, GND, PWR), a rectangle from a pin list, import from KiCad. |
| `sch_place`, `sch_update`, `sch_remove` | Parts in the schematic. |
| `sch_wire`, `sch_wire_line`, `sch_label`, `sch_connect`, `sch_erase` | Wires and buses (`bus`), their width, colour and line type, labels, joining pins by a net name, erasing. |
| `sch_bus_alias` | Bus alias: a name for a group of signals (`CTRL` = `EN PG`), valid in the whole schematic. |
| `sch_text`, `sch_no_connect` | A note on the sheet, a mark for an unconnected pin. |
| `sch_sheet` | Title block (title, number, revision, date, author, company), paper and frame. |
| `sch_sheet_split` | Moves what does not fit into the frame of the sheet to new sheets, joined by pins. |
| `sch_sheet_add`, `sch_sheet_enter`, `sch_sheet_remove` | Hierarchical sheets: a box with pins for another sheet, moving between sheets, removing. |
| `sch_info`, `render_schematic_svg` | State of the schematic (parts, nets, problems) and its picture. |
| `sch_to_board` | From the schematic to the board: new parts below the board, those already there stay in place. |
| `net_connect`, `netlist_import_kicad` | Pins to a net by hand, or parts and nets at once from a KiCad netlist. |
| `zone_add`, `zone_remove` | A copper pour of one net on a layer; it is filled again after every change. |
| `vias_stitch` | Vias that join the pours of a net, or a row of vias that guards tracks. |
| `barcode_add`, `barcode_list` | QR codes, Data Matrix, Code 128 and Code 39 on the board. |
| `parts_table` | Values, footprints and fields of all parts: read, filtered, grouped and changed at once. |
| `pins_swap` | Two pins or two alike units of a part change places in the schematic and on the board. |
| `block_save`, `block_list`, `block_insert` | Reusable blocks: a piece of a design with its placement and tracks. |
| `board_merge` | Another version of the board is put into this one, part by part. |
| `track_add`, `via_add`, `unroute` | Tracks and vias by hand, removing tracks. |
| `inner_pads_unused` | Pads on inner layers only where a track or a pour comes to them. |
| `autoroute` | Routes the open connections. |
| `drc_check`, `airwires` | Rule check and the list of missing connections. |
| `render_svg` | A picture of the board. |
| `mech_add`, `mech_update`, `mech_remove`, `mech_list` | Mechanical parts seen only in 3D: a block, an enclosure made to measure, an STL model. |
| `enclosure_boards` | Several boards in one enclosure: which place this board takes, the other boards, the connectors that belong to the enclosure (`save_as`). |
| `dimension_add`, `dimension_set`, `dimension_remove`, `dimension_list` | Dimensions between the board, parts and mechanical parts; a value moves the thing at its end, and with `hold` it is kept when other things move. |
| `models_from_library` | Gives the parts on the board the 3D models of the library. |
| `collisions_check` | Collisions of part bodies, enclosure, models and board. |
| `render_3d` | A 3D picture of the board in PNG, from any angle, with a section and transparency. |
| `export_fabrication` | Everything for production into one folder: Gerber, Excellon, BOM, placement files. |
| `export_bom`, `export_placement` | The BOM (CSV) and the placement file (CSV or `.pos` for OpenPnP) one by one, also as JLCPCB, PCBWay, Seeed Fusion, NextPCB, Elecrow and Eurocircuits want them. |
| `selection_get` | What the person at the window looks at and has selected. |
| `undo`, `redo` | A step back and forward. |

The table is a selection; the server gives the whole list (over 140 tools) with their inputs through `tools/list`.

The usual way of an agent: `board_new` → `library_import_kicad` → schematic (`sch_place`, `sch_connect`, `sch_info`, `sch_to_board`) or `netlist_import_kicad` (or `footprint_place` and `net_connect`) → `footprint_update` → `zone_add` for GND and supplies → `autoroute` → `drc_check` → `render_svg` → `export_fabrication`.

## Libraries

ctrlEDA has its own library format (`.ctrllib`: footprints and symbols, one line per part). Every part has fields, and more can be added: manufacturer, order number, datasheet, parameters, licence.

- The **basic library** is in the program itself: chip parts, SOT, SOIC, TSSOP, QFN, pin headers, mounting holes.
- With the program come the basic library with 3D models and the **common parts** (1,220 symbols, 470 footprints).
- Everything else is a **library pack**, and everybody downloads those they want with File → Library Packs from [ctrlEDA_library](https://github.com/ctrlEDA/ctrlEDA_library): STM32, Espressif, NXP MCX, power modules, GaN, DIL and hybrid modules, open hardware projects and Würth Elektronik (about 18,000 symbols and 7,500 footprints).
- Licences and origin: [libraries/README.md](libraries/README.md).
- Other KiCad libraries are converted with `ctrleda-cli convert-kicad <folder> -o library.ctrllib`.
- Search: `symbol_list` and `library_list` take several words and look in the parameters too (for example "0603 green" or "WE-PD 10uH").

## Boards in git

Git can put two versions of a board together part by part, instead of line by line:

```
git config merge.ctrleda.driver "ctrleda-cli merge %O %A %B -o %A"
echo "*.ctrlboard merge=ctrleda" >> .gitattributes
```

What both sides changed differently is reported as a conflict and the own side is taken; Git → Merge the Board with Another Version lets you choose.

## Appearance

Drawings have their own colours (copper orange and turquoise copper on a slate board, the schematic in graphite and blue) and the technical font osifont to ISO 3098 (TGL 31034 can be chosen too). In the window both are changed in View → Appearance, in pictures through MCP with `colours` and `font`. The former colours are there as "Classic". Font files belong in `app/resources/fonts/` or in the folder `fonts` beside the program. Texts on the board can also use an outline font: DejaVu Sans comes with the program (Bitstream Vera licence, `core/fonts/LICENSE-DejaVu.txt`), read by stb_truetype (public domain / MIT, `core/src/third_party/stb_truetype.h`). Copper pours are computed with Clipper2 (Boost Software License, `core/src/third_party/clipper2/LICENSE`).

## Manufacturing outputs

`export_fabrication` writes into a folder:

- Gerber (RS-274X with X2 attributes) for every copper layer, solder mask, paste, silkscreen and the board outline
- Excellon drilling, plated and non-plated holes apart
- the BOM `-bom.csv`
- placement files: `-placement.csv` and `-top.pos`, `-bottom.pos` for OpenPnP (File → Import Board → KiCAD .pos)

Further outputs: ODB++ (`export_odb`), IPC-2581 (`export_ipc2581`), STEP (`export_step`), DXF (`export_dxf`), Specctra DSN for another autorouter (`export_dsn`), a SPICE netlist (`export_spice`), a project of KiCad 6 to 9 (`export_kicad`) and PDF from the window.

## Autorouter

- It routes on a grid (0.1 mm by default) in eight directions, over all copper layers, with vias.
- Everything it adds keeps the clearances, widths and the distance from the board edge. The rule check after routing is clean; tests verify it.
- Tracks and vias drawn by hand stay in place and are continued.
- When a connection does not fit, it is pulled through finished ones, which are ripped up and routed again another way.
- Cells that connections fought over are remembered and made dearer, so the connections spread over different ways.
- After routing, every finished connection is pulled once more with all the others in place, and the shorter way is kept.
- A net with a pour is connected by a short track and a via into the copper at every pin, before the signals. Signals avoid a layer with another net's pour so they do not cut it.
- Mounting holes are avoided.
- A connection that could not be made comes back with the reason (which pin and why), so a part can be moved, a layer added or a rule changed before trying again.

## Licence

GPL-3.0, see [LICENSE](LICENSE). What the program has from others and under which licence: [packaging/licenses/THIRD-PARTY.md](packaging/licenses/THIRD-PARTY.md); packages carry it in the folder `licenses`.
