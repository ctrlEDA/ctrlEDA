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
| K-09 | S | NXP MCX: footprint HVQFN32 (SOT617-29), packages WLCSP123 and HDQFP172, further series – they wait for NXP drawings. |

## Schematic

| Mark | Size | What |
| --- | --- | --- |
| S-17 | S | Verify ngspice bundled in the Windows installer and the AppImage; on macOS it comes from Homebrew. |

## Board and router

| Mark | Size | What |
| --- | --- | --- |
| R-06 | L | Controlled impedance: check against a field solver and a manufacturer's calculator. |
| R-07 | M | Autorouter on very dense boards: 9 to 12 connections of 205 to 292 stay open on the hardest examples, and it takes one to three minutes there. On ctrl32 eval S3 (43 × 23 mm, 96 parts) at least 38 of 278 cannot be made at all: the parts stand too close to the pins. |
| R-14 | S | Try the external router with FreeRouting itself; so far tested with a stand-in script. |
| C-04 | S | Manufacturer profiles: Elecrow and Eurocircuits give no copper-to-edge distance, the values are careful guesses; thicker copper of the other manufacturers. |

## Outputs and 3D

| Mark | Size | What |
| --- | --- | --- |
| V-01 | S | Upload the tables for Seeed Fusion, NextPCB, Elecrow and Eurocircuits to these makers. They are made after what their pages say; the template files of NextPCB and Elecrow were not seen. |
| V-07 | S | Verify IPC-2581 and ODB++ in a manufacturer's program; so far checked against the schema. |
| T-03 | S | STEP export: free-form surfaces of models stay flat faces, only planes, cylinders, cones, spheres and rings are found again. Open an exported board in SolidWorks, Fusion or FreeCAD; so far read back with Open CASCADE only. |
| T-07 | S | STEP export: on STMBL 5.0 holes of the board overlap, and Open CASCADE calls the solid of the bare board invalid (its bounds cross). Overlapping holes should become one. |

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
| C-01 | S | Compared on the test boards and schematics of KiCad (47 boards, 37 schematics, 23 netlists) with what its tests expect, not with KiCad running. The nets agree in all 22 netlists its tests use. What differs on purpose: pours are always poured anew, not taken as they are stored in the file; one finding is told for a place or a pair, KiCad tells some twice; texts in copper are strokes. |
| C-07 | S | Export to KiCad: open the files in KiCad itself. So far they were read back with our importer (the examples, and nearly 290 KiCad projects), and their words compared with those KiCad knows. Pours go without their fill, 3D models of the libraries are left out. |
| C-05 | S | Losses and dielectrics over the frequency were compared with the formulas KiCad uses, worked out apart from the program, not with a measured board. The copper is taken as smooth. |
| C-06 | S | Read a printed Data Matrix, Code 128 and Code 39 with a scanner. A decoder of our own tests reads all of them back, and QR was read by another program. |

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
