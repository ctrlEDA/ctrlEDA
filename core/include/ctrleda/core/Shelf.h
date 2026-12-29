#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace ctrleda::core {

struct Footprint;
struct SymbolDef;
// What a part is made of: its pads or its pins.
std::size_t piecesOf(const Footprint& footprint);
std::size_t piecesOf(const SymbolDef& symbol);

// A part of a library that is read when it is used first. Until then there is its head: everything but the pads, pins
// and drawings, which are most of it. Read by several threads at once if need be.
template <typename T>
class ShelfPart {
public:
    ShelfPart(std::string name, T part) : m_name(std::move(name)) { m_whole.emplace(m_name, std::move(part)), m_ready = true; }
    // `read` gives the whole part; it must not throw.
    ShelfPart(std::string name, T head, std::size_t pieces, std::function<T()> read) : m_name(std::move(name)), m_head(std::move(head)), m_pieces(pieces), m_read(std::move(read)) {}
    ShelfPart(const ShelfPart& other) : m_name(other.m_name) { m_whole.emplace(m_name, other.whole().second), m_ready = true; }

    const std::pair<const std::string, T>& whole() const {
        std::call_once(m_once, [this] {
            if (m_ready) return;
            m_whole.emplace(m_name, m_read());
            m_ready = true;
            m_read = nullptr;
        });
        return *m_whole;
    }
    T& change() { return whole(), m_whole->second; }
    const std::string& name() const { return m_name; }
    bool isRead() const { return m_ready; }
    const T& head() const { return m_ready ? m_whole->second : *m_head; }
    std::size_t pieces() const { return m_ready ? piecesOf(m_whole->second) : m_pieces; }

private:
    std::string m_name;
    std::optional<T> m_head;
    std::size_t m_pieces = 0;
    mutable std::function<T()> m_read;
    mutable std::once_flag m_once;
    mutable std::optional<std::pair<const std::string, T>> m_whole;
    mutable std::atomic<bool> m_ready{false};
};

// The parts of the libraries by their names. It is used as a std::map from the name to the part; a part not used yet is
// read when an iterator to it is followed. To look through all of them go through heads(): that reads none.
template <typename T>
class Shelf {
    using Parts = std::map<std::string, std::shared_ptr<ShelfPart<T>>>;

public:
    using key_type = std::string;
    using mapped_type = T;
    using value_type = std::pair<const std::string, T>;

    class const_iterator {
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type = std::pair<const std::string, T>;
        using difference_type = std::ptrdiff_t;
        using pointer = const value_type*;
        using reference = const value_type&;
        const_iterator() = default;
        explicit const_iterator(typename Parts::const_iterator at) : m_at(at) {}
        reference operator*() const { return m_at->second->whole(); }
        pointer operator->() const { return &m_at->second->whole(); }
        const_iterator& operator++() { return ++m_at, *this; }
        const_iterator operator++(int) { const_iterator was = *this; return ++m_at, was; }
        const_iterator& operator--() { return --m_at, *this; }
        const_iterator operator--(int) { const_iterator was = *this; return --m_at, was; }
        bool operator==(const const_iterator& other) const { return m_at == other.m_at; }
        // What is known of the part without reading it.
        const T& head() const { return m_at->second->head(); }

    private:
        friend class Shelf;
        typename Parts::const_iterator m_at;
    };
    using iterator = const_iterator;

    // A part in the row of heads(): what it is called, all but its pads, pins and drawings, and how many pads or pins it has.
    struct Head {
        const std::string& name;
        const T& part;
        std::size_t pieces;
    };
    class Heads {
    public:
        class iterator {
        public:
            explicit iterator(typename Parts::const_iterator at) : m_at(at) {}
            Head operator*() const { return {m_at->first, m_at->second->head(), m_at->second->pieces()}; }
            iterator& operator++() { return ++m_at, *this; }
            bool operator==(const iterator& other) const { return m_at == other.m_at; }

        private:
            typename Parts::const_iterator m_at;
        };
        iterator begin() const { return iterator(m_parts->begin()); }
        iterator end() const { return iterator(m_parts->end()); }

    private:
        friend class Shelf;
        explicit Heads(const Parts& parts) : m_parts(&parts) {}
        const Parts* m_parts;
    };

    Shelf() = default;
    Shelf(const std::map<std::string, T>& parts) { for (const auto& [name, part] : parts) (*this)[name] = part; }
    Shelf(std::initializer_list<std::pair<const std::string, T>> parts) : Shelf(std::map<std::string, T>(parts)) {}

    const_iterator begin() const { return const_iterator(m_parts.begin()); }
    const_iterator end() const { return const_iterator(m_parts.end()); }
    Heads heads() const { return Heads(m_parts); }
    std::size_t size() const { return m_parts.size(); }
    bool empty() const { return m_parts.empty(); }
    std::size_t count(const std::string& name) const { return m_parts.count(name); }
    const_iterator find(const std::string& name) const { return const_iterator(m_parts.find(name)); }
    const T& at(const std::string& name) const { return m_parts.at(name)->whole().second; }

    // To be changed: a part that another shelf holds too is made this one's own.
    T& operator[](const std::string& name) {
        std::shared_ptr<ShelfPart<T>>& part = m_parts[name];
        if (!part) part = std::make_shared<ShelfPart<T>>(name, T{});
        else if (part.use_count() > 1) part = std::make_shared<ShelfPart<T>>(*part);
        return part->change();
    }
    void put(std::shared_ptr<ShelfPart<T>> part) {
        const std::string name = part->name();
        m_parts[name] = std::move(part);
    }
    bool emplace(const std::string& name, T part) { return m_parts.emplace(name, std::make_shared<ShelfPart<T>>(name, std::move(part))).second; }
    std::size_t erase(const std::string& name) { return m_parts.erase(name); }
    void clear() { m_parts.clear(); }
    // How many of the parts were read whole.
    std::size_t read() const {
        std::size_t count = 0;
        for (const auto& [name, part] : m_parts) count += part->isRead();
        return count;
    }

private:
    Parts m_parts;
};

using Footprints = Shelf<Footprint>;
using Symbols = Shelf<SymbolDef>;

}  // namespace ctrleda::core
