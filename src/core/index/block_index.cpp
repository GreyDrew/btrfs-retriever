#include "core/index/block_index.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

#include "core/metadata/csum.h"
#include "core/util/endian.h"
#include "lib/escape.hpp"

namespace bfr::index {
namespace {

constexpr char kMagic[8] = {'B', 'F', 'R', 'B', 'L', 'K', '0', '2'};
constexpr std::uint32_t kVersion = 2;
constexpr std::size_t kHeaderSize = 8 + 4 + 8;
constexpr std::size_t kBodySize = 40;
constexpr std::size_t kRecordSize = kBodySize + 4;

void encode(const BlockRecord& r, std::uint8_t* out) {
    std::memset(out, 0, kRecordSize);
    util::put_le64(out + 0, r.file_offset);
    util::put_le64(out + 8, r.logical);
    util::put_le64(out + 16, r.generation);
    util::put_le64(out + 24, r.tree);
    out[32] = r.level;
    util::put_le32(out + kBodySize, metadata::csum::crc32c(out, kBodySize));
}

}  // namespace

bool BlockIndex::append(const BlockRecord& record, std::string* error) {
    if (record.level > 7) {
        if (error) *error = "block level above 7";
        return false;
    }
    if (!records_.empty() && record.file_offset <= records_.back().file_offset) {
        if (error) *error = "block records must have strictly increasing file offsets";
        return false;
    }
    by_logical_.emplace(record.logical, records_.size());  // first one wins
    records_.push_back(record);
    return true;
}

const BlockRecord* BlockIndex::find_logical(std::uint64_t logical) const {
    const auto it = by_logical_.find(logical);
    return it == by_logical_.end() ? nullptr : &records_[it->second];
}

bool BlockIndex::save(const std::string& path, std::string* error) const {
    const std::string temporary = path + ".tmp";
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot open " + temporary + " for writing";
        return false;
    }
    std::uint8_t header[kHeaderSize];
    std::memcpy(header, kMagic, 8);
    util::put_le32(header + 8, kVersion);
    util::put_le64(header + 12, records_.size());
    out.write(reinterpret_cast<const char*>(header), sizeof header);

    std::uint8_t record[kRecordSize];
    for (const BlockRecord& r : records_) {
        encode(r, record);
        out.write(reinterpret_cast<const char*>(record), sizeof record);
    }
    out.flush();
    if (!out) {
        if (error) *error = "failed writing " + temporary;
        std::remove(temporary.c_str());
        return false;
    }
    out.close();
    std::error_code publish_error;
    if (!bfr::detail::publish_replacing(temporary, path, &publish_error)) {
        if (error) *error = "cannot replace " + path + ": " + publish_error.message();
        std::remove(temporary.c_str());
        return false;
    }
    return true;
}

bool BlockIndex::load(const std::string& path, LoadState* state, std::string* error) {
    records_.clear();
    by_logical_.clear();
    *state = LoadState::Clean;

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.size() < kHeaderSize || std::memcmp(bytes.data(), kMagic, 8) != 0) {
        if (error) *error = path + " is not a block index";
        return false;
    }
    const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
    if (util::le32(data + 8) != kVersion) {
        if (error) *error = path + ": unsupported block index version";
        return false;
    }
    const std::uint64_t declared = util::le64(data + 12);

    std::size_t at = kHeaderSize;
    while (at + kRecordSize <= bytes.size()) {
        const std::uint8_t* r = data + at;
        const bool last = at + kRecordSize == bytes.size();
        if (util::le32(r + kBodySize) != metadata::csum::crc32c(r, kBodySize)) {
            *state = last ? LoadState::TornTail : LoadState::Corrupt;
            return true;
        }
        BlockRecord record;
        record.file_offset = util::le64(r);
        record.logical = util::le64(r + 8);
        record.generation = util::le64(r + 16);
        record.tree = util::le64(r + 24);
        record.level = r[32];
        std::string why;
        if (!append(record, &why)) {
            *state = LoadState::Corrupt;
            return true;
        }
        at += kRecordSize;
    }
    if (at != bytes.size()) *state = LoadState::TornTail;            // partial last record
    else if (records_.size() < declared) *state = LoadState::TornTail;  // cut at a boundary
    else if (records_.size() > declared) *state = LoadState::Corrupt;   // more than declared
    return true;
}

}  // namespace bfr::index
