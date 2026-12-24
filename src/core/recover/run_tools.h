#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace bfr::recover {

// ---- seal: SHA-256 digests of every file in a run -------------------------
// A digest-only seal is tamper-evident, not a signature: whoever can rewrite the run can
// rewrite the seal. With an Ed25519 key the seal is also signed (seal.sig); a signature is
// only as trustworthy as the public key the checker already holds.

struct SealResult {
    bool ok = false;
    std::size_t files = 0;
    std::string digest;   // digest over the file list
    std::string error;
};

enum class SealCheck { Intact, Broken, NoSeal, Error };

// Signature state next to the digest check.
enum class SealSignature {
    Unsigned,   // no seal.sig
    Valid,      // verified with the given public key
    Invalid,    // seal.sig does not verify (wrong key or altered seal)
    NoKey,      // seal.sig present, no public key given: not verified
};

struct SealCheckResult {
    SealCheck state = SealCheck::Error;
    SealSignature signature = SealSignature::Unsigned;
    std::string key_id;    // SHA-256 of the signer's raw public key (from seal.sig), hex
    std::size_t files = 0;
    std::string error;
};

// Writes an Ed25519 key pair as PEM files (private key mode 0600 where supported).
bool generate_signing_key(const std::string& private_pem, const std::string& public_pem, std::string* error);

// `private_pem` empty = digest only. Otherwise seal.sig carries an Ed25519 signature of
// seal.txt and the signer's key id.
SealResult seal_run(const std::string& run_directory, const std::string& private_pem = {},
                    std::string* key_id = nullptr);
// `public_pem` empty: the signature, if any, is reported as NoKey.
SealCheckResult verify_seal(const std::string& run_directory, const std::string& public_pem = {});

// ---- compare two runs' recovery records -----------------------------------

enum class DiffKind { Added, Removed, Changed };

struct RunDiffRow {
    DiffKind kind = DiffKind::Added;
    std::string path;
    std::string tier_a, tier_b;      // tier in run A / run B (empty when absent)
    unsigned long long size_a = 0, size_b = 0;
};

// Rows are keyed by path and generation. False, with a reason, when a record cannot be read.
bool compare_runs(const std::string& run_a, const std::string& run_b,
                  std::vector<RunDiffRow>* rows, std::string* error);

}  // namespace bfr::recover
