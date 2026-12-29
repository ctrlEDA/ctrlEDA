# What is still to be done

One list of what is missing, limited or unverified in ctrlEDA. Every item has a mark (such as `R-07`) so it can be referred to. Size:
**S** small (hours), **M** medium (a day or two), **L** large (several days). A finished item is deleted here and written into
[CHANGELOG.md](../CHANGELOG.md). As of 26 December 2026.

## Libraries

| Mark | Size | What |
| --- | --- | --- |
| K-10 | L | One library system: the libraries are packs in `ctrlEDA_library` now, but still come with the program too; later only the basic ones stay in it. |
| K-11 | M | Libraries of enclosures of manufacturers for everybody: needs the consent of the manufacturers for their 3D models. |
| K-02 | M | Build the Würth Elektronik pack again: drawings of footprints, rounded pads, pin types, units. |
| K-05 | M | Verify the pad sizes of the basic library against datasheets; they are typical values. |
| K-07 | M | Libraries are read whole and kept in memory; reading a part only when it is used needs an index. |
| K-09 | S | NXP MCX: footprint HVQFN32 (SOT617-29), packages WLCSP123 and HDQFP172, further series – they wait for NXP drawings. |

## Schematic

| Mark | Size | What |
| --- | --- | --- |
| S-09 | M | A repeated sheet works only between boxes of the same sheet; the same KiCad file under different sheets becomes copies. |
| S-13 | M | A field deleted on the board stays in the schematic: without a record of changes it cannot be told from one added there. |
| S-17 | S | Verify ngspice bundled in the Windows installer and the AppImage; on macOS it comes from Homebrew. |

## Board and router

| Mark | Size | What |
| --- | --- | --- |
| D-01 | S | A custom KiCad pad of several items becomes its largest polygon; a concave pad is filled inexactly in 3D. |
| D-16 | M | Automatic placement: better results on dense boards. |
| R-01 | M | Push and shove without copying the whole board for every check. |
| R-06 | L | Controlled impedance: check against a field solver and a manufacturer's calculator. |
| R-07 | M | Autorouter on very dense boards (example ctrl32 eval S3: 43 × 23 mm, 96 parts). |
| R-10 | S | A bundle of tracks drawn freehand; arcs inside a bundle. |
| R-14 | S | Try the external router with FreeRouting itself; so far tested with a stand-in script. |
| C-04 | S | Manufacturer profiles: Elecrow and Eurocircuits give no copper-to-edge distance, the values are careful guesses; thicker copper of the other manufacturers. |

## Outputs and 3D

| Mark | Size | What |
| --- | --- | --- |
| V-01 | S | BOM templates of further manufacturers and suppliers. |
| V-07 | S | Verify IPC-2581 and ODB++ in a manufacturer's program; so far checked against the schema. |
| T-03 | M | STEP export has surfaces of triangles, not the original curved ones, because the library keeps meshes. |
| T-04 | M | Dimensions that keep their value when other things move; choosing a pad by a click in 3D. |
| T-06 | S | Collisions compare the shape of one part with the box of the other, not shape with shape. |

## Import

| Mark | Size | What |
| --- | --- | --- |
| I-03 | S | KiCad import: try more projects; the width of the font is approximate. |
| I-05 | S | EasyEDA import: try more projects of version 3. |
| I-07 | S | P-CAD import: try real projects; so far a board and a schematic written by hand and three small files. Schematics of gEDA: symbols outside the 39 standard ones need the library of the project or an installed gEDA. |
| I-08 | S | CADSTAR import: try real projects; so far four small boards and three small schematics of KiCad's tests and those written by hand. Libraries of CADSTAR (a .cpa without a board, .lib) are not read. |
| I-09 | S | PADS' own files: try more projects. Boards of eleven files and schematics of 23 (KiCad's tests) were read; files of versions not seen yet have to be exported as ASCII. |
| I-10 | S | Easy-PC import: try more projects. Thirteen projects of DesignSpark PCB were read; files of the older versions are known only by their description. Libraries are not read. |

## Compared with KiCad

| Mark | Size | What |
| --- | --- | --- |
| C-01 | S | Compared on the test boards and schematics of KiCad (47 boards, 37 schematics, 23 netlists) with what its tests expect, not with KiCad running. The nets agree in all 22 netlists its tests use. What differs on purpose: pours are always poured anew, not taken as they are stored in the file; one finding is told for a place or a pair, KiCad tells some twice; texts in copper are strokes. Not there: a pin map of one's own, a check of copper slivers, a check of the kind of a footprint. |
| C-02 | M | Component classes, jobsets, net class directives on the sheet, net chains and the conditions of rules that ask for them, tuning profiles. |
| C-07 | M | Pads and vias with another shape on the inner layers or on the back (padstacks); the import takes the shape of the front. |
| C-03 | M | Libraries from a database or over HTTP. |
| C-04 | S | Ellipses, polar grids, export to older versions of KiCad. |
| C-05 | M | Dielectrics that depend on the frequency, a Smith chart. |
| C-06 | S | Read a printed Data Matrix, Code 128 and Code 39 with a reader; only QR was read back by another program. |

## Window and installers

| Mark | Size | What |
| --- | --- | --- |
| O-05 | M | Translations other than Slovak have not been read by native speakers. |
| O-06 | M | Signing and notarization for macOS, a package for Intel Macs, .deb/.rpm and Flathub. |
| O-07 | M | Click through the program by hand on Windows: panels, the separate 3D window, recovery after a crash. |
| O-08 | M | A catalogue of plugins on the net and installing from a zip; plugins over the schematic. |

## Project ctrl32 eval

| Mark | Size | What |
| --- | --- | --- |
| E-02 | L | Boards PICO, RP, S31, P4: placement and routing (only schematics so far). |
| E-03 | L | The ctrl32 carrier board. |
| E-04 | S | P4: verify the DCDC divider 100k/120k, FB_DCDC and EN_DCDC, pin 54 VDD_HP_1 on 1.1 V. |
| E-05 | S | S31: verify the free choice of GPIO. RP: sharing MISO with the C6. PICO is NRND. |
| E-06 | S | Flash WSON 6×5 and the 0402 inductors are preliminary; choose by room and current. |
| E-07 | S | THVD1420 stands ±16 V on the bus (the original THVD2410 ±70 V); tolerance and load of the crystals; order number of ADS1115IRUGR. |
| E-08 | S | By measuring: antenna matching and load capacitors of the crystals. |

## Drawings put off

| Mark | Size | What |
| --- | --- | --- |
| P-01 | L | Draw a board after the schematic of the Waveshare RP2350-Touch-LCD-7. |
