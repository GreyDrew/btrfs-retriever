#include "core/recover/confidence.h"

#include <algorithm>
#include <cctype>

namespace bfr::recover {

DataState data_state(const Evidence& e, std::uint64_t bytes_read) {
    (void)bytes_read;
    if (e.extents_total > 0 && e.extents_unreadable == e.extents_total) return DataState::Absent;
    if (e.extents_total == 0) {
        // No extents. An empty file has nothing to confirm. A file that should have
        // content but shows none is "absent", unless the tree it came from was
        // complete, in which case a file with no extents is a legitimate sparse one.
        const bool expects_content = e.gap_bytes > 0 || e.size_inferred;
        const bool trusted_tree = e.source == MetaSource::OldRoot && e.metadata_complete;
        return expects_content && !trusted_tree ? DataState::Absent : DataState::Verified;
    }
    if (e.extents_unreadable > 0 || e.sectors_mismatched > 0 || e.data_reused) {
        return DataState::Partial;
    }
    if (e.sectors_no_csum > 0) return DataState::Unverified;
    return DataState::Verified;
}

Tier assign_tier(const Evidence& e, DataState state) {
    if (state == DataState::Absent) return Tier::T5;
    if (e.sectors_total > 0 && e.sectors_mismatched == e.sectors_total) return Tier::T5;

    const bool gaps_suspect = e.source == MetaSource::StaleLeaves && e.gap_bytes > 0;
    if (state == DataState::Partial || gaps_suspect) return Tier::T4;

    Tier tier;
    if (e.source == MetaSource::OldRoot) {
        tier = state == DataState::Verified ? Tier::T1 : Tier::T2;
    } else {
        tier = state == DataState::Verified ? Tier::T2 : Tier::T3;
    }
    const bool weak_metadata = !e.inode_present || e.size_inferred || !e.name_complete ||
                               !e.metadata_complete || e.earlier_version;
    if (weak_metadata && tier < Tier::T3) tier = Tier::T3;
    return tier;
}

const char* tier_name(Tier tier) {
    switch (tier) {
        case Tier::T1: return "T1";
        case Tier::T2: return "T2";
        case Tier::T3: return "T3";
        case Tier::T4: return "T4";
        case Tier::T5: return "T5";
    }
    return "T5";
}

const char* source_name(MetaSource source) {
    return source == MetaSource::OldRoot ? "old_root" : "stale_leaves";
}

const char* data_state_name(DataState state) {
    switch (state) {
        case DataState::Verified: return "verified";
        case DataState::Unverified: return "unverified";
        case DataState::Partial: return "partial";
        case DataState::Absent: return "absent";
    }
    return "absent";
}

bool parse_tier(const std::string& text, Tier* out) {
    std::string t = text;
    if (!t.empty() && (t[0] == 'T' || t[0] == 't')) t.erase(0, 1);
    if (t.size() != 1 || t[0] < '1' || t[0] > '5') return false;
    *out = static_cast<Tier>(t[0] - '0');
    return true;
}

}  // namespace bfr::recover
