#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/scan/scan.h"

namespace bfr::scan {

enum class AuditSeverity { Info, Notice, Warning };

const char* ToString(AuditSeverity severity);

// One observation about on-disk consistency. Observations are facts read from
// the image; none of them is a verdict about tampering or about which state is right.
struct AuditFinding {
    AuditSeverity severity = AuditSeverity::Info;
    std::string code;    // stable identifier, e.g. superblock_stale
    std::string text;    // human-readable detail
};

// Reads only the already-computed scan result; touches no image bytes.
std::vector<AuditFinding> audit_scan(const ScanResult& scan);

}  // namespace bfr::scan
