# Changes by version

Versions are numbered MAJOR.MINOR.PATCH. Before version 1.0, MINOR means new features and PATCH fixes; the file format may change between MINOR versions. Up to 0.8.0 the program was called ctrlBOARD. The entries of the older versions are shortened; the full original texts are in the history of this file.

## Unreleased

### A new name: ctrlEDA
- **The program was called ctrlBOARD, now it is ctrlEDA.** The repositories are in the organization [ctrlEDA](https://github.com/ctrlEDA): the program in `ctrlEDA`, libraries in `ctrlEDA_library`, examples in `ctrlEDA_example`.
- **Files stay as they are:** boards keep the extension `.ctrlboard` and libraries `.ctrllib`; they open without conversion.
- **At the first start** the program takes over the settings, your own parts, library packs, plugins and copies for recovery. Projects in `Documents/ctrlBOARD` stay where they are.
- **The Windows installer** replaces the old program and its shortcuts.
- Environment variables begin with `CTRLEDA_` instead of `CTRLBOARD_`, the command line tool is `ctrleda-cli`. In an MCP agent the server is to be added under its new name; the address and the key stay.
- **The window for AI agents** gives the finished settings for any MCP client.
- The documentation is in English.

### Fixed sheets from A4 to A0
- **The frame of a sheet has a fixed size**: A4, A3, A2, A1 or A0 (A5, the US papers and a size of your own are still there for boards from other programs). The sheet that grew with the drawing and had any size is gone. A new sheet is A4, in the window and for agents.
- **What does not fit goes to a further sheet**: Schematic → Move What Does Not Fit to New Sheets; Sheet and Frame offers it when the chosen paper is too small. What is wired together or has a drawn frame around it stays together. Net names used on both sides become pins of the box with arrows by what the parts do, and the circuit is compared before and after.
- **The check says what lies outside the frame**, on which sheet and how much.
- **Older boards**, and schematics of EAGLE, Altium and EasyEDA, open on the smallest paper from A4 to A0 that holds the drawing.
- For agents: `sch_sheet_split`, and an answer that says `outside_frame` when the drawing is larger than its paper.

### What KiCad has and ctrlEDA had not
- **Rules with conditions**: Board Setup → Rules with Conditions. A window puts a rule together (what it limits, by how much, for which net, class, area or part), and its text is the language of KiCad: `.kicad_dru` files are read, and rules come with an imported KiCad project.
- **More checks** of the schematic and the board, each with a severity of its own: pins by their kind, parts that differ from the library, a schematic that differs from the board, spokes of pours, holes, texts, courtyards and more. A few that KiCad reports are left out until switched on, and the comparison of board and schematic too.
- **Stitching and guard vias**: Board → Stitching and Guard Vias: in a grid, shifted or at random, all over the board, in a pour, or beside tracks. They are kept by name, changed and laid anew.
- **Copper thieving**: a pour filled with dots, for even plating.
- **Stacked micro vias and back drills**, with drill files of their own for the manufacturer.
- **Table of All Parts**: values, footprints and fields of the whole design in one table, equal parts in one row, copying, pasting and CSV.
- **Pins, Pads and Swapping**: two pins or two alike units change places in the schematic and on the board; a pin gets pads of other names.
- **Net chains**: Board Setup → Net Chains. Nets that carry one signal through resistors, capacitors or coils in series are one chain from pad to pad; Find Chains offers them. Rules with conditions hold a chain to a length or a time, keep its branches short and ask for copper under it, all of it or that of a net. The chains and their rules come with an imported KiCad project.
- **Tuning profiles**: how wide tracks are on each layer, how far apart in a pair, and how fast a signal runs in them, through vias and over parts in series, as the manufacturer or a field solver says. A net class names its profile; a button fills one in from the layers of the board.
- **Jobs**: File → Export → Jobs. What is checked and written for a board is set once and kept with it: checks, Gerber and drill files, lists, IPC-2581, ODB++, STEP, DXF, netlists, statistics, PDF, SVG and 3D pictures, copies and commands of your own. An output runs some of them and puts the files into a folder or one ZIP file. `ctrlEDA --jobs board.ctrlboard` and `ctrleda-cli jobs` run them without a window, for a server that builds every version. Job sets of KiCad (`.kicad_jobset`) come with a project or are read by themselves. Commands run only when you allow them.
- **Parts from a database or a server**: File → Parts from a Database or a Server. A company's table of parts - SQLite, any database over ODBC, Access, or a server with KiCad's HTTP interface - becomes parts of the library: each row names a symbol and gives footprint, value and fields. A window chooses the table and its columns. The parts are fetched when the program starts and kept, so they are there without the database too. The files are those of KiCad (`.kicad_dbl`, `.kicad_httplib`). Nothing is ever written to the database.
- **A project for KiCad**: File → Export → Export KiCad Project writes the whole design for KiCad 6, 7, 8 or 9: the board, a schematic file for every sheet, net classes and rules. What that version cannot hold is told in a list. Also `ctrleda-cli export-kicad` and, over MCP, `export_kicad`. Files that are there already are written over only when you say so.
- **Imported KiCad boards** keep their groups, also groups in groups, and tracks and vias that are locked.
- **Ellipses** on the board, on the sheet, in footprints and symbols, as the outline of the board and as cutouts: drawn with two clicks or by numbers, turned, whole or a part of one. Those of KiCad 11 come over.
- **Polar grid and polar coordinates**: View → Grid → Polar Grid lays rings and rays round the grid origin, and what is drawn and placed lands on them; View → Polar Coordinates shows the place of the mouse as a distance and an angle.
- **Collisions by the true shape of everything**: parts read from STL files are compared by their own surface with the components, with each other and with the other boards of the enclosure, not with the box around them; the board by its outline and its cutouts. A part wholly inside another one is found too. Scans of 100 000 triangles take a moment.
- **KiCad pads drawn of several pieces** come over whole: the anchor, polygons, lines, arcs, circles, rectangles and curves laid over each other, holes in them too; until now only the largest polygon was taken. Pieces that do not hang together become pads of the same name. Pads with dents and holes are drawn exactly in 3D.
- **Several tracks along a line drawn by hand**: with the button held the way of all tracks of a bundle is drawn freely, as it was possible for one track. With round corners switched on, a bundle turns in arcs around one middle, so that the tracks keep their distance.
- **The autorouter is faster**, about twice on three of the six dense boards it is measured on. Before it looks for a way it looks at the board from afar - where there is a wall, a pour of another net or a layer to be avoided - and then goes where the way will be instead of over the whole board; the ways it finds cost the same. Of the pours only the layers on which something changed are poured again. A part of the time saved goes into more tries for the last connections.
- **Pouring copper is faster** on boards with many tracks: their outlines are no longer put together twice.
- **More STEP files are read:** a 3D model whose product has no context or whose solid has no name was refused as damaged though its shapes are whole. Among the 7,489 models of Würth Elektronik 41 were.
- **Würth Elektronik converted again** (library packs): rounded pads, arcs, line widths, the corrections of the manufacturer up to 24 December and order numbers. File → Library Packs offers the update.
- **The autorouter finishes dense boards.** What is still open at the end is forced through one connection at a time: only the pieces of tracks in its way are taken out and laid around it, and the board goes back when that leaves more open than before. Four such tries run side by side on as many cores as there are. When that is not enough, a finer grid may now move what the first one laid. Of the 205 to 292 connections of the hardest examples 0 or 1 stay open instead of 1 to 12. Stop keeps the best board found.
- **Pads that reach beyond the edge of the board**, as on a module soldered by its edge, are joined by the autorouter; it held them for walled in. Tracks and vias of its own that end on nothing are shortened or taken away.
- **Libraries to choose:** with the program come only the basic and common parts. STM32, Espressif, NXP, GaN, power modules, DIL, open hardware projects and Würth Elektronik are packs: File → Library Packs, where several can be marked and installed at once and the content of a pack is told. The status bar points there until the window was opened once. Projects carry the parts they use and open as before. After an update from an older version, install the packs you want to keep using.
- **KiCad 10:** pins drawn on one spot and written as one with several numbers (`[1,2,36-53]`) are pins of their own after the import; their pads were not connected before. Libraries converted earlier are put right when they are read.
- **Packages for Linux:** a `.deb` for Debian 13 and Ubuntu 24.04 or newer and an `.rpm` for Fedora and openSUSE, beside the AppImage. They bring the menu entry, the file type of boards and the commands `ctrlEDA` and `ctrleda-cli`.
- **`ctrleda-cli mcp` finds the libraries of the program** also when it is started through PATH or a link; before, it had to be called with its full path.
- **A catalogue of plugins.** Tools → Plugins → Plugin Manager has a second tab, Catalogue: plugins are read from a list in the repository of ctrlEDA, fetched, compared with their checksum and installed with one click; a newer version is offered the same way. A plugin can also be installed from a ZIP archive.
- **Plugins for the schematic.** A plugin says whether it works on the board or on the schematic, and that page is shown when it starts; its tools begin on the sheet that is open. The new MCP tool `selection_get` tells plugins and AI agents what is selected in the window. Two plugins are in the catalogue: Board Stamp and Part List on the Sheet.
- **STEP files of boards whose holes run into each other**, into a cut-out or over the edge (castellated holes) have a proper solid of the board; before, the bounds of the plate crossed and a CAD program could refuse it.
- **STEP files with real surfaces and solids.** Components used to go into the STEP file as thousands of triangles, because libraries keep models as triangles. Now the flat faces, cylinders, cones, spheres and rounded edges they were made of are found again, with round edges between them, and closed bodies are solids, hollows included: a mechanical CAD program can measure a pin, put an axis into a hole and work out volumes. It works for the models already in libraries and boards. Free-form surfaces stay flat faces. New models from STEP files also keep which side of a face is outside.
- **The autorouter makes more connections on dense boards.** A net that cannot be completed keeps the connections there is room for; before, one pin without a way out cost the whole net. Such pins are found at once and named: "no way out of U1.39 for a 0.127 mm track past the copper around". The nets agree on their ways better, short tracks into the pours give way to signals and are joined again, and when taking nets out leads nowhere, the best board found is kept. On the example ctrl32 eval S3 52 connections of 278 stay open instead of 181, on openESC 30 × 30 11 of 287 instead of 41.
- **Better automatic placement on dense boards.** After single parts have been moved, all of them are moved about at once, first freely and with overlaps, then less and less, until each has a place of its own; what comes out no better is taken back. On four example boards of 117 to 401 parts the straight connections are 15 to 39 % shorter and cross 40 to 62 % less than before. It takes seconds now, so a window shows how far it is, and Stop keeps the best places found until then.
- **Libraries are there at once**: the program finds the parts of its libraries when it starts and reads each when it is used first. The 7200 parts of the libraries that come with it take a tenth of a second instead of three, and about half the memory.
- **Bills of materials and placement files for more assemblers**: Seeed Fusion, NextPCB, Elecrow and Eurocircuits beside JLCPCB and PCBWay, each with the columns it asks for, and a list of part numbers and quantities to order from a supplier. In the window of the bill of materials, in job sets and for agents.
- **Pushing tracks aside is much faster**: a push, a drag of a track or a corner, a meander that makes room and the lengths of a group are tried on the tracks alone, no longer on copies of the whole board. On boards of 1200 to 2000 tracks a push takes half a millisecond on average instead of 7 to 20. What it does is the same.
- **KiCad projects with several sheets at the top** (KiCad 10) are imported whole: each is a box on one sheet above them, and their nets keep the names KiCad gives them. So far only the first was read. A schematic called otherwise than its project is found too.
- **One drawing on different sheets**: a sheet can repeat a sheet that has its box elsewhere in the schematic (Add Sheet offers it by its path, an agent names the path), not only one beside it. What is drawn on one is on all of them, each with references of its own. A KiCad file used under different sheets is imported as one drawing and written back as one file. A sheet cannot be put into itself, and a pasted sheet or design block is a drawing of its own.
- **A field deleted on the board is deleted in the schematic** too when the schematic is updated from the board. A field added to the schematic since the board was last brought in line with it stays there.
- **Dimensions that are kept**: a dimension between the board, parts and mechanical parts can hold its value. When one of the things moves, by hand, by a typed number or by an agent, the other follows; the board and what is locked stay. A value that contradicts others is refused, and a held dimension that can no longer be kept turns red and is named in the status bar. A click on the copper or hole of a pad in 3D measures from that pad.
- **Dielectrics that depend on the frequency**: a dielectric of the build of the board can say its loss tangent and the frequency its figures were measured at; it then changes with the frequency after Djordjevic and Sarkar, as in KiCad 11. With the frequency of the signals (Board Setup, Layers) impedances, delays and the lengths by time are counted with the dielectrics as they are there. The calculators tell a track of the board as a line at a frequency: impedance, delay, wavelength, losses in the copper and in the dielectric. The build (stackup) of KiCad boards is imported now, sheets of one dielectric put together.
- **A Smith chart** (Board > Smith Chart...): a load, the coils, capacitors, resistors, lines and stubs between it and the source, each drawn as the way it makes, and every way to match the load with two parts; Touchstone files of measurements (.s1p, .s2p ...); what the sources of an AC simulation look into. The mouse reads impedance, VSWR and return loss; the chart is saved as SVG. For agents: the tool `smith_chart`.
- **Lengths inside the package**: a pad can say how far, or how long in picoseconds, it is from it to the chip, and the length of its net counts it.
- **Reusable blocks**: a piece of a schematic with its placement and tracks is kept and inserted into other designs.
- **Lengths matched by delay** in picoseconds, and through parts in series.
- **Two versions of a board put together**: Git → Merge the Board with Another Version, `ctrleda-cli merge`, and as the merge driver of git. What both changed differently is chosen in a table.
- **QR codes, Data Matrix, Code 128 and Code 39** on the board; the text can follow the name and the revision.
- **Wires that hop over others** where they cross without being joined: Line Widths, "Arc over a wire that is only crossed".
- **Pads and vias with another shape on some layers** (padstacks): on all inner layers, on the far side, or on one layer; also none at all. Set in the library editor under Other Layers and in the properties of a via. The checks, pours, the autorouter, the 3D view, Gerber, ODB++, IPC-2581 and Specctra take each layer as it is; they come over from KiCad, Altium, PADS, CADSTAR and Easy-PC.
- **Several parts open at once** in the library editor, each in its tab.
- **Boards of PADS, P-CAD and gEDA**: File → Import, or simply open the file. PADS Layout as it saves its board (`.pcb`, eight of its versions) or exported as ASCII (`.asc`), P-CAD saved as ASCII and gEDA pcb (`.pcb`); the nets of the copper of gEDA are worked out from what touches what.
- **Schematics of PADS Logic, P-CAD and gEDA**: PADS Logic as it saves its schematic (`.sch`, the last of its versions), and all of them exported or saved as text (`.txt`, `.asc`, `.sch`), with symbols, values, footprints, fields, pages and sheets in sheets. The board and the schematic of one name in one folder come as one project. The text of PADS Logic from version 5 to VX, also as Pulsonix writes it; gEDA gschem and Lepton EDA with the symbols of the project, of an installed gEDA, or 39 standard ones the program brings. Where the file lists the pins of its nets (PADS, P-CAD), the nets of the drawing are compared with that list and every difference is told.
- **Boards of Cadence Allegro and OrCAD PCB Editor** (`.brd`, saved by version 16.0 to 19.0): parts, nets, tracks with arcs, vias, pours, keepouts, the outline, texts and the constraint sets of nets. The file is read as it is, without Allegro.
- **Schematics of OrCAD Capture** (`.dsn`): sheets, blocks used more than once with the references of each use, parts with their fields and footprints, supplies, ports, buses, pictures and texts. Older files (Capture 7 to 10.5) are read as well as those of Capture 16 and 17. The nets of the drawing are compared with those the file keeps, and every difference is told. A schematic of Capture and a board of Allegro with one name in one folder come as one project.
- **Boards and schematics of DipTrace** (`.dip`, `.dch`), checked with files of format versions 31 to 60: parts turned by any angle, tracks, vias, pours, planes, texts and classes of nets; sheets with symbols, fields, datasheets, wires, buses and net ports. The nets of the drawing are compared with those the file lists, and every difference is told. A board and a schematic with one name in one folder come as one project.
- **Boards and schematics of CADSTAR** from its archives (`.cpa`, `.csa`): layers and planes, parts with the pins their part gives them, routes with arcs and changes of width as CADSTAR draws them, vias, poured copper, areas, documentation symbols; sheets with gates, swapped pins, supplies, signal references and buses. The nets of the drawing are compared with those of the file.
- **Projects of Easy-PC and DesignSpark PCB** (`.prj`, `.pcb`, `.sch`): layers and what they open, parts with the pins their component gives them, pads with shapes of their own on some layers, routes with arcs, blind vias, poured copper, planes, areas, texts; sheets with gates, supplies, buses and fields. The nets of the drawing are compared with those of the file.
- **Pads on inner layers only where they are needed**: Board → Unused Pads on Inner Layers, or in the properties of a via. Tracks and pours have more room, and Gerber, ODB++ and IPC-2581 carry only the pads that stay. Taken over from KiCad and Allegro.
- **Texts in the SVG picture of a board** stand where they do on the board: aligned, as wide and as thick as they are made.
- For agents: `cadence_project_import`, `diptrace_project_import`, `cadstar_project_import`, `easypc_project_import`, `inner_pads_unused`, `text_board_import`, `vias_stitch`, `parts_table`, `pins_swap`, `block_save`, `block_list`, `block_insert`, `board_merge`, `barcode_add`, `barcode_list`, and more in `rules_set`, `via_add`, `zone_add`, `zone_set` and the tools for lengths.
- **Pins Together**: Board Setup says for every two kinds of pins whether they may be joined: fine, a warning or an error. The table of a KiCad project comes over where it was changed there.
- **Two more checks**: copper that runs out into a sharp point which may come loose, and a footprint that says it is soldered on the surface or through holes while its pads say otherwise (off by default).
- **What a pad is for**: castellated, for heat, a test point, a mark, press-fit, mechanical. The edge of the board may go through a castellated pad. It is a column of the pads in the library editor, and comes with an import of KiCad.
- **Filled shapes of copper keep their corners**: they were rounded by half the thinnest stroke.
- **Net classes written on the sheet**: a text with "Net class of the wire it stands on" gives its net, or all nets of a bus, a class on the board.
- **Rule areas**: a frame or a polygon on the sheet gives the nets in it a class, its parts a class of parts, or leaves its parts out. Around the box of a sheet it speaks of the parts on that sheet.
- **Classes of parts** for rules with conditions, `A.hasComponentClass('POWER')`: by the field Component Class, by a rule area, or in Board Setup by reference, footprint, side, sheet, field or a condition. They come with an import of KiCad.
- **Import of KiCad**: what a board file says of its parts (part number, manufacturer and other fields) is taken too, also without a schematic.

### Checked against KiCad's own test designs
- **Nets of a KiCad schematic**: compared with the netlists KiCad keeps for its tests, and now the same. Entries of two signals that leave a bus at one point stay two nets; a bus goes into a sheet under another name; a bus with a global name joins sheets; a name with a line over it, `~{RST}`, is no bus; a plain name of the top sheet stays apart from a global one spelled the same; supplies that hold on their own sheet only; references of a sheet used twice in files of KiCad 6; net names made of a field of the sheet.
- **Pads of a KiCad board**: copper that stands beside its hole is where it belongs, and pads with a shape of their own on the back are no longer mirrored. On the OpenESC boards of the examples 24 pads each stood up to 0.6 mm off.
- **Schematic check**: marks for open pins count for the whole net and are told where the net joins pins after all; net names no pin is on, supply symbols on nothing, stacked pins left open, names written almost the same (`5K5V` and `5.5KV`), ends of wires off the grid.
- **Rule check**: copper drawn in a footprint, net ties, openings of the mask over copper of other nets, holes in the room of another part, an outline that crosses itself, a hole too deep for its width, micro vias through a core, pieces of pours that are joined to nothing, texts with `${DRC_ERROR}`, and more: 79 kinds of findings, each with a weight of its own.
- **Rules with conditions** that hold for some layers or kinds of copper are kept by the pours too, and by the router as far as they name nets and layers. A rule KiCad has and ctrlEDA cannot read is left out by itself, no longer all of them.
- **Hatched pours** leave out an opening in which a via or a pad of the net would hang on nothing, and a pad on spokes gets a ring they end in.
- **A pad has a clearance of its own** and says how a pour meets it; a net class has the width and the gap of its pairs.
- **Joined inside**: pads or pins a part joins itself, as the legs of a button, ask for no track. In the library editor, and read from KiCad.
- **Comparison of board and schematic** goes by the pads, not only by the names of the nets.
- Text boxes, tables, dimensions and barcodes of a KiCad board come over.
- **The list of checks in Board Setup is translated** into all languages.

### Dense boards and clearer schematics
- **Names that are active low have a line above them.** `~{CS}` is drawn as CS with an overbar, as in KiCad: pin names, net names, texts, on the sheet, on the board and in the outputs. Before, the braces were printed.
- **The silkscreen of the parts can be left off**: Board → Silkscreen of the Parts, for the selected parts or for all, whole or only its texts; also in the properties of a part. The library stays as it is and the silkscreen can be brought back at any time. For agents: `silkscreen_parts`.
- **A layer can be a plane**: Board Setup → layers → Plane. The autorouter lays no track there, only vias pass it, so no signal cuts the ground or the supply apart.
- **The autorouter takes away its loose ends**: pieces of track of a poured net that led to a piece of the pour which is not there in the end.

### Libraries named by kind, as in KiCad
- **The `fab_` libraries are gone.** Their parts are divided by kind and named as in KiCad: `STM32_MCU_F4`, `NXP_MCU_MCX_N`, `TI_MCU`, `Regulator_Linear`, `Interface_CAN`, `Driver_Motor`, `Diode_TVS`, `Connector_USB`, `Package_SO`… A part that was in two libraries is there once.
- **They are packs** in the repository `ctrlEDA_library`: Common, STM32, NXP MCX, power modules, GaN, open hardware, a selection of Würth Elektronik. File → Library Packs… offers them.
- **New in the pack Common:** protective diodes in one style, sensors for light and motion, the converter LM5164, Ethernet CH390H, programmable matrices GreenPAK. A part says in its field `checked` what its pins were compared with.
- **Also new:** the pack DIL (DIL and DIP cases, boards of hybrid modules with lead frames), CPLD ATF1504, programmable logic TPLD of Texas Instruments, small FPGA of Lattice and Gowin, IC sockets, static RAM, parallel flash and bus switches for 5 V.
- **Search in all packs**, also in those not installed: File → Library Packs… finds a part by its name, value, order number or description (`100nF 50V 0603`), and the button installs its pack. The windows Place Part and Place Footprint have the button Search in Library Packs….
- **Sources of your own:** Library Packs → Sources… adds the address of another list or a folder on the disk with libraries, for example a private repository.
- **New versions:** once a day the program looks whether an installed pack has a new version and says so in the status bar; Update All fetches them. It can be turned off in the same window.
- **3D models one by one.** A pack is installed without its 3D models, and each comes from the net when a part needs it: on a board, in a preview, in the library editor. Würth connectors take 28 MB instead of 388 MB. What was fetched stays on the disk and works without the net. The choice "Fetch 3D models only when a part needs them" in Library Packs turns it off; a pack installed then brings all its models. The command line tool fetches nothing.
- Boards are not touched: a part on a board carries its footprint and model.

### Autorouter
- **An area that keeps out only tracks lets through vias pass.** A keepout with vias allowed on an inner layer, for example to keep a plane whole while signals are routed, used to stop every via of the board there and nets stayed open with "no free path".

### Board outline as in KiCad
- **What is drawn on Edge.Cuts is the board.** The layer chosen in the Layers panel is used for drawing too; before, drawings went to F.SilkS regardless. As soon as the lines close, they are an outline with dimensions, and shapes inside are cut-outs. The same holds for drawings moved or pasted to Edge.Cuts or drawn there by an agent.
- **The first shape drawn replaces the default outline of 100 x 80 mm** of a new board. A smaller shape inside used to become a cut-out. A shape around parts and tracks is always the outline.
- **Open ends** have a red circle, and the rule check says where the gap is and how large. Ends within 0.01 mm join by themselves.
- **A slanted line** can be drawn to the end of another line even when that end is on the grid; the 45° angle used to pull it away.
- **Make the outline from a cut-out:** in the right-click menu of a cut-out.
- **New board** opens the board at once instead of staying on the start page.

### Board shape from DXF and DWG
- **DWG** from AutoCAD R13 to the newest versions is read directly, without another program. Older ones must be saved as DXF.
- **An import window** with a preview: layers of the drawing, unit, position, joining of gaps, and the resulting size with the number of cut-outs. It is in the menu of the board outline, in File → Import, and a file can be dropped into the window.
- **Read as well:** ellipses, splines, blocks including repeated and mirrored ones, and lines drawn twice.
- **Lines to a layer:** a drawing can be inserted as graphics, for example on Dwgs.User or the silkscreen.

### Enclosures
- **Enclosures have their own window** (3D > Insert Enclosure): search, a 3D preview, choice of the place for the board. The second tab still makes an enclosure to measure.
- **One enclosure for several boards** (3D > Boards in the Enclosure): an enclosure can have several places, lying and standing. The board can move to another place; for a further place a new board of the right shape is made or a finished file chosen. The other boards are seen in 3D with their parts, and the collision check counts with them. When they change, they are read again.
- **Connectors and pads prepared:** a place in an enclosure can have connectors, contacts and other parts of its own. They come to the board with the enclosure, locked at their places, and to the schematic, ready to be wired. When the board moves to another place they change with it; what is wired already stays. 3D → Save the Enclosure with Its Connectors… makes such an enclosure from the open board.
- **Enclosures of manufacturers** do not come with the program for now. Libraries of enclosures in the folder of your own libraries are read.
- **Collisions by shape:** the check compares the shapes of the 3D models and no longer the boxes around them, so a terminal in the opening of a housing is not reported. An enclosure can ask for its thickness of the board.

### 3D and windows
- **3D turns all the way round:** no stop when looking from above or below. Pan and zoom work from the side too. Dragging an enclosure turns the view and no longer moves it. A View bar in the corner (from a corner, top, bottom, front, back, left, right), the same in the 3D menu.
- **Section in 3D:** a plane across X, Y or Z cuts the board and the enclosure, with a slider or a number in mm. Cut walls are solid, the board shows its laminate and plated holes. One button takes the other side away.
- **Transparency in 3D** for the enclosure, the parts and the board apart. Tracks and pads stay visible on a transparent board.
- **A tab can be torn off with the mouse** and dropped on another monitor, where it opens in its own window: board, schematic, library and open files. Schematic, Board, 3D and Library can be pulled out of the project tree in the same way. Closing the window puts it back.
- `render_3d` (MCP): section (`section_axis`, `section_at`, `section_flip`), transparency and a view from any side.
- Fixed: the previous picture of the board shone through transparent bodies in 3D.

### ZX Spectrum examples
- **The original Sinclair Issue Two board of 1982**: parts in their original places, silkscreen and 3D. Without tracks and schematic, which the source does not have either.
- **Sizif-512**: a modern clone with a real Z80 for the original 48K case, schematic and board.

### Import from KiCad
- **Severities and exclusions of the check** come from the project: what the author marked as checked or as a warning is the same here.
- **Several 3D models of one footprint**, such as a chip in a socket; only the first used to be taken.
- **Models renamed in KiCad 10** (Male/Pins, Female/Socket, Kathode/Cathode) are found for older projects too.
- **Shapes drawn on copper and mask at once** (gold contacts) are no longer lost, and are bare in 3D.
- **Areas on the layers User.1 and further** come as an outline; filled, they covered the board.
- **A text with a value inside** ("3x${VALUE}") is written out whole on the board, with the other fields of a part too.

### Check, 3D and packs
- **A track that ends in the pour** of its own net is no longer reported as ending in nothing.
- **Distance from holes without copper** has the tolerance of KiCad (0.005 mm).
- **Filled silkscreen shapes** (logos, lettering) are filled in 3D; they used to have only an outline.
- **Converting a large library with 3D models** keeps one model in memory instead of all: the Würth inductors need 0.5 GB instead of over 5 GB.

## 0.8.0 – 2026-12-25

- **Serious bugs fixed:** editing a schematic could disconnect a net, and moving could join two nets.
- **Schematic:** turn and resize sheet boxes, line widths, colours and styles (also from KiCad, Altium and EasyEDA), notes on several lines, pictures, one level up, a richer right-click menu.
- **Library editor:** tools beside the drawing, selecting several things, unsaved changes are not lost.
- **Drawing on the board:** a drawing bar, board outline and cut-outs, dimensions, a window for the size and shape of the board.
- **Screw holes and edge connectors:** ISO 273 holes with washers, PCI Express x1 to x16, connectors of your own, a part to the board edge.
- **Currents and temperature:** voltage drop, current density and board temperature as a coloured map on the board, with findings.
- **Logo from a picture** on the silkscreen, mask or copper; **pins for firmware** as `board.h`.
- **Import from EasyEDA** Standard and Pro with all sheets, parts, nets, pours and rules.
- **Keys of KiCad** by default, with the original ones kept as a preset.
- **Dense boards:** a track goes as far towards the mouse as it can, better track widths, teardrops from KiCad.
- **Speed:** first view of a large board with teardrops 31 s → 2 s; pours on all cores; the rule check two to three times faster.
- Panel, BOM with prices, assembly variants, printing and PDF; `ctrlEDA --pdf file.pdf project`.

## 0.7.0 – 2026-12-23

- **Manual routing as in KiCad:** two segments to the cursor in 45° steps, posture by the mouse, alignment with pads, a clearance frame; a track that would break a rule is red and is not placed.
- **Several tracks at once**, also from several rows of pads (BGA), length tuning at the end, freehand routing.
- **Round length tuning:** meanders from true arcs for single tracks, pairs and bundles.
- **Fast zooming and panning** of board and schematic: only what is in the window is drawn, on all cores; a frame of a large board 240 ms → 30 ms.
- **Update from the schematic (F8)** keeps tracks, vias and pours; renamed and renumbered parts are recognized.
- **After two outside audits:** an AI agent needs a key, fixes in Gerber, autorouter, MCP, import and 3D models, damaged files no longer end the program.
- Files of the project tree open with one click; 3D models are found in the whole downloaded project.

## 0.6.0 – 2026-12-22

- **Start page, projects and files in tabs:** a downloaded KiCad, EAGLE or Altium project is converted by itself; PDF, pictures, tables, documents, texts, 3D models and Gerber files open in tabs.
- **Automatic placement** moves, turns and swaps parts to shorten connections; ten times faster on a large board.
- Coplanar gap of differential pairs; a faster autorouter with rule areas.

## 0.5.0 – 2026-12-22

- **Board:** grid from the toolbar, alignment icons, progress of the autorouter, groups in groups, dimensions that hold tracks, vias and drawings, pours drawn with the mouse, rotated hatch.
- **Routing:** true arc tracks, length tuning with the mouse, neck-down at pads, an external router, vias to a chosen layer.
- **Rules and impedance:** coplanar waveguides, areas with their own track width and via, clearances between nets as text.
- **Schematic:** cross-probing of nets, a SPICE model library, several runs and Monte Carlo, probes by clicking, merged table cells.
- **Gerber viewer** opens ZIP files and reads block apertures, step and repeat and drill files of other programs; **panels** of boards of any shape.
- **Import:** rules, net classes and stack-ups from KiCad, Altium and EAGLE.
- Start page with projects and recent boards; windows open again where they were.

## 0.4.1 – 2026-12-20

- **A new look, Workshop**, for the window and the drawings, and four more presets of drawing colours.
- **Git:** clone, pull, push, branches and history in the program, the repository in the project tree.
- Example inoSWITCH and the library `fab_ETH_SW`; smooth panning; fixes of the macOS image.

## 0.4.0 – 2026-12-19

- **The Project panel** with sheets, board, 3D, library, variants and outputs.
- **A pass through fixes of KiCad:** cut, copy, paste and duplicate on the board, undo in the library editor, moving and turning blocks, selection by a frame and lasso, annotation options, grid origin, finding references.
- Parts of the basic library have a body, silkscreen and courtyard; warnings of the schematic check in the drawing.

## 0.3.0 – 2026-12-18

- **Autorouter with negotiated congestion**, true polygons of copper pours in the window, in 3D and in manufacturing files.
- **3D on the graphics card**, faster drawing of the board, plugins.
- NXP MCX library from the datasheets; search for tracks by width.

## 0.2.0 – 2026-12-17

- **Blind, buried and micro vias** and fan-out in the autorouter; push and shove; rounded track corners; differential pairs with length tuning.
- **Outputs:** ODB++, IPC-2581, panels with tabs, templates for JLCPCB and PCBWay, part prices with price breaks.
- **Import:** 3D models from KiCad, dimensions, fills and parameters from Altium, keepouts from EAGLE.
- IPC-7351B footprint wizard, outline fonts, dimensions to pads, collisions by the shape of 3D models, round openings in enclosures.
- Automatic saving and recovery after a crash; board drawing 30 times faster; ngspice in the installers.

## 0.1.0 – 2026-12-13

- The first version: schematic with hierarchical sheets, board, autorouter, copper pours, rule check, 3D view with STEP models, library editor, MCP server, SPICE simulation.
- Import from KiCad (from version 4), Altium Designer and EAGLE; Gerber, drilling, BOM, placement files and STEP.
- Libraries: ctrlLIBRARY, Espressif, STM32, IPM power modules, EPC eGaN; the Würth Elektronik pack. Examples STMBL and drones.
- Installers for Windows, Linux and macOS.
