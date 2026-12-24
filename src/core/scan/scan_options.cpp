#include "core/scan/scan_options.h"

#include <cctype>

namespace bfr::scan {

const char* to_string(Profile profile) {
    switch (profile) {
        case Profile::Single: return "single";
        case Profile::Dup: return "dup";
    }
    return "unknown";
}

bool is_supported_profile_name(const std::string& name) {
    std::string lower;
    for (char c : name) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lower == "single" || lower == "dup";
}

std::optional<OptionError> validate_scan_options(const ScanOptions& options) {
    if (options.device_count == 0) {
        return OptionError{"E_DEVICE_COUNT", "at least one device is required"};
    }
    if (options.device_count > 1) {
        return OptionError{"E_MULTI_DEVICE",
                           "this build reads single-device images; " +
                               std::to_string(options.device_count) + " devices were requested"};
    }
    if (options.fs_root_id == 0) {
        return OptionError{"E_FS_ROOT", "fs_root_id must be a tree objectid"};
    }
    if (options.max_block_records == 0 || options.max_files == 0) {
        return OptionError{"E_LIMITS", "scan limits must be positive"};
    }
    return std::nullopt;
}

}  // namespace bfr::scan
