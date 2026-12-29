#include "EasyPcFile.h"

#include <algorithm>
#include <coroutine>
#include <exception>
#include <functional>
#include <map>
#include <string_view>

#include "TextBoard.h"
#include "ctrleda/io/AltiumImport.h"

namespace ctrleda::io::easypc {

std::vector<const Item*> those(const Item* list, What what) {
    std::vector<const Item*> made;
    if (list) for (const Item* one : list->items) if (as(one, what)) made.push_back(one);
    return made;
}

namespace {

constexpr int kNewest = 30001, kAny = 0x7FFFFFFF;
constexpr int kDesignSpark = 0x943e3, kCreator = 0xcf153, kPro = 0xe002e, kProto = 0x311f3;

// Fields nobody needs, from a version to another. b: yes or no, 1: a byte, i: four, f: eight, s: a text, o: an object,
// a: a counted row of numbers; the number behind a letter is how many of them.
struct Row {
    int since, until;
    const char* fields;
};
using Rows = std::vector<Row>;

// Objects lie in one another as deep as the net list goes from part to part. So a step of reading does not call the next
// one: it is put on a pile, and the one on top goes on.
class Step {
public:
    struct promise_type {
        std::exception_ptr error;
        Step get_return_object() { return Step(std::coroutine_handle<promise_type>::from_promise(*this)); }
        std::suspend_always initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void return_void() noexcept {}
        void unhandled_exception() noexcept { error = std::current_exception(); }
    };
    using Handle = std::coroutine_handle<promise_type>;
    Step(Step&& other) noexcept : m_handle(std::exchange(other.m_handle, {})) {}
    Step& operator=(Step&& other) noexcept { std::swap(m_handle, other.m_handle); return *this; }
    ~Step() { if (m_handle) m_handle.destroy(); }
    Handle handle() const { return m_handle; }

private:
    explicit Step(Handle handle) : m_handle(handle) {}
    Handle m_handle;
};

class Archive {
public:
    Archive(const std::string& bytes, Design& design) : d(bytes), m_design(design), m_objects(design.objects) { m_slots.emplace_back(); }

    void design() {
        run(root());
        if (m_at != d.size()) damaged();
    }
    std::pair<std::vector<std::string>, std::vector<std::string>> project() {
        std::pair<std::vector<std::string>, std::vector<std::string>> made;
        run(projectOf(made.first, made.second));
        return made;
    }

private:
    struct Class {
        What what = What::Other;
        Kin kin = Kin::Plain;
        std::function<Step(Item*)> read;
    };
    struct Slot {
        const std::string* cls = nullptr;   // of a class, or of the object
        unsigned schema = 0;
        Item* object = nullptr;
    };

    const std::string& d;
    Design& m_design;
    std::deque<Item>& m_objects;
    std::size_t m_at = 0;
    std::vector<Slot> m_slots;
    std::vector<Step> m_pile;
    int m_format = 0, m_shapeFormat = 0;
    bool m_byteFlags = false;

    [[noreturn]] static void damaged() { throw Damaged("The file of Easy-PC cannot be read: the file is damaged"); }

    // ---- plain values ----
    void need(std::size_t count) const { if (count > d.size() - m_at) damaged(); }
    void skip(std::size_t count) { need(count); m_at += count; }
    void skipMany(std::int64_t count, std::size_t each) { if (count > 0) { if (static_cast<std::uint64_t>(count) > d.size()) damaged(); skip(static_cast<std::size_t>(count) * each); } }
    unsigned u8() { need(1); return static_cast<unsigned char>(d[m_at++]); }
    unsigned u16() { const unsigned low = u8(); return low | u8() << 8; }
    std::uint32_t u32() { const std::uint32_t low = u16(); return low | static_cast<std::uint32_t>(u16()) << 16; }
    int i32() { return static_cast<int>(u32()); }
    std::uint64_t u64() { const std::uint64_t low = u32(); return low | static_cast<std::uint64_t>(u32()) << 32; }
    bool flag() { return m_byteFlags ? u8() != 0 : u32() != 0; }
    std::uint32_t count() { const unsigned n = u16(); return n != 0xFFFF ? n : u32(); }
    Place place() { const int x = i32(); return {x, i32()}; }
    std::string words() {
        bool wide = false;
        std::uint32_t length = u8();
        if (length == 0xFF) {
            length = u16();
            if (length == 0xFFFE) {
                wide = true, length = u8();
                if (length == 0xFF) length = u16();
            }
            if (length == 0xFFFF) length = u32();
        }
        const std::size_t bytes = std::size_t{length} * (wide ? 2 : 1);
        need(bytes);
        const std::string raw = d.substr(m_at, bytes);
        m_at += bytes;
        if (!wide) return asUtf8(raw);
        std::string made;
        for (std::size_t i = 0; i + 1 < raw.size(); i += 2) {
            const unsigned c = static_cast<unsigned char>(raw[i]) | static_cast<unsigned>(static_cast<unsigned char>(raw[i + 1])) << 8;
            if (c < 0x80) made += static_cast<char>(c);
            else if (c < 0x800) made += static_cast<char>(0xC0 | (c >> 6)), made += static_cast<char>(0x80 | (c & 0x3F));
            else if (c < 0xD800 || c > 0xDFFF) made += static_cast<char>(0xE0 | (c >> 12)), made += static_cast<char>(0x80 | ((c >> 6) & 0x3F)), made += static_cast<char>(0x80 | (c & 0x3F));
        }
        return made;
    }

    // ---- the pile ----
    void run(Step first) {
        m_pile.push_back(std::move(first));
        while (!m_pile.empty()) {
            const Step::Handle top = m_pile.back().handle();
            if (!top.done()) { top.resume(); continue; }
            const std::exception_ptr error = top.promise().error;
            m_pile.pop_back();
            if (!error) continue;
            while (!m_pile.empty()) m_pile.pop_back();
            std::rethrow_exception(error);
        }
    }
    void push(Step step) {
        if (m_pile.size() > 400'000) damaged();
        m_pile.push_back(std::move(step));
    }
    struct Doing {
        bool await_ready() const noexcept { return false; }
        void await_suspend(std::coroutine_handle<>) const noexcept {}
        void await_resume() const noexcept {}
    };
    struct Getting {
        Item* item;
        bool ready;
        bool await_ready() const noexcept { return ready; }
        void await_suspend(std::coroutine_handle<>) const noexcept {}
        Item* await_resume() const noexcept { return item; }
    };
    // What comes next before the step that asks goes on.
    Doing first(Step step) { push(std::move(step)); return {}; }

    // ---- objects ----
    // Null, one read before, or a new one, whose fields follow at once.
    Getting object() {
        const unsigned mark = u16();
        std::uint32_t tag = mark;
        if (mark == 0x7FFF) tag = u32();
        else if (mark & 0x8000) tag = 0x80000000u | (mark & 0x7FFF);
        const std::string* cls = nullptr;
        unsigned schema = 0;
        if (mark == 0xFFFF) {
            schema = u16();
            const std::size_t length = u16();
            if (length >= 64) damaged();
            need(length);
            const auto known = classes().find(d.substr(m_at, length));
            if (known == classes().end()) damaged();
            m_at += length;
            cls = &known->first;
            m_slots.push_back({cls, schema, nullptr});
        } else if (tag & 0x80000000u) {
            const std::uint32_t index = tag & 0x7FFFFFFFu;
            if (index >= m_slots.size() || !m_slots[index].cls || m_slots[index].object) damaged();
            cls = m_slots[index].cls, schema = m_slots[index].schema;
        } else {
            if (tag == 0) return {nullptr, true};
            if (tag >= m_slots.size() || !m_slots[tag].object) damaged();
            return {m_slots[tag].object, true};
        }
        Item* made = create(*cls, schema);
        m_slots.push_back({cls, schema, made});   // before its fields: what is inside may name it
        push(classes().at(*cls).read(made));
        return {made, false};
    }
    Item* create(const std::string& cls, unsigned schema) {
        const Class& of = classes().at(cls);
        Item& made = m_objects.emplace_back();
        made.what = of.what, made.kin = of.kin, made.cls = cls, made.schema = schema;
        return &made;
    }
    // One that lies in the fields of another, without a mark.
    Doing embedded(const std::string& cls, Item** into = nullptr) {
        Item* made = create(cls, 0);
        if (into) *into = made;
        return first(classes().at(cls).read(made));
    }

    // ---- by which version the fields are read ----
    static bool isItem(const Item* item) { return item && (item->kin == Kin::Item || item->kin == Kin::Own); }
    int orphan() const { return m_design.version; }
    int formatOf(const Item* item) const {
        for (int guard = 0; guard < 4096; ++guard) {
            switch (item->kin) {
            case Kin::Own: return item->format;
            case Kin::Plain: return m_format;
            case Kin::Data: return item->parent ? m_format : orphan();
            case Kin::List:
                if (!item->parent) return orphan();
                if (!isItem(item->parent)) return m_format;
                break;
            case Kin::Item:
                if (!item->parent) return orphan();
                if (!isItem(item->parent) && item->parent->kin != Kin::Shape && item->parent->kin != Kin::Corner) return m_format;
                break;
            case Kin::Shape:
                if (!isItem(item->parent)) return 0;
                break;
            case Kin::Corner:
                if (!item->shape || item->shape->kin != Kin::Shape || !isItem(item->shape->parent)) return 0;
                item = item->shape->parent;
                continue;
            }
            item = item->parent;
        }
        damaged();
    }
    void ownFormat(Item* t) {
        t->format = t->schema < 2 ? 0 : i32();
        if (t->format > kNewest) damaged();
        m_format = t->format;
        m_byteFlags = t->format > 7999;
    }
    void oldFormat(Item* t) {
        if (t->format != 0) return;
        t->format = i32();
        if (t->format > kNewest) damaged();
        m_format = t->format;
    }

    // ---- fields that are passed over ----
    Step pass(const char* fields) {
        for (const char* at = fields; *at;) {
            const char kind = *at++;
            if (kind == ' ') continue;
            int times = 0;
            while (*at >= '0' && *at <= '9') times = times * 10 + (*at++ - '0');
            for (times = std::max(times, 1); times > 0; --times) {
                switch (kind) {
                case 'b': flag(); break;
                case '1': skip(1); break;
                case 'i': skip(4); break;
                case 'f': skip(8); break;
                case 's': words(); break;
                case 'a': skipMany(count(), 4); break;
                default: co_await object();
                }
            }
        }
    }
    Step pass(int version, const Rows& rows) {
        for (const Row& row : rows) if (version >= row.since && version <= row.until) co_await first(pass(row.fields));
    }

    // ---- what all have in common ----
    Step item(Item* t) {
        t->parent = co_await object();
        const int v = formatOf(t);
        t->attributes = co_await object();
        if (v > 28999) co_await first(pass("o2"));
        else if (v > 0x835) co_await object();
    }
    Step list(Item* t) {
        t->parent = co_await object();
        if (formatOf(t) > 0x839) {
            while (Item* one = co_await object()) t->items.push_back(one);
            co_return;
        }
        for (std::uint32_t left = count(); left > 0; --left) t->items.push_back(co_await object());
    }
    Step array(Item* t) {
        t->parent = co_await object();
        for (std::uint32_t left = count(); left > 0; --left) t->items.push_back(co_await object());
    }

    // ---- styles and layers ----
    Step attributeName(Item* t) {
        co_await first(item(t));
        t->name = words();
        const int v = formatOf(t);
        if (v >= 8001) words();
        if (v >= 0x2ee4) skip(4);
    }
    Step attribute(Item* t) {
        co_await first(item(t));
        t->symbol = co_await object();   // its name
        t->text = words();
        t->shown = flag();
    }
    Step lineStyle(Item* t) {
        co_await first(item(t));
        t->name = words(), t->size = i32();
        if (formatOf(t) > 10999) skip(12);
    }
    Step typeFont(Item* t) {
        co_await first(item(t));
        skip(0x9c);
    }
    Step textStyle(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->name = words(), t->size = i32(), t->third = i32();   // height and width of the pen
        t->length = 100;                                        // of the letters, in hundredths
        if (v > 4999) {
            flag();
            t->style = co_await object();   // a font of Windows; the program draws its own letters otherwise
            if (v < 0x32c9) co_return;
            skipMany(count(), 4);
        }
        if (v > 21999) {
            t->number = i32();   // from line to line
            t->length = i32();
            skip(1);
        }
        if (v > 29999) words();
    }
    Step trackStyle(Item* t) {
        co_await first(item(t));
        t->name = words(), t->size = i32();
    }
    Step padStyle(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->name = words(), t->size = i32(), t->type = i32(), t->drill = i32(), t->length = i32();
        t->shapes = co_await object();   // other shapes on some layers
        if (v > 8999) t->plated = flag(), t->third = i32();
        if (v < 0x2afc && !m_design.board) t->drill = 0;
        if (v > 12000) t->drillShape = i32(), t->drillLength = i32(), t->drillCorner = i32(), t->mirrored = u8() != 0;   // a turned slot
        if (v > 17999) skip(4);
        if (v > 23999) skip(4);
    }
    Step padException(Item* t) {
        co_await first(item(t));
        t->layer = co_await object();
        t->type = i32(), t->size = i32(), t->length = i32();
        const int v = formatOf(t);
        if (v > 10000) t->third = i32();
        if (v > 17999) skip(4);
        if (v > 23999) skip(4);
    }
    Step layerType(Item* t) {
        co_await first(item(t));
        t->name = words(), t->usage = i32();
        t->allPads = flag(), t->vias = flag(), t->surfaceInstances = flag(), t->allInstances = flag();
        const int v = formatOf(t);
        if (v > 8999) t->size = i32(), t->type = i32();   // how much more, and whether that is a length (1) or hundredths (2)
        t->surfacePads = v < 0x2ee6 ? t->allPads : u8() != 0;
        if (v >= 13000) flag();
        if (v >= 21000) flag(), skip(4);
        if (v >= 0x6d63) skip(3);
    }
    Step layer(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->name = words(), t->side = i32();
        if (v < 3000) t->text = words();
        else t->style = co_await object();   // its kind
        t->usage = i32(), t->shown = flag();
        if (v > 17999) {
            skipMany(u32(), 8), skip(4);
            t->net = co_await object();
            co_await first(pass("b3 i b"));
            co_await object();
        } else {
            static const Rows tail{{0x7d3, kAny, "i"}, {5000, kAny, "b"}, {7000, 0x2711, "b"}, {8000, 0x2711, "i"}, {0x2712, kAny, "b2 i"}, {9000, kAny, "i"}, {0x2716, kAny, "i"}, {9000, kAny, "i"}, {13000, kAny, "i2"}, {14000, kAny, "b"}};
            skip(40);
            t->net = co_await object();
            co_await first(pass(v, tail));
            if (v > 0x3a99) co_await object();
        }
        if (t->text.empty()) co_return;
        // Old files name the kind of a layer alone.
        Item& kind = m_objects.emplace_back();
        kind.what = What::LayerType, kind.kin = Kin::Item, kind.name = t->text, kind.usage = t->usage;
        std::string plain = t->text;
        for (char& c : plain) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if (plain == "silk screen") kind.allPads = kind.vias = kind.surfacePads = kind.allInstances = kind.surfaceInstances = false;
        t->style = &kind;
    }
    Step layerSpan(Item* t) {
        co_await first(layer(t));
        t->node = co_await object(), t->node2 = co_await object();   // the first layer and the last
    }
    Step layers(Item* t) {
        co_await first(list(t));
        skip(4);
    }
    static constexpr const char* kThermal = "o o a o a o a o a 12 o";
    Step netClass(Item* t) {
        co_await first(item(t));
        t->name = words(), t->type = i32();
        t->style = co_await object(), t->node = co_await object(), t->symbol = co_await object();   // two widths of tracks, the via
        const int v = formatOf(t);
        if (v > 0x32c9) skip(14);
        if (v > 17999) co_await first(pass(kThermal)), skip(9);
        if (v > 24999) t->number = i32(), skip(1), t->size = i32(), skip(5);   // covered vias; gap of a pair
        if (v > 26999) skip(10);
    }
    Step spacings(Item* t) {
        static const int old[] = {0x40004, 0x40002, 0x100004, 0x200004, 0x40001, 0x20002, 0x100002, 0x200002, 0x20001, 0x100010, 0x200010, 0x100001, 0x200020, 0x200001, 0x80004, 0x80002, 0x80008, 0x100008, 0x200008, 0x80001};
        co_await first(item(t));
        const int v = formatOf(t);
        t->closed = true;   // the pairs have no order
        if (v < 0x3a98) {
            for (const int key : old) t->values.push_back({key, i32()});
            if (v > 0x1f42) t->values.push_back({0x400040, i32()});
        } else {
            t->closed = u8() != 0;
            for (std::uint32_t left = count(); left > 0; --left) { const int key = i32(); t->values.push_back({key, i32()}); }
        }
        if (t->cls == "CDesignSpacings" && formatOf(t) > 15000) co_await object();
    }

    // ---- shapes ----
    // Up to the second form of a shape a corner holds the next one, and what else it has comes after that.
    Step corner(Item* t) {
        t->at = place(), t->angle = i32(), t->left = flag();
        t->linked = m_shapeFormat < 3;
        if (t->linked) t->next = co_await object();
        if (t->kin == Kin::Corner) t->shape = co_await object();
        if (t->cls == "CTrackSegment") t->style = co_await object(), flag();
    }
    Step corners(Item* t, int format) {
        m_shapeFormat = format;
        if (format < 2) {
            for (std::uint32_t left = count(); left > 0; --left) t->items.push_back(co_await object());
        } else {
            while (Item* one = co_await object()) t->items.push_back(one);
            if (m_shapeFormat > 2) { t->closed = u8() != 0; co_return; }
        }
        // The last corner of a ring names the first.
        t->closed = !t->items.empty() && t->items.back() && t->items.back()->next;
        const Item* start = t->items.empty() ? nullptr : t->items.front();
        if (!start || !start->linked) co_return;
        std::vector<Item*> run;
        std::map<const Item*, bool> seen;
        for (Item* one = t->items.front(); one && !std::exchange(seen[one], true); one = one->next) run.push_back(one);
        t->items = std::move(run);
    }
    Step plainShape(Item* t) { co_await first(corners(t, m_shapeFormat)); }
    Step shape(Item* t) {
        const bool early = t->schema > 1;
        if (early) t->parent = co_await object();
        int form = 1;
        if (isItem(t->parent)) { const int v = formatOf(t->parent); form = v >= 27001 ? 3 : v >= 2106 ? 2 : 1; }
        co_await first(corners(t, form));
        if (!early) t->parent = co_await object();
    }
    Step designShape(Item* t) {
        co_await first(shape(t));
        if (isItem(t->parent) && formatOf(t->parent) > 12001) while (Item* one = co_await object()) t->more.push_back(one);
    }
    Step shapeItem(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->style = co_await object();
        t->filled = flag();
        t->shape = co_await object();
        if (v > 12000) co_await object();
        if (v >= 8000) skip(16);
    }
    Step layered(Item* t) {
        co_await first(shapeItem(t));
        t->layer = co_await object();
    }
    Step area(Item* t) {
        co_await first(layered(t));
        const int v = formatOf(t);
        t->flags = 5;
        if (v >= 4000 && v < 8000) words(), t->type = i32();
        else if (v >= 8000) {
            t->type = i32();
            t->net = co_await object();
            t->shapes = co_await object();   // the copper as it was poured
            if (v > 11000) t->flags = i32();
            if (v > 8999) {
                skip(4);
                if (v >= 12008) skip(1);
                if (v > 12999) t->name = words();
            }
        }
        if (formatOf(t) > 17999) co_await first(pass(kThermal));
        if (v > 26000) skip(1);
    }
    Step copper(Item* t) {
        co_await first(layered(t));
        const int v = formatOf(t);
        t->pads = co_await object();   // where a net comes to it
        if (v > 3999) t->type = i32();
        if (v > 5999) flag();
        if (v > 10000) t->number = i32();
        if (v > 17999) flag();
        if (v > 19999) flag();
    }
    Step point(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->at = place();
        t->style = co_await object(), t->node = co_await object();
        t->angle = i32();
        if (v > 8002) flag();
        if (v > 8999) skip(v > 15000 ? 12 : 8);
    }
    Step freePad(Item* t) {
        co_await first(point(t));
        const int v = formatOf(t);
        t->layer = co_await object();
        if (v < 10003) t->pinName = co_await object(), t->pinNumber = co_await object();
        else t->positions = co_await object();
        t->number = i32();
        if (v >= 6000 && v <= 8002) flag();
        if (v > 8999 && v < 11000) flag();
        else if (v > 8999) skip(4);
    }

    // ---- texts ----
    Step where(Item* t) {
        t->style = co_await object();
        t->mirrored = flag(), t->at = place(), t->angle = i32();
        t->layer = co_await object();
        t->align = i32();   // 1 its right end stands there, 2 its middle
        if (formatOf(t) > 18999) { skip(9); co_await object(); }
        if (!m_design.board) t->mirrored = false;
    }
    Step textPosition(Item* t) { co_await first(item(t)), co_await first(where(t)); }
    Step freeText(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        if (v > 16000) {
            co_await first(where(t));
            t->text = words();
            flag();
            if (v > 27999) flag(), skip(4);
            co_return;
        }
        t->text = words(), t->at = place();
        t->mirrored = flag() && m_design.board;
        t->angle = i32();
        t->style = co_await object(), t->layer = co_await object();
        if (formatOf(t) > 5999) flag();
    }
    Step valuePosition(Item* t) {
        co_await first(textPosition(t));
        const int v = formatOf(t);
        t->types = v < 19000 ? u32() : u64();
        t->shown = u8() != 0;
        if (v >= 11002) t->name = words();
        if (v >= 19000 && v <= 20999 && t->types == ~std::uint64_t{0}) t->types = kReference;
    }
    Step textInstance(Item* t) { co_await first(item(t)), co_await object(); }
    Step group(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        if (v <= 10999) { co_await embedded("CDesignList"); co_return; }
        words();
        if (v < 11003) skip(1);
        else skip(4);
        for (int lists = v > 28999 ? 3 : 1; lists > 0; --lists) while (co_await object()) {}
    }
    Step origin(Item* t) {
        co_await first(item(t));
        t->at = place();
        t->style = co_await object(), t->layer = co_await object();
        if (formatOf(t) > 2001) t->angle = i32(), t->mirrored = flag();
    }

    // ---- symbols and components ----
    Item* listOf(Item* one) {
        Item& made = m_objects.emplace_back();
        made.what = What::List, made.items.push_back(one);
        return &made;
    }
    Step symbol(Item* t) {
        ownFormat(t);
        co_await first(item(t));
        oldFormat(t);
        const int v = t->format;
        const bool nameFirst = v >= 22000 || m_design.product != kDesignSpark;
        if (nameFirst) t->name = words();
        t->shapes = co_await object(), t->pads = co_await object(), t->texts = co_await object();
        if (!nameFirst) t->name = words();
        if (v > 10002) t->positions = co_await object();
        t->at = place();
        skip(4);
        if (v < 10003) {
            Item* origin = create("CSymbolNameOrigin", 0);
            if (v > 2999) m_slots.push_back({&classes().find("CSymbolNameOrigin")->first, 0, origin});
            co_await first(classes().at("CSymbolNameOrigin").read(origin));
            Item& stands = m_objects.emplace_back();
            stands.what = What::ValuePosition, stands.at = origin->at, stands.layer = origin->layer, stands.style = origin->style;
            stands.types = origin->layer ? 0xf : 0x1f;
            t->positions = listOf(&stands);
        } else if (v >= 12003) {
            bool tail = true;
            co_await object();
            if (v < 14001) {
                co_await embedded("CScreenGrid");
                co_await embedded("CUnits");
                co_await embedded("COldWorkingGrid");
                tail = v > 12006;
            } else {
                co_await embedded("CGrid");
                co_await embedded("CUnits");
            }
            if (tail) {
                flag(), skip(16);
                if (v > 12999) co_await object();
                if (v > 15001) t->library = words(), skip(1);
            }
        }
        if (v > 28000) co_await object();
    }
    Step pinName(Item* t) {
        co_await first(textPosition(t));
        if (formatOf(t) > 2103) t->shown = flag();
    }
    Step pinNameInstance(Item* t) {
        co_await first(item(t));
        t->symbol = co_await object();   // what it is an instance of
        if (formatOf(t) > 2103) t->shown = flag();
    }
    Step gate(Item* t) {
        co_await first(item(t));
        t->name = words();   // of its symbol
        for (int left = i32(); left > 0; --left) t->words.push_back(words());
        if (formatOf(t) > 2003) t->library = words();
    }
    Step gateMap(Item* t) {
        co_await first(item(t));
        if (formatOf(t) > 8999) { t->pads = co_await object(); co_return; }
        for (int left = i32(); left > 0; --left) t->numbers.push_back(i32());
    }
    Step gatePin(Item* t) {
        co_await first(item(t));
        t->text = formatOf(t) < 12005 ? std::to_string(i32()) : words();   // the pad
        t->name = words();                                                 // the number of the pin
        words();
        if (formatOf(t) > 22999) t->flags = i32();
    }
    Step scmComponent(Item* t) {
        ownFormat(t);
        co_await first(item(t));
        oldFormat(t);
        const int f = t->format, product = m_design.product;
        if (product == kDesignSpark || product == kCreator || product == kPro) t->library = words(), t->name = words();
        else t->name = words(), t->library = words();
        t->pads = co_await object();   // its gates
        words();                       // the letters of its reference
        t->text = words();
        if (f > 4999) skip(4);
        if (f > 15001) words(), skip(1);
        if (f > 16999) skip(4);
        if (f > 21999) skip(1);
        t->format = kNewest;   // what names it later is read so
    }
    Step pcbComponent(Item* t) {
        ownFormat(t);
        co_await first(item(t));
        oldFormat(t);
        t->name = words();   // the package
        t->text = words();   // the footprint
        t->pads = co_await object();   // for each gate which pin is which pad
        words();
        skip(4);
        if (t->format > 2003) words();
        if (t->format > 21999) co_await object();
        t->format = kNewest;
    }
    Step component(Item* t) {
        co_await first(item(t));
        t->node = co_await object(), t->node2 = co_await object();   // for the board, for the schematic
    }

    // ---- what is placed ----
    Step symbolInstance(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->at = place();
        t->symbol = co_await object(), t->shapes = co_await object(), t->pads = co_await object(), t->texts = co_await object();
        if (v < 10003) {
            const Item* name = co_await object();
            Item& stands = m_objects.emplace_back();
            stands.types = 0x1f;
            if (name) stands.style = name->style, stands.mirrored = name->mirrored, stands.at = name->at, stands.angle = name->angle, stands.layer = name->layer, stands.align = name->align;
            stands.what = What::ValuePosition;
            t->positions = listOf(&stands);
        } else t->positions = co_await object();
        t->angle = i32(), t->number = i32(), t->mirrored = flag();   // number: the gate, -1 on a board
        if (v < 3000) co_return;
        t->shown = flag(), flag();   // placed, fixed
        if (v > 17999) skip(8);
        if (v > 23999) skip(4);
    }
    Step componentInstance(Item* t) {
        co_await first(item(t));
        t->symbol = co_await object();
        t->name = words();
        t->pads = co_await object();   // its placed symbols
        const int v = formatOf(t);
        t->types = kReference | kValues;
        if (v < 10003) {
            t->types = kValues;
            for (const std::uint64_t bit : {kComponentName, kReference, kPackageName, kSymbolName}) if (flag()) t->types |= bit;
            if (t->pads) for (Item* one : t->pads->items) if (as(one, What::SymbolInstance) && one->positions && !one->positions->items.empty() && one->positions->items.front()) one->positions->items.front()->types = t->types;
        } else if (v >= 10005) t->types = v < 19000 ? u32() : u64();
        if (v >= 12000) t->flags = i32();
        if (v > 12999) co_await object();
        if (v > 16999) co_await object();
        if (v > 21999) co_await object();
    }
    Step padInstance(Item* t) {
        co_await first(item(t));
        const int v = formatOf(t);
        t->node = co_await object(), t->symbol = co_await object();   // the pad of the symbol
        if (v < 10003) {
            t->pinName = co_await object(), t->pinNumber = co_await object();
            if (v < 2103) co_return;
            t->style = co_await object();
            if (v < 9000) co_return;
        } else t->positions = co_await object(), t->style = co_await object();
        skip(8);
        if (v > 15000) skip(4);
        if (v > 22999) skip(4);
        if (v > 23999) skip(12);
    }
    Step copperInstance(Item* t) { co_await first(item(t)), co_await object(); }
    Step net(Item* t) {
        co_await first(item(t));
        t->name = words();
        t->shapes = co_await object(), t->pads = co_await object();   // connections and nodes
        t->netClass = co_await object();
        flag(), t->size = i32();   // how much more it keeps away
        const int v = formatOf(t);
        if (v > 5999) flag(), skip(4);
        if (v > 8999 && v < 15003) flag();
        else if (v > 8999) skip(4);
    }
    Step netName(Item* t) {
        co_await first(textPosition(t));
        t->shown = flag();
    }
    Step node(Item* t) {
        co_await first(item(t));
        t->symbol = co_await object();   // the pad, via or joint it is
        t->texts = co_await object();    // the name of the net written there
        t->at = place();
    }
    Step connection(Item* t) {
        co_await first(item(t));
        t->node = co_await object(), t->node2 = co_await object(), t->shape = co_await object();
    }
    Step via(Item* t) {
        co_await first(point(t));
        const int v = formatOf(t);
        if (v <= 8999) co_return;
        flag();
        if (v > 10000) t->layer = co_await object();
        if (v > 17000) skip(1);
        if (v >= 25000) t->filled = u8() != 0;   // covered
    }
    Step busTerminal(Item* t) {
        co_await first(point(t));
        t->other = place();
    }
    Step track(Item* t) {
        co_await first(shape(t));
        co_await object();
        t->layer = co_await object();
        if (!isItem(t->parent)) co_return;
        const int v = formatOf(t->parent);
        if (v > 8002) flag();
        if (v > 8999) skip(1);
    }
    Step bus(Item* t) {
        co_await first(shapeItem(t));
        const int v = formatOf(t);
        if (v > 16000) t->name = words();
        for (int left = i32(); left > 0; --left) t->more.push_back(co_await object());
        t->pads = co_await object();
        if (v > 16001) t->positions = co_await object();
    }
    Step boardShape(Item* t) {
        co_await first(shapeItem(t));
        if (formatOf(t) > 5999) flag();
        if (formatOf(t) > 11000) skip(4);
    }

    // ---- what a design keeps for itself ----
    // Its version is that of the design until it is known whom it belongs to; `flags` says that it is.
    int memberFormat(const Item* t) const { return t->flags ? formatOf(t) : m_design.version; }
    Step member(Item* t) { t->parent = co_await object(); t->flags = 1; }
    Step oldGrid(Item* t) {
        const bool inDesign = m_inDesign;
        if (!inDesign || (inDesign ? m_design.version : m_format) >= 0x835) co_await first(member(t));
        const int v = t->flags ? formatOf(t) : inDesign ? m_design.version : m_format;
        skip(v >= 9000 ? 12 : 8);
    }
    Step routing(Item* t) {
        const int v = memberFormat(t);
        co_await first(member(t));
        if (v >= 3000) skipMany(count(), 8);
        else co_await first(pass(v >= 0x839 ? "i6 b6 i4" : "i6"));
    }
    Step placement(Item* t) {
        co_await first(member(t));
        if (formatOf(t) > 0x1f41) skipMany(i32(), 4);
        else co_await first(pass("b4 i4"));
    }
    Step manufacture(Item* t) {
        co_await first(member(t));
        if (formatOf(t) < 10000) co_return;
        for (std::uint32_t left = count(); left > 0; --left) words();
        skipMany(count(), 4);
    }
    Step checks(Item* t) {
        if (memberFormat(t) <= 12999) co_return;
        co_await first(member(t));
        skipMany(count(), 8);
    }
    Step colours(Item* t) {
        static const Rows old{{0, kAny, "i2 b i6"}, {9000, kAny, "i"}, {0, kAny, "b i b i b i5 b i b8"}, {0, 0x837, "b"}, {0x838, kAny, "b2"}, {2001, kAny, "i b"}, {3000, kAny, "i b"},
                              {6000, kAny, "b2 i3"}, {7000, kAny, "o a b i b17"}, {7001, kAny, "b"}, {8000, kAny, "b4"}, {8000, 0x1f42, "b2"}, {8000, kAny, "b s"}, {0x1f43, kAny, "b8 i4"},
                              {9000, kAny, "b i"}, {9001, kAny, "b i"}, {0x2712, kAny, "b6 f"}, {0x2716, kAny, "b"}, {0x2717, kAny, "i2 b i2 b i2 b i b i b i b"}, {12001, kAny, "i b"},
                              {0x2ee6, kAny, "i b"}, {0x3e81, kAny, "i b"}, {13000, kAny, "b2 i b3 i i b2 i b2"}, {0x32c9, kAny, "i b"}, {14000, kAny, "i b i b b21"}, {14001, kAny, "b"},
                              {0x36b3, kAny, "b2"}, {15000, kAny, "i b2 i b4"}, {16001, kAny, "b2"}, {17000, kAny, "b i b i"}};
        co_await first(member(t));
        const int v = formatOf(t);
        if (v <= 17999) { co_await first(pass(v, old)); co_return; }
        skipMany(i32(), 8);
        for (int i = 0; i < 3; ++i) skipMany(i32(), 5);
        co_await first(pass("o a s f"));
    }
    Step designParameters(Item* t) {
        co_await first(member(t));
        const int v = formatOf(t);
        skipMany(i32(), 4);
        if (v > 8999) {
            words();
            for (std::uint32_t left = count(); left > 0; --left) m_design.parameters.push_back(i32());
        }
        if (v >= 13000) skip(1);
        if (v >= 14000) words();
        if (v >= 0x36b2) words();
        if (v >= 17000) words();
        if (v > 17999) co_await first(pass(kThermal));
        if (v >= 22000) skip(4);
        // Those the file is too old for.
        const auto forget = [&](std::size_t i) { if (i < m_design.parameters.size()) m_design.parameters[i] = 0; };
        if (v < 22000) forget(27), forget(31);
        if (v < 26000) forget(38);
    }
    Step defaults(Item* t) {
        static const Rows tail{{7000, kAny, "o4 s i3 b i2"}, {8001, kAny, "b s o b s o3"}, {0x1f43, kAny, "s"}, {9000, kAny, "o"}, {0x2716, kAny, "s"}, {0x2717, kAny, "o2 s i3 o2 s 1 i3"},
                               {12001, kAny, "o2 s"}, {0x2ee4, kAny, "s 12"}, {0x2ee6, kAny, "o4 s"}, {14000, kAny, "o6 s3 i3 1 i2 13"}, {0x36b2, kAny, "s"}, {0x36b3, kAny, "1 s i2"},
                               {16001, kAny, "i s"}, {18000, kAny, "1 i2 1 s i2 13"}};
        co_await first(item(t));
        const int v = formatOf(t);
        co_await first(pass(v > 12000 ? "o4" : "o3"));
        t->style = co_await object();   // of texts
        co_await first(pass("o s5 o b4"));
        if (v > 0x7d4) words();
        if (v > 0x7d6) t->name = words();   // the class of nets
        co_await first(pass(v, tail));
    }

    bool m_inDesign = false;
    Step root() {
        static const Rows tail{{12000, kAny, "o"}, {16000, kAny, "o2"}, {17000, kAny, "o"}, {22000, kAny, "o"}, {0x6d62, kAny, "s"}, {29001, kAny, "o"}, {30000, kAny, "o"}, {0x7531, kAny, "o"}, {0x36b1, kAny, "o"}};
        for (std::uint32_t left = u32(); left > 0; --left) co_await object();
        const int v = m_design.version = i32();
        if (v < 0 || v >= 31000) throw Damaged("This file of Easy-PC was saved by a newer version whose form is not known");
        m_byteFlags = v > 7999;
        m_design.product = v >= 0x1f44 ? i32() : 1;
        Design& t = m_design;
        co_await first(pass(v < 0x834 ? "i4 b i" : "i4"));
        t.areas = co_await object(), t.boards = co_await object(), t.coppers = co_await object();
        if (v > 2999) co_await object();
        t.layers = co_await object();
        if (v > 0x2713) co_await object();
        t.classes = co_await object(), t.symbols = co_await object(), t.nets = co_await object(), t.pads = co_await object();
        co_await object();
        t.texts = co_await object();
        co_await object();
        t.spacings = co_await object();
        co_await first(pass("o3"));
        t.parts = co_await object();
        co_await object();
        t.defaults = co_await object();
        co_await first(pass("o3"));
        t.buses = co_await object();
        co_await object();
        co_await first(pass(v < 0x835 ? "i3 o2" : "i o2"));
        t.isolation = i32();
        if (v > 3999) skip(8);
        t.thermal = i32();
        if (v > 15000) skip(4);
        if (v > 0x3e81) t.thermalAngled = u8() != 0;
        skip(4);
        if (v > 0x7d5) flag(), place();
        if (v > 0x835) co_await object();
        if (v > 2999) co_await first(pass("s b o")), t.upright = flag();
        if (v >= 0x2713) co_await object();
        co_await first(pass(v, tail));
        m_inDesign = true;
        if (v < 0x36b1) { co_await embedded("CScreenGrid"); co_await embedded("COldWorkingGrid"); }
        co_await embedded("CDesignColours");
        co_await embedded("CDesignView");
        if (v > 0x833) co_await embedded("CUnits");
        if (v > 0x834) co_await embedded("CRoutingParameters");
        if (v > 2999) co_await embedded("CPlacementParameters");
        if (v > 7999) co_await first(pass("o2"));
        if (v > 8000) co_await embedded("CDesignParameters");
        if (v >= 9000) { skip(8); co_await embedded("CUnits"); }
        if (v > 9999) co_await embedded("CManufactureData");
        if (v >= 13000) {
            co_await embedded("CCheckParameters");
            co_await embedded("CCheckParameters");
            co_await first(pass("o2"));
        }
        if (v > 22999) co_await embedded("CComponentRules");
        if (v > 23999) co_await embedded("CComponentColours");
        // Schematics before that kept no such setting and always turned their texts.
        if (!t.board) t.upright = t.upright || v <= 2999 || t.product == kCreator || t.product == kPro || t.product == kProto;
    }

    // ---- a project ----
    Step projectItem(Item* t) {
        skip(4);
        t->name = words(), words();
        if (m_format > 2) skip(5);
        if (m_format == 4) skip(4);
        if (m_format > 3) words();
        if (m_format > 4) words();
        co_return;
    }
    Step projectOf(std::vector<std::string>& boards, std::vector<std::string>& sheets) {
        if (u32() != 0) damaged();
        m_format = i32();
        if (m_format < 0 || m_format > 6) damaged();
        for (std::vector<std::string>* into : {&boards, &sheets}) {
            for (std::uint32_t left = count(); left > 0; --left) if (const Item* one = co_await object()) into->push_back(one->name);
        }
    }

    // ---- the classes by their names ----
    const std::map<std::string, Class>& classes() {
        if (!m_classes.empty()) return m_classes;
        const auto add = [&](std::initializer_list<const char*> names, What what, Kin kin, Step (Archive::*read)(Item*)) {
            for (const char* name : names) m_classes[name] = {what, kin, [this, read](Item* t) { return (this->*read)(t); }};
        };
        // Those whose own fields nobody needs, after what they have in common with others.
        const auto passed = [&](const char* name, What what, Kin kin, Step (Archive::*read)(Item*), Rows rows) {
            m_classes[name] = {what, kin, [this, read, rows](Item* t) { return passAfter(t, read, rows); }};
        };
        add({"CDesignItem"}, What::Other, Kin::Item, &Archive::item);
        add({"CAttributeName"}, What::AttributeName, Kin::Item, &Archive::attributeName);
        add({"CAttribute"}, What::Attribute, Kin::Item, &Archive::attribute);
        add({"CLineStyle"}, What::LineStyle, Kin::Item, &Archive::lineStyle);
        add({"CTypeFont"}, What::TypeFont, Kin::Item, &Archive::typeFont);
        add({"CTextStyle"}, What::TextStyle, Kin::Item, &Archive::textStyle);
        add({"CTrackStyle"}, What::TrackStyle, Kin::Item, &Archive::trackStyle);
        add({"CPadStyle"}, What::PadStyle, Kin::Item, &Archive::padStyle);
        add({"CPadStyleException"}, What::PadException, Kin::Item, &Archive::padException);
        add({"CLayerType"}, What::LayerType, Kin::Item, &Archive::layerType);
        add({"CLayer"}, What::Layer, Kin::Item, &Archive::layer);
        add({"CLayerSpan"}, What::LayerSpan, Kin::Item, &Archive::layerSpan);
        add({"CLayerArray"}, What::List, Kin::List, &Archive::layers);
        add({"CNetClass"}, What::NetClass, Kin::Item, &Archive::netClass);
        add({"CSpacings", "CDesignSpacings"}, What::Spacings, Kin::Item, &Archive::spacings);
        passed("CAttributeArray", What::List, Kin::List, &Archive::list, {{0, kAny, "o"}});
        passed("CBarcodeFont", What::Other, Kin::Item, &Archive::item, {{0, kAny, "i s i"}});
        passed("CHatchStyle", What::Other, Kin::Item, &Archive::item, {{0, kAny, "s b i f"}});
        passed("CNoteCategory", What::Other, Kin::Item, &Archive::item, {{0, kAny, "s i2 13 i2"}});
        add({"CDesignList", "CAttributeNameArray", "CLineStyleArray", "CTextStyleArray", "CTrackStyleArray", "CHatchStyleList", "CPadStyleArray", "CPadStyleExceptionList", "CLayerTypeList",
             "CLayerSpanArray", "CNetClassArray", "CNoteCategoryList", "CAreaArray", "CFreeCopperArray", "CFreeTextArray", "COverlayArray", "CTextInstanceArray", "CValuePositionArray",
             "CRulerStopArray", "CRulerStopSetArray", "COriginList", "CErrorArray", "CGroupList", "CSymbolInstanceArray", "CComponentInstanceArray", "CPadInstanceArray", "CCopperInstanceArray",
             "CCopperTerminalArray", "CNodeArray", "CConnectionArray", "CBusArray", "CBusTerminalArray", "CBoardArray", "CSheetArray", "CComponentColoursArray", "CComponentRulesArray",
             "CNameChangeList", "CSymbolArray", "CComponentArray", "CScmComponentArray", "CGrids"}, What::List, Kin::List, &Archive::list);
        add({"CSegment"}, What::Segment, Kin::Plain, &Archive::corner);
        add({"CCommonSegment", "CShapeSegment", "CTrackSegment"}, What::Segment, Kin::Corner, &Archive::corner);
        add({"CShape"}, What::Shape, Kin::Plain, &Archive::plainShape);
        add({"CCommonShape"}, What::Shape, Kin::Shape, &Archive::shape);
        add({"CDesignShape", "CDesignCutout"}, What::Shape, Kin::Shape, &Archive::designShape);
        add({"CShapeItem"}, What::ShapeItem, Kin::Item, &Archive::shapeItem);
        add({"CLayeredShapeItem"}, What::ShapeItem, Kin::Item, &Archive::layered);
        add({"CArea"}, What::Area, Kin::Item, &Archive::area);
        add({"CFreeCopper"}, What::Copper, Kin::Item, &Archive::copper);
        add({"CFreePad"}, What::FreePad, Kin::Item, &Archive::freePad);
        passed("CFreePadArray", What::List, Kin::List, &Archive::list, {{0, kAny, "b2 i"}});
        add({"CTextPosition", "CSymbolName"}, What::PinName, Kin::Item, &Archive::textPosition);
        add({"CFreeText"}, What::FreeText, Kin::Item, &Archive::freeText);
        add({"CValuePosition"}, What::ValuePosition, Kin::Item, &Archive::valuePosition);
        add({"CTextInstance"}, What::Other, Kin::Item, &Archive::textInstance);
        add({"CGroup"}, What::Other, Kin::Item, &Archive::group);
        passed("CDimension", What::Other, Kin::Item, &Archive::group, {{0, kAny, "o i13"}, {14003, kAny, "s 12"}, {18000, kAny, "i5 1 i s2 i b2 i8 1"}, {29000, kAny, "i4"}, {29002, kAny, "o i o i f2 1 f"}});
        add({"COrigin", "CPlaceOrigin", "CSymbolNameOrigin"}, What::Other, Kin::Item, &Archive::origin);
        passed("CError", What::Other, Kin::Item, &Archive::item, {{0, kAny, "i o i4"}, {8002, kAny, "s"}, {13000, kAny, "1"}});
        passed("CRulerStopSet", What::Other, Kin::Item, &Archive::item, {{0, kAny, "s o2"}});
        add({"CSymbol"}, What::Symbol, Kin::Own, &Archive::symbol);
        add({"CScmComponent"}, What::ScmComponent, Kin::Own, &Archive::scmComponent);
        add({"CPcbComponent"}, What::PcbComponent, Kin::Own, &Archive::pcbComponent);
        add({"CComponent"}, What::Component, Kin::Item, &Archive::component);
        add({"CGate"}, What::Gate, Kin::Item, &Archive::gate);
        add({"CGateMap"}, What::GateMap, Kin::Item, &Archive::gateMap);
        add({"CGatePin"}, What::GatePin, Kin::Item, &Archive::gatePin);
        add({"CDesignArray", "CGateArray", "CGateMapArray", "CGatePinArray"}, What::List, Kin::Plain, &Archive::array);
        add({"CPinName", "CPinNumber"}, What::PinName, Kin::Item, &Archive::pinName);
        add({"CPinNameInstance", "CPinNumberInstance"}, What::PinNameInstance, Kin::Item, &Archive::pinNameInstance);
        add({"CSymbolInstance"}, What::SymbolInstance, Kin::Item, &Archive::symbolInstance);
        add({"CComponentInstance"}, What::ComponentInstance, Kin::Item, &Archive::componentInstance);
        add({"CPadInstance"}, What::PadInstance, Kin::Item, &Archive::padInstance);
        add({"CCopperInstance"}, What::Other, Kin::Item, &Archive::copperInstance);
        add({"CNet"}, What::Net, Kin::Item, &Archive::net);
        passed("CNetArray", What::List, Kin::List, &Archive::list, {{0, kAny, "i"}});
        add({"CNetName"}, What::NetName, Kin::Item, &Archive::netName);
        add({"CNode"}, What::Node, Kin::Item, &Archive::node);
        add({"CConnection"}, What::Connection, Kin::Item, &Archive::connection);
        add({"CConnectPoint"}, What::Other, Kin::Item, &Archive::point);
        add({"CJunction"}, What::Junction, Kin::Item, &Archive::point);
        add({"CCopperTerminal"}, What::CopperTerminal, Kin::Item, &Archive::point);
        add({"CVia"}, What::Via, Kin::Item, &Archive::via);
        add({"CBusTerminal"}, What::BusTerminal, Kin::Item, &Archive::busTerminal);
        add({"CTrack"}, What::Track, Kin::Shape, &Archive::track);
        add({"CBus"}, What::Bus, Kin::Item, &Archive::bus);
        add({"CBoard"}, What::Board, Kin::Item, &Archive::boardShape);
        passed("CSheet", What::Other, Kin::Item, &Archive::item, {{0, kAny, "s"}});
        passed("CNameChange", What::Other, Kin::Item, &Archive::item, {{0, kAny, "i s2"}});
        passed("CUnits", What::Other, Kin::Data, &Archive::member, {{0, kAny, "i2"}});
        add({"CDesignColours"}, What::Other, Kin::Data, &Archive::colours);
        add({"CRoutingParameters"}, What::Other, Kin::Data, &Archive::routing);
        add({"CCheckParameters"}, What::Other, Kin::Data, &Archive::checks);
        add({"CPlacementParameters"}, What::Other, Kin::Data, &Archive::placement);
        add({"CManufactureData"}, What::Other, Kin::Data, &Archive::manufacture);
        add({"CDesignParameters"}, What::Other, Kin::Data, &Archive::designParameters);
        add({"COldWorkingGrid"}, What::Other, Kin::Data, &Archive::oldGrid);
        passed("CDesignView", What::Other, Kin::Item, &Archive::item, {{0, kAny, "i3"}});
        passed("CGrid", What::Other, Kin::Item, &Archive::item, {{0, kAny, "s b i2 b i2 b i b2 i5 b"}, {17000, kAny, "b"}, {20000, kAny, "b"}});
        passed("CScreenGrid", What::Other, Kin::Item, &Archive::item, {{0, kAny, "i"}, {9000, kAny, "i b3"}, {13000, kAny, "b"}});
        add({"CDefaults"}, What::Defaults, Kin::Item, &Archive::defaults);
        passed("CComponentRules", What::Other, Kin::Item, &Archive::item, {{0, kAny, "o"}});
        passed("CComponentColours", What::Other, Kin::Item, &Archive::item, {{0, kAny, "o"}});
        add({"CProjectItem"}, What::Other, Kin::Plain, &Archive::projectItem);
        return m_classes;
    }
    Step passAfter(Item* t, Step (Archive::*read)(Item*), const Rows& rows) {
        co_await first((this->*read)(t));
        co_await first(pass(formatOf(t), rows));
    }
    std::map<std::string, Class> m_classes;
};

// The title from the properties Windows shows of a file.
std::string titleOf(const std::string& d) {
    const auto u32 = [&](std::size_t at) { std::uint32_t v = 0; if (at + 4 <= d.size()) for (int i = 3; i >= 0; --i) v = v << 8 | static_cast<unsigned char>(d[at + static_cast<std::size_t>(i)]); return std::size_t{v}; };
    if (d.size() < 48) return {};
    const std::size_t section = u32(44);
    for (std::size_t i = 0; i < std::min<std::size_t>(u32(section + 4), 200); ++i) {
        if (u32(section + 8 + i * 8) != 2) continue;
        const std::size_t at = section + u32(section + 12 + i * 8), length = u32(at + 4);
        if ((u32(at) & 0xFFFF) != 30 || at + 8 > d.size() || length > d.size() - at - 8) return {};
        const std::string raw = d.substr(at + 8, length);
        return asUtf8(raw.substr(0, raw.find('\0')));
    }
    return {};
}

std::string streamOf(const std::map<std::string, std::string>& streams, const std::string& name) {
    const auto found = streams.find(name);
    return found == streams.end() ? std::string() : found->second;
}

}  // namespace

int kindOfFile(const std::string& bytes) {
    if (bytes.rfind("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 0) != 0) return 0;
    const std::string type = streamOf(readCompoundFile(bytes), "\x05" "FileType");
    const std::string first = type.substr(0, type.find_first_of(std::string("\n\r\0", 3)));
    return first == "PCB Design" ? 1 : first == "Schematic Design" ? 2 : 0;
}

Design readDesign(const std::string& bytes) {
    const std::map<std::string, std::string> streams = readCompoundFile(bytes);
    const std::string contents = streamOf(streams, "Contents");
    Design made;
    made.board = streamOf(streams, "\x05" "FileType").rfind("PCB", 0) == 0;
    if (contents.empty()) throw Damaged("The file of Easy-PC cannot be read: the file is damaged");
    Archive(contents, made).design();
    made.title = titleOf(streamOf(streams, "\x05" "SummaryInformation"));
    return made;
}

std::pair<std::vector<std::string>, std::vector<std::string>> readProject(const std::string& bytes) {
    Design none;
    return Archive(bytes, none).project();
}

std::vector<std::string> pinList(const std::string& list, std::string* shown) {
    std::string rest = list;
    if (const std::size_t mark = rest.find('='); mark != std::string::npos) {
        if (shown) *shown = rest.substr(0, mark);
        rest = rest.substr(mark + 1);
    }
    std::vector<std::string> made;
    std::string one;
    const auto number = [](const std::string& text) { return !text.empty() && text.size() < 7 && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; }) ? std::stoi(text) : -1; };
    const auto take = [&] {
        const std::size_t dash = one.find('-');
        const int from = dash == std::string::npos ? -1 : number(one.substr(0, dash)), to = dash == std::string::npos ? -1 : number(one.substr(dash + 1));
        if (from >= 0 && to >= from && to - from < 10'000) for (int i = from; i <= to; ++i) made.push_back(std::to_string(i));
        else if (!one.empty()) made.push_back(one);
        one.clear();
    };
    for (const char c : rest) if (c == ',' || c == '+') take(); else one += c;
    take();
    return made;
}

}  // namespace ctrleda::io::easypc
