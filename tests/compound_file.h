#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// A small OLE compound file: every stream in whole 512-byte sectors (no mini stream: its cutoff is 0).
inline std::string compoundFile(const std::vector<std::pair<std::string, std::string>>& streams) {
    // Directory: root, then storages and streams ("Board6/Data" makes "Board6" with "Data" in it).
    struct Entry {
        std::string name;
        int type;
        std::uint32_t left = 0xFFFFFFFF, right = 0xFFFFFFFF, child = 0xFFFFFFFF, start = 0xFFFFFFFE, size = 0;
    };
    std::vector<Entry> entries = {{"Root Entry", 5}};
    std::vector<std::string> data;
    std::map<std::string, std::size_t> storages;
    const auto link = [&](std::size_t parent, std::size_t child) {
        // Each new child hangs on the right of the last one.
        if (entries[parent].child == 0xFFFFFFFF) {
            entries[parent].child = static_cast<std::uint32_t>(child);
            return;
        }
        std::size_t at = entries[parent].child;
        while (entries[at].right != 0xFFFFFFFF) at = entries[at].right;
        entries[at].right = static_cast<std::uint32_t>(child);
    };
    for (const auto& [path, bytes] : streams) {
        std::size_t parent = 0;
        std::string name = path;
        for (std::size_t slash = path.find('/'), from = 0; slash != std::string::npos; from = slash + 1, slash = path.find('/', from)) {
            const std::string storage = path.substr(0, slash);
            if (!storages.count(storage)) {
                storages[storage] = entries.size();
                entries.push_back({path.substr(from, slash - from), 1});
                link(parent, entries.size() - 1);
            }
            parent = storages[storage];
            name = path.substr(slash + 1);
        }
        entries.push_back({name, 2});
        entries.back().size = static_cast<std::uint32_t>(bytes.size());
        data.push_back(bytes);
        link(parent, entries.size() - 1);
    }
    // Sectors: 0 the FAT, then the directory, then the streams.
    const std::size_t dirSectors = (entries.size() * 128 + 511) / 512;
    std::vector<std::uint32_t> fat = {0xFFFFFFFD};
    for (std::size_t i = 0; i < dirSectors; ++i) fat.push_back(i + 1 < dirSectors ? static_cast<std::uint32_t>(fat.size() + 1) : 0xFFFFFFFE);
    std::string body;
    std::size_t streamIndex = 0;
    for (Entry& e : entries) {
        if (e.type != 2) continue;
        const std::string& bytes = data[streamIndex++];
        const std::size_t count = std::max<std::size_t>(1, (bytes.size() + 511) / 512);
        e.start = static_cast<std::uint32_t>(fat.size());
        for (std::size_t i = 0; i < count; ++i) fat.push_back(i + 1 < count ? static_cast<std::uint32_t>(fat.size() + 1) : 0xFFFFFFFE);
        std::string padded = bytes;
        padded.resize(count * 512, '\0');
        body += padded;
    }
    if (fat.size() > 128) throw std::runtime_error("too much for one sector of the table");
    const auto put32 = [](std::string& out, std::size_t at, std::uint32_t v) { std::memcpy(&out[at], &v, 4); };
    const auto put16 = [](std::string& out, std::size_t at, std::uint16_t v) { std::memcpy(&out[at], &v, 2); };
    std::string header(512, '\0');
    header.replace(0, 8, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8);
    put16(header, 0x1A, 3);
    put16(header, 0x1C, 0xFFFE);
    put16(header, 0x1E, 9);
    put16(header, 0x20, 6);
    put32(header, 0x2C, 1);
    put32(header, 0x30, 1);
    put32(header, 0x38, 0);   // every stream in sectors
    put32(header, 0x3C, 0xFFFFFFFE);
    put32(header, 0x44, 0xFFFFFFFE);
    for (int i = 0; i < 109; ++i) put32(header, 0x4C + 4 * i, i == 0 ? 0 : 0xFFFFFFFF);
    std::string fatSector(512, '\xFF');
    for (std::size_t i = 0; i < fat.size(); ++i) put32(fatSector, 4 * i, fat[i]);
    std::string dir(dirSectors * 512, '\0');
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const std::size_t at = i * 128;
        for (std::size_t k = 0; k < entries[i].name.size(); ++k) put16(dir, at + 2 * k, static_cast<unsigned char>(entries[i].name[k]));
        put16(dir, at + 0x40, static_cast<std::uint16_t>(2 * entries[i].name.size() + 2));
        dir[at + 0x42] = static_cast<char>(entries[i].type);
        put32(dir, at + 0x44, entries[i].left);
        put32(dir, at + 0x48, entries[i].right);
        put32(dir, at + 0x4C, entries[i].child);
        put32(dir, at + 0x74, entries[i].start);
        put32(dir, at + 0x78, entries[i].size);
    }
    return header + fatSector + dir + body;
}
