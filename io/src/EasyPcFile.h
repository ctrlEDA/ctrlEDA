// The files of Easy-PC and DesignSpark PCB (.pcb, .sch): a compound file whose stream "Contents" holds the objects of the
// program as it wrote them out one after another, each class with fields of its own that changed from version to version.
// A tenth of a micrometre is the unit, a thousandth of a degree that of angles; Y goes up.
//
// What each class holds and since which version is taken from the importer of KiCad (GPL v3) by its authors.
#pragma once

#include <cstdint>
#include <deque>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ctrleda::io::easypc {

// What an object is, for those that are used.
enum class What {
    Other, List, Attribute, AttributeName, LineStyle, TextStyle, TypeFont, TrackStyle, PadStyle, PadException, LayerType, Layer, LayerSpan, NetClass,
    Spacings, Segment, Shape, ShapeItem, Area, Copper, FreePad, FreeText, ValuePosition, Symbol, PinName, PinNameInstance, Gate, GateMap, GatePin,
    ScmComponent, PcbComponent, Component, SymbolInstance, ComponentInstance, PadInstance, Net, NetName, Node, Connection, Junction, CopperTerminal,
    Via, BusTerminal, Track, Bus, Board, Defaults
};
// How an object finds the version its fields are read by.
enum class Kin { Plain, Item, List, Data, Shape, Corner, Own };

struct Place {
    int x = 0, y = 0;
};

// One object. Every class uses some of these; what a name means for it is said where it is read.
struct Item {
    What what = What::Other;
    Kin kin = Kin::Plain;
    std::string cls;
    unsigned schema = 0;
    int format = 30001;                        // of those that keep one of their own
    Item *parent = nullptr, *attributes = nullptr;
    std::vector<Item*> items, more;            // of a list; the corners of a shape. More: its cut-outs, the nets of a bus
    std::vector<int> numbers;
    std::vector<std::string> words;
    std::vector<std::pair<int, int>> values;   // spacings by the two kinds of things
    std::string name, text, library;
    Place at, other;
    Item *style = nullptr, *layer = nullptr, *shape = nullptr, *node = nullptr, *node2 = nullptr, *net = nullptr, *netClass = nullptr, *symbol = nullptr;
    Item *pads = nullptr, *texts = nullptr, *shapes = nullptr, *positions = nullptr, *pinName = nullptr, *pinNumber = nullptr, *next = nullptr;
    int angle = 0, align = 0, type = 0, flags = 0, number = 0, side = 0, usage = 0;
    int size = 0, length = 0, third = 0, drill = 0, drillShape = 0, drillLength = 0, drillCorner = 0;
    std::uint64_t types = 0;
    bool mirrored = false, shown = true, filled = false, closed = false, plated = true, left = true;   // left: an arc turns so
    bool linked = false;                       // the corner names the one after it
    bool allPads = true, vias = true, surfacePads = true, allInstances = true, surfaceInstances = true;   // what a kind of layer shows
};

// What `item` is when it is that, otherwise none.
inline const Item* as(const Item* item, What what) { return item && item->what == what ? item : nullptr; }
// Those of a list that are that.
std::vector<const Item*> those(const Item* list, What what);

struct Damaged : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Design {
    std::deque<Item> objects;
    bool board = false;
    int version = 0, product = 1;
    Item *areas = nullptr, *boards = nullptr, *coppers = nullptr, *layers = nullptr, *classes = nullptr, *symbols = nullptr, *nets = nullptr;
    Item *pads = nullptr, *texts = nullptr, *spacings = nullptr, *parts = nullptr, *defaults = nullptr, *buses = nullptr;
    int isolation = 2540, thermal = 2540;
    bool thermalAngled = false, upright = false;
    std::vector<int> parameters;               // the smallest widths and holes, by their number
    std::string title;
};

// The kinds of things spacings are kept for; a key is (a << 16) | b.
enum Spaced { kBoard = 0x01, kTrack = 0x02, kPad = 0x04, kVia = 0x08, kShape = 0x10, kText = 0x20 };
// Bits of what stands at a place for a value.
enum Shown : std::uint64_t {
    kReference = 0x1, kComponentName = 0x2, kPackageName = 0x4, kSymbolName = 0x8, kValues = 0x10, kPinName = 0x20, kPinNumber = 0x40, kDescription = 0x8000,
    kAttribute = 0x10000, kNetName = 0x80000
};
// Bits of the use of a layer.
enum Usage { kSet = 1, kElectrical = 2, kNonElectrical = 4 };

// Whether the bytes are a design of Easy-PC or DesignSpark, and which: 1 a board, 2 a schematic.
int kindOfFile(const std::string& bytes);
// Throws std::runtime_error.
Design readDesign(const std::string& bytes);
// The files a project (.prj) names: its boards, its schematics in the order of their sheets.
std::pair<std::vector<std::string>, std::vector<std::string>> readProject(const std::string& bytes);

// "1,3-5+7" as 1 3 4 5 7; what stands before a "=" is only how it is shown.
std::vector<std::string> pinList(const std::string& list, std::string* shown = nullptr);

}  // namespace ctrleda::io::easypc
