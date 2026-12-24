#pragma once

#include <cstdint>
#include <string>

namespace bfr {

// Status is a property of evidence, not of effort. Only kVerified claims
// completeness; kConflict and kUnrecoverable are terminal and record that
// two readings disagreed or that reading failed against the input.
enum class Status : std::uint8_t {
  kUnknown = 0,
  kPartial,
  kWritten,
  kVerified,
  kConflict,
  kUnrecoverable,
};

const char* to_string(Status status);

// Parses a status token case-insensitively. Returns false for anything else.
bool parse_status(const std::string& text, Status* out);

// -1 marks a terminal state.
int ladder_rank(Status status);

bool is_terminal(Status status);

// True when a later evidence revision may replace `from` with `to`.
// Terminal states have no successors; equal status is always allowed.
bool allows_promotion(Status from, Status to);

}  // namespace bfr
