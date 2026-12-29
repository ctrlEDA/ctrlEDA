#include "ctrleda/io/PartSource.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "ctrleda/core/PinSwap.h"
#include "ctrleda/io/KicadImport.h"

namespace ctrleda::io {

using nlohmann::json;

namespace {

std::string at(const json& j, const char* key) {
    if (!j.is_object() || !j.contains(key)) return {};
    const json& value = j[key];
    return value.is_string() ? value.get<std::string>() : value.is_number() || value.is_boolean() ? value.dump() : std::string();
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string trimmed(const std::string& text) {
    const std::size_t from = text.find_first_not_of(" \t\r\n"), to = text.find_last_not_of(" \t\r\n");
    return from == std::string::npos ? std::string() : text.substr(from, to - from + 1);
}

// "Library:R_0603;Library:R_0805": several, the first the usual one.
std::vector<std::string> several(const std::string& text) {
    std::vector<std::string> list;
    std::string word;
    for (char c : text + ";") {
        if (c != ';' && c != '\t' && c != '\r' && c != '\n') word += c;
        else if (word = trimmed(word); !word.empty()) list.push_back(word), word.clear();
        else word.clear();
    }
    return list;
}

std::string withoutLibrary(const std::string& id) {
    const std::size_t colon = id.find(':');
    return colon == std::string::npos ? id : id.substr(colon + 1);
}

// Key=value;Key={value};... with the keys in small letters.
std::map<std::string, std::string> pairsOf(const std::string& connection) {
    std::map<std::string, std::string> pairs;
    std::size_t i = 0;
    while (i < connection.size()) {
        const std::size_t equals = connection.find('=', i);
        if (equals == std::string::npos) break;
        const std::string key = lower(trimmed(connection.substr(i, equals - i)));
        std::size_t from = equals + 1, end;
        std::string value;
        if (from < connection.size() && connection[from] == '{') {
            end = connection.find('}', from);
            if (end == std::string::npos) break;
            value = connection.substr(from + 1, end - from - 1);
            end = connection.find(';', end);
        } else {
            end = connection.find(';', from);
            value = trimmed(connection.substr(from, end == std::string::npos ? std::string::npos : end - from));
        }
        pairs[key] = value;
        if (end == std::string::npos) break;
        i = end + 1;
    }
    return pairs;
}

void replaceAll(std::string& text, const std::string& from, const std::string& to) {
    for (std::size_t i = text.find(from); i != std::string::npos; i = text.find(from, i + to.size())) text.replace(i, from.size(), to);
}

json parsed(const std::string& text, const char* what) {
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded()) throw std::runtime_error(std::string("The answer for ") + what + " is not JSON");
    return j;
}

void readAnswer(const json& j, SourcePart& part) {
    part.id = at(j, "id");
    part.name = at(j, "name").empty() ? part.id : at(j, "name");
    part.description = at(j, "description"), part.keywords = at(j, "keywords");
    if (const std::string symbol = at(j, "symbolIdStr"); !symbol.empty()) part.symbols = several(symbol);
    if (j.contains("fields") && j["fields"].is_object()) {
        for (const auto& [name, field] : j["fields"].items()) {
            const std::string value = field.is_string() ? field.get<std::string>() : at(field, "value"), key = lower(name);
            if (key == "footprint") part.footprints = several(value);
            else if (key == "description") part.description = value;
            else if (key == "keywords") part.keywords = value;
            else if (key != "reference") part.fields.push_back({name, value});
        }
    }
    json pins;
    for (const char* key : {"pin_map", "pin_maps", "associated_footprints"}) if (j.contains(key)) pins[key] = j[key];
    if (!pins.is_null()) part.pins = pins.contains("pin_maps") ? pins.dump() : pins["pin_map"].dump();
}

// KiCad's map of pins to pads in the form a field of a part has: 1=A1 2=[A2,A3].
std::string pinMapOf(const SourcePart& part, const std::string& footprint) {
    const json j = json::parse(part.pins, nullptr, false);
    std::map<std::string, std::vector<std::string>> pads;
    if (j.is_array()) {
        for (const json& one : j) {
            const std::string pin = at(one, "sym");
            if (pin.empty() || !one.contains("fp")) continue;
            if (one["fp"].is_array()) { for (const json& pad : one["fp"]) if (pad.is_string()) pads[pin].push_back(pad.get<std::string>()); }
            else if (const std::string pad = at(one, "fp"); !pad.empty()) pads[pin].push_back(pad);
        }
    } else if (j.is_object() && j.contains("pin_maps") && j["pin_maps"].is_array()) {
        // The map the footprint asks for.
        std::string wanted;
        if (j.contains("associated_footprints") && j["associated_footprints"].is_array()) {
            for (const json& one : j["associated_footprints"]) if (withoutLibrary(at(one, "footprint")) == withoutLibrary(footprint)) wanted = at(one, "map");
        }
        for (const json& map : j["pin_maps"]) {
            if (wanted.empty() || at(map, "name") != wanted || !map.contains("entries") || !map["entries"].is_array()) continue;
            for (const json& one : map["entries"]) if (!at(one, "pin").empty() && !at(one, "pad").empty()) pads[at(one, "pin")].push_back(at(one, "pad"));
        }
    }
    std::map<std::string, std::string> map;
    for (const auto& [pin, list] : pads) {
        std::string all;
        for (const std::string& pad : list) all += (all.empty() ? "" : ",") + pad;
        if (list.size() > 1) all = "[" + all + "]";
        if (all != pin) map[pin] = all;
    }
    return map.empty() ? std::string() : core::writePinMap(map);
}

}  // namespace

PartSource readPartSource(const std::string& text) {
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("source") || !j["source"].is_object()) throw std::runtime_error("This file is no source of parts");
    PartSource source;
    source.text = text;
    source.name = at(j, "name"), source.description = at(j, "description");
    const json& from = j["source"];
    const std::string type = lower(at(from, "type"));
    if (type == "rest_api") {
        source.kind = PartSource::Kind::Web;
        source.url = at(from, "root_url"), source.token = at(from, "token");
        source.version = at(from, "api_version").empty() ? "v1" : at(from, "api_version");
        return source;
    }
    if (type != "odbc" && type != "sqlite" && type != "access" && !type.empty()) throw std::runtime_error("A source of parts of the type " + type + " is not known");
    source.kind = type == "sqlite" ? PartSource::Kind::Sqlite : type == "access" ? PartSource::Kind::Access : PartSource::Kind::Odbc;
    source.path = at(from, "path"), source.dsn = at(from, "dsn"), source.connection = at(from, "connection_string"), source.user = at(from, "username"), source.password = at(from, "password");
    if (from.contains("timeout_seconds") && from["timeout_seconds"].is_number()) source.timeout = std::clamp(from["timeout_seconds"].get<int>(), 1, 600);
    if (!j.contains("libraries") || !j["libraries"].is_array()) return source;
    for (const json& entry : j["libraries"]) {
        if (!entry.is_object()) continue;
        PartSource::Table table;
        table.name = at(entry, "name"), table.table = at(entry, "table"), table.key = at(entry, "key"), table.symbols = at(entry, "symbols"), table.footprints = at(entry, "footprints"), table.pins = at(entry, "pins");
        if (entry.contains("properties")) {
            const json& more = entry["properties"];
            table.description = at(more, "description"), table.keywords = at(more, "keywords"), table.footprintFilters = at(more, "footprint_filters");
        }
        if (entry.contains("fields") && entry["fields"].is_array()) {
            for (const json& field : entry["fields"]) {
                const std::string name = at(field, "name"), column = at(field, "column");
                if (column.empty()) continue;
                // As the first versions of KiCad had it.
                if (name == "ki_description") table.description = column;
                else if (name == "ki_fp_filters") table.footprintFilters = column;
                else table.columns.push_back({column, name.empty() ? column : name});
            }
        }
        source.tables.push_back(std::move(table));
    }
    return source;
}

std::string writePartSource(const PartSource& source) {
    json j = json::parse(source.text, nullptr, false);
    if (!j.is_object()) j = json::object();
    if (!j.contains("meta")) j["meta"] = {{"version", source.kind == PartSource::Kind::Web ? json(1.0) : json(1)}};
    j["name"] = source.name, j["description"] = source.description;
    json& from = j["source"];
    if (!from.is_object()) from = json::object();
    if (source.kind == PartSource::Kind::Web) {
        from["type"] = "REST_API", from["root_url"] = source.url, from["api_version"] = source.version, from["token"] = source.token;
        if (!from.contains("timeout_parts_seconds")) from["timeout_parts_seconds"] = 60, from["timeout_categories_seconds"] = 600;
        return j.dump(4) + "\n";
    }
    from["type"] = source.kind == PartSource::Kind::Sqlite ? "sqlite" : source.kind == PartSource::Kind::Access ? "access" : "odbc";
    from["path"] = source.path, from["dsn"] = source.dsn, from["connection_string"] = source.connection, from["username"] = source.user, from["password"] = source.password, from["timeout_seconds"] = source.timeout;
    // What a table and a field say beyond what is known here is taken from the file before.
    const json before = j.contains("libraries") && j["libraries"].is_array() ? j["libraries"] : json::array();
    j["libraries"] = json::array();
    for (const PartSource::Table& table : source.tables) {
        json entry = json::object();
        for (const json& old : before) if (at(old, "table") == table.table && at(old, "name") == table.name) entry = old;
        entry["name"] = table.name, entry["table"] = table.table, entry["key"] = table.key, entry["symbols"] = table.symbols, entry["footprints"] = table.footprints;
        if (!table.pins.empty() || entry.contains("pins")) entry["pins"] = table.pins;
        json& more = entry["properties"];
        if (!more.is_object()) more = json::object();
        for (const auto& [key, value] : {std::pair<const char*, const std::string*>{"description", &table.description}, {"keywords", &table.keywords}, {"footprint_filters", &table.footprintFilters}}) {
            if (value->empty()) more.erase(key); else more[key] = *value;
        }
        const json fields = entry.contains("fields") && entry["fields"].is_array() ? entry["fields"] : json::array();
        entry["fields"] = json::array();
        for (const PartSource::Column& column : table.columns) {
            json field = {{"visible_on_add", lower(column.field) == "value"}, {"visible_in_chooser", true}, {"show_name", false}};
            for (const json& old : fields) if (at(old, "column") == column.column) field = old;
            field["column"] = column.column, field["name"] = column.field;
            entry["fields"].push_back(field);
        }
        j["libraries"].push_back(entry);
    }
    return j.dump(4) + "\n";
}

PartSource atHome(PartSource source, const std::string& folder) {
    for (std::string* text : {&source.path, &source.connection}) replaceAll(*text, "${CWD}", folder);
    if (source.kind == PartSource::Kind::Odbc && !source.connection.empty()) {
        const auto pairs = pairsOf(source.connection);
        const auto driver = pairs.find("driver"), file = pairs.find("database");
        if (driver != pairs.end() && file != pairs.end() && lower(driver->second).find("sqlite") != std::string::npos) source.kind = PartSource::Kind::Sqlite, source.path = file->second;
    }
    return source;
}

SourcePart partOfRow(const PartSource::Table& table, const std::map<std::string, std::string>& row) {
    const auto of = [&](const std::string& column) {
        const auto found = row.find(column);
        return column.empty() || found == row.end() ? std::string() : trimmed(found->second);
    };
    SourcePart part;
    part.id = part.name = of(table.key), part.group = table.name.empty() ? table.table : table.name;
    part.symbols = several(of(table.symbols)), part.footprints = several(of(table.footprints));
    part.description = of(table.description), part.keywords = of(table.keywords), part.pins = of(table.pins);
    for (const PartSource::Column& column : table.columns) {
        if (!row.count(column.column)) continue;
        const std::string key = lower(column.field), value = of(column.column);
        if (key == "footprint") {
            if (column.column != table.footprints && !value.empty()) part.footprints = several(value);
        } else if (key == "description") {
            part.description = value;
        } else if (key == "keywords") {
            part.keywords = value;
        } else {
            part.fields.push_back({column.field, value});
        }
    }
    return part;
}

std::vector<SourceGroup> groupsOf(const std::string& text) {
    std::vector<SourceGroup> groups;
    const json j = parsed(text, "the categories");
    if (!j.is_array()) throw std::runtime_error("The server did not send a list of categories");
    for (const json& one : j) if (!at(one, "id").empty()) groups.push_back({at(one, "id"), at(one, "name").empty() ? at(one, "id") : at(one, "name")});
    return groups;
}

std::vector<SourcePart> partsOfGroup(const std::string& text, const std::string& group, std::vector<bool>* complete) {
    std::vector<SourcePart> parts;
    const json j = parsed(text, "a category");
    if (!j.is_array()) throw std::runtime_error("The server did not send a list of parts");
    for (const json& one : j) {
        if (at(one, "id").empty()) continue;
        SourcePart part;
        readAnswer(one, part);
        part.group = group;
        parts.push_back(std::move(part));
        // Some servers send all of a part in the list already.
        if (complete) complete->push_back(one.contains("fields") && one["fields"].is_object() && one.contains("symbolIdStr"));
    }
    return parts;
}

SourcePart partOfAnswer(const std::string& text, const std::string& group) {
    const json j = parsed(text, "a part");
    if (at(j, "id").empty()) throw std::runtime_error("The server did not send a part");
    SourcePart part;
    readAnswer(j, part);
    part.group = group;
    return part;
}

std::string sourceAddress(const PartSource& source, const std::string& what) {
    std::string address = source.url;
    if (!address.empty() && address.back() != '/') address += '/';
    if (!source.version.empty()) address += source.version + "/";
    return address + what;
}

std::vector<core::SymbolDef> partsForLibrary(const std::vector<SourcePart>& parts, const std::map<std::string, core::SymbolDef>& symbols, std::vector<std::string>* notes) {
    std::vector<core::SymbolDef> made;
    std::map<std::string, int> names, missing;
    int nameless = 0;
    for (const SourcePart& part : parts) ++names[part.name];
    std::set<std::string> used;
    for (const SourcePart& part : parts) {
        if (part.name.empty()) {
            ++nameless;
            continue;
        }
        const core::SymbolDef* from = nullptr;
        for (const std::string& symbol : part.symbols) {
            auto found = symbols.find(symbol);
            if (found == symbols.end()) found = symbols.find(withoutLibrary(symbol));
            if (found != symbols.end()) {
                from = &found->second;
                break;
            }
        }
        if (!from) {
            ++missing[part.symbols.empty() ? std::string() : part.symbols.front()];
            continue;
        }
        core::SymbolDef one = *from;
        one.name = names[part.name] > 1 || symbols.count(part.name) ? part.group + "/" + part.name : part.name;
        for (int n = 2; !used.insert(one.name).second; ++n) one.name = part.group + "/" + part.name + " (" + std::to_string(n) + ")";
        one.value = part.name;
        if (!part.footprints.empty()) one.footprint = withoutLibrary(part.footprints.front());
        if (!part.description.empty()) one.fields["description"] = part.description;
        if (!part.keywords.empty()) one.fields["keywords"] = part.keywords;
        for (const auto& [name, value] : part.fields) {
            if (lower(name) == "value") {
                if (!value.empty()) one.value = value;
            } else if (lower(name) != "reference" && !name.empty()) {
                if (value.empty()) one.fields.erase(kicadFieldName(name)); else one.fields[kicadFieldName(name)] = value;
            }
        }
        if (part.footprints.size() > 1) {
            std::string all;
            for (std::size_t i = 1; i < part.footprints.size(); ++i) all += (all.empty() ? "" : "; ") + withoutLibrary(part.footprints[i]);
            one.fields["other_footprints"] = all;
        }
        if (!part.pins.empty()) if (const std::string map = pinMapOf(part, part.footprints.empty() ? std::string() : part.footprints.front()); !map.empty()) one.fields[core::kPinMapField] = map;
        made.push_back(std::move(one));
    }
    if (notes) {
        if (nameless) notes->push_back(std::to_string(nameless) + " parts have no name and were left out");
        for (const auto& [symbol, count] : missing) {
            notes->push_back(symbol.empty() ? std::to_string(count) + " parts name no symbol and were left out" : std::to_string(count) + " parts were left out: the symbol " + symbol + " is in no library");
        }
    }
    return made;
}

}  // namespace ctrleda::io
