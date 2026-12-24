#include "core/scan/scan_options.h"

#include <cstdio>

namespace {

int failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

using bfr::scan::Profile;
using bfr::scan::ScanOptions;
using bfr::scan::validate_scan_options;

}  // namespace

int main() {
    ScanOptions ok;
    ok.device_count = 1;
    ok.profile = Profile::Single;
    check(!validate_scan_options(ok).has_value(), "single / 1 device is valid");

    ScanOptions dup = ok;
    dup.profile = Profile::Dup;
    check(!validate_scan_options(dup).has_value(), "DUP / 1 device is valid");

    ScanOptions multi = ok;
    multi.device_count = 2;
    const auto multi_error = validate_scan_options(multi);
    check(multi_error.has_value(), "2 devices rejected");
    check(multi_error && multi_error->code == "E_MULTI_DEVICE", "2 devices report E_MULTI_DEVICE");

    ScanOptions none = ok;
    none.device_count = 0;
    const auto none_error = validate_scan_options(none);
    check(none_error && none_error->code == "E_DEVICE_COUNT", "0 devices rejected");

    check(bfr::scan::is_supported_profile_name("single"), "accepts single");
    check(bfr::scan::is_supported_profile_name("DUP"), "accepts DUP case-insensitively");
    check(!bfr::scan::is_supported_profile_name("raid1"), "rejects raid1");
    check(!bfr::scan::is_supported_profile_name("raid1c3"), "rejects raid1c3");
    check(!bfr::scan::is_supported_profile_name("raid5"), "rejects raid5");
    check(!bfr::scan::is_supported_profile_name(""), "rejects empty name");

    std::printf("%s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
