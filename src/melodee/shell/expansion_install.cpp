// SPDX-License-Identifier: MIT
// Copyright (C) 2026 Kerem Kilic (Ellic Studio)
#include "melodee/shell/expansion_install.h"
#include <juce_core/juce_core.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <vector>

namespace melodee {
namespace fs = std::filesystem;

struct ExpansionInstall::Inside {
    std::unique_ptr<juce::ZipFile> zip;
    std::string folder, title;
    std::vector<uint32_t> crcs; // each entry's CRC-32, from the zip's central directory; empty when unread
    int next = 0;
    unsigned done = 0;
};

ExpansionInstall::ExpansionInstall() : inside(std::make_unique<Inside>()) {}
ExpansionInstall::~ExpansionInstall() = default;
const std::string& ExpansionInstall::folder() const { return inside->folder; }
const std::string& ExpansionInstall::title() const { return inside->title; }
unsigned ExpansionInstall::done() const { return inside->done; }
unsigned ExpansionInstall::total() const { return inside->zip ? unsigned(inside->zip->getNumEntries()) : 0; }

namespace {
// A title as a folder's name: no slashes or colons, at most 60 characters, trimmed.
std::string folder_name(std::string title) {
    for (auto& c : title)
        if (c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 32) c = '-';
    if (title.size() > 60) title.resize(60);
    while (!title.empty() && (title.back() == ' ' || title.back() == '.')) title.pop_back();
    while (!title.empty() && (title.front() == ' ' || title.front() == '.')) title.erase(title.begin());
    return title;
}

uint32_t le16(const unsigned char* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
uint32_t le32(const unsigned char* p) { return le16(p) | le16(p + 2) << 16; }

// Each entry's CRC-32 in the central directory's order, which is JUCE's index order. Empty for a zip64
// or a directory it cannot read: every file then goes out again.
std::vector<uint32_t> central_crcs(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    in.seekg(0, std::ios::end);
    const int64_t length = in.tellg();
    const int64_t tail_size = std::min<int64_t>(length, 22 + 65535); // the end record and its comment
    std::vector<unsigned char> tail(static_cast<size_t>(tail_size));
    in.seekg(length - tail_size);
    if (!in.read(reinterpret_cast<char*>(tail.data()), tail_size)) return {};
    int64_t end = -1;
    for (int64_t at = tail_size - 22; at >= 0; --at)
        if (le32(&tail[size_t(at)]) == 0x06054b50) { end = at; break; }
    if (end < 0) return {};
    const uint32_t count = le16(&tail[size_t(end) + 10]), size = le32(&tail[size_t(end) + 12]), offset = le32(&tail[size_t(end) + 16]);
    if (count == 0xffff || offset == 0xffffffff || int64_t(offset) + size > length) return {};
    std::vector<unsigned char> dir(size);
    in.seekg(offset);
    if (!in.read(reinterpret_cast<char*>(dir.data()), size)) return {};
    std::vector<uint32_t> out;
    size_t pos = 0;
    for (uint32_t n = 0; n < count; ++n) {
        if (pos + 46 > dir.size() || le32(&dir[pos]) != 0x02014b50) return {};
        out.push_back(le32(&dir[pos + 16]));
        pos += 46 + le16(&dir[pos + 28]) + le16(&dir[pos + 30]) + le16(&dir[pos + 32]);
    }
    return out;
}

// A file's CRC-32 (the zip one: reflected 0xedb88320); nullopt when it cannot be read.
std::optional<uint32_t> file_crc(const fs::path& path) {
    static const auto table = [] {
        std::array<uint32_t, 256> t {};
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    uint32_t crc = 0xffffffffu;
    std::vector<char> buffer(64 * 1024);
    while (in) {
        in.read(buffer.data(), std::streamsize(buffer.size()));
        for (std::streamsize n = 0; n < in.gcount(); ++n) crc = table[(crc ^ uint8_t(buffer[size_t(n)])) & 0xff] ^ (crc >> 8);
    }
    if (in.bad()) return std::nullopt;
    return crc ^ 0xffffffffu;
}
} // namespace

std::string ExpansionInstall::open(const std::string& xpn, const std::string& into) {
    auto& in = *inside;
    in = Inside {};
    in.zip = std::make_unique<juce::ZipFile>(juce::File(xpn));
    if (!in.zip->getNumEntries()) return "Not an expansion";
    in.crcs = central_crcs(xpn);
    if (in.crcs.size() != size_t(in.zip->getNumEntries())) in.crcs.clear();
    // Its title, from the Expansion.xml at its top.
    if (const auto* entry = in.zip->getEntry("Expansion.xml", true)) {
        std::unique_ptr<juce::InputStream> stream(in.zip->createStreamForEntry(*entry));
        if (stream && entry->uncompressedSize < (1 << 20))
            if (auto xml = juce::XmlDocument::parse(stream->readEntireStreamAsString()))
                in.title = folder_name(xml->getChildElementAllSubText("title", {}).trim().toStdString());
    }
    if (in.title.empty()) in.title = folder_name(fs::path(xpn).stem().string());
    if (in.title.empty()) in.title = "Expansion";
    in.folder = (fs::path(into) / in.title).string();
    std::error_code error;
    fs::create_directories(in.folder, error);
    if (error) return "Card full";
    return {};
}

bool ExpansionInstall::step(std::string& error) {
    auto& in = *inside;
    if (!in.zip) return false;
    while (in.next < in.zip->getNumEntries()) {
        const int index = in.next++;
        const auto* entry = in.zip->getEntry(index);
        if (!entry) continue;
        const auto relative = expansion_entry_path(entry->filename.toStdString());
        if (relative.empty()) continue; // a name that would leave the folder: left out
        const fs::path target = fs::path(in.folder) / relative;
        std::error_code fs_error;
        if (entry->filename.endsWithChar('/') || entry->filename.endsWithChar('\\')) { fs::create_directories(target, fs_error); continue; }
        ++in.done;
        // There already: the same size and the same CRC-32, so an updated pack's same-size file goes out again (issue 146).
        if (!in.crcs.empty() && fs::exists(target, fs_error) && fs::file_size(target, fs_error) == uint64_t(entry->uncompressedSize)
            && file_crc(target) == in.crcs[size_t(index)])
            return true;
        fs::create_directories(target.parent_path(), fs_error);
        std::unique_ptr<juce::InputStream> stream(in.zip->createStreamForEntry(index));
        if (!stream) { error = "Unreadable"; return false; }
        const auto part = target.string() + ".part";
        {
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            std::vector<char> buffer(64 * 1024);
            while (!stream->isExhausted()) {
                const int got = stream->read(buffer.data(), int(buffer.size()));
                if (got <= 0) break;
                out.write(buffer.data(), got);
            }
            if (!out) { fs::remove(part, fs_error); error = "Card full"; return false; }
        }
        fs::rename(part, target, fs_error);
        if (fs_error) { error = "Card full"; return false; }
        return true;
    }
    return false;
}

} // namespace melodee
