#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bfr::scan {

// Profiles a caller may declare it expects. Everything else is out of scope for
// this build (ADR-0007): the engine reads single-device images, and a profile
// other than single or DUP cannot exist on one device without its siblings.
enum class Profile { Single, Dup };

const char* to_string(Profile profile);
// Case-insensitive: "single" and "dup" only.
bool is_supported_profile_name(const std::string& name);

struct ScanOptions {
    // Scope. Validated by validate_scan_options(); more than one device is refused.
    std::uint32_t device_count = 1;
    Profile profile = Profile::Single;  // declared expectation; recorded, not enforced

    // Which subvolume tree the file list is built from (5 = the default one).
    std::uint64_t fs_root_id = 5;
    bool enumerate_files = true;
    bool build_block_inventory = true;

    // Bounds for untrusted images.
    std::uint64_t max_block_records = 20000000;
    std::uint64_t max_files = 5000000;

    // Empty = the standard three superblock offsets.
    std::vector<std::uint64_t> superblock_offsets;
};

struct OptionError {
    std::string code;     // E_DEVICE_COUNT, E_MULTI_DEVICE, E_FS_ROOT, E_LIMITS
    std::string message;
};

// nullopt when the options are acceptable.
std::optional<OptionError> validate_scan_options(const ScanOptions& options);

}  // namespace bfr::scan
