#include "core/recover/run_tools.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <system_error>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <sys/stat.h>

#include <bfr/digest.hpp>

#include "core/recover/recovery_record.h"

namespace bfr::recover {

namespace fs = std::filesystem;

namespace {

bool file_sha256(const fs::path& p, std::string* hex, std::uint64_t* size) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    bfr::Sha256 h;
    std::vector<char> buf(1 << 16);
    *size = 0;
    while (in) {
        in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto n = static_cast<std::size_t>(in.gcount());
        if (n == 0) break;
        h.update(buf.data(), n);
        *size += n;
    }
    *hex = h.finish_hex();
    return true;
}

// One "sha256<TAB>size<TAB>path" line per file, sorted. seal.txt and the command log are left out.
bool seal_lines(const std::string& run, std::vector<std::string>* lines) {
    std::vector<std::string> rel;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(run, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string r = fs::relative(it->path(), run, ec).generic_string();
        if (r == "seal.txt" || r == "seal.sig" || r == "logs/commands.log") continue;
        rel.push_back(r);
    }
    if (ec) return false;
    std::sort(rel.begin(), rel.end());
    for (const auto& r : rel) {
        std::string hex;
        std::uint64_t size = 0;
        if (!file_sha256(fs::path(run) / r, &hex, &size)) return false;
        lines->push_back(hex + "\t" + std::to_string(size) + "\t" + r);
    }
    return true;
}

std::string join(const std::vector<std::string>& lines) {
    std::string body;
    for (const auto& l : lines) body += l + "\n";
    return body;
}

struct PkeyDeleter { void operator()(EVP_PKEY* k) const { EVP_PKEY_free(k); } };
using Pkey = std::unique_ptr<EVP_PKEY, PkeyDeleter>;
struct BioDeleter { void operator()(BIO* b) const { BIO_free_all(b); } };
using Bio = std::unique_ptr<BIO, BioDeleter>;

std::string hex_of(const unsigned char* d, std::size_t n) {
    static const char* k = "0123456789abcdef";
    std::string s;
    for (std::size_t i = 0; i < n; ++i) { s += k[d[i] >> 4]; s += k[d[i] & 15]; }
    return s;
}

bool from_hex(const std::string& s, std::vector<unsigned char>* out) {
    if (s.size() % 2 != 0) return false;
    out->clear();
    for (std::size_t i = 0; i < s.size(); i += 2) {
        int v = 0;
        for (int j = 0; j < 2; ++j) {
            const char ch = s[i + j];
            int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
            if (d < 0) return false;
            v = v * 16 + d;
        }
        out->push_back(static_cast<unsigned char>(v));
    }
    return true;
}

Pkey load_pem(const std::string& path, bool is_private) {
    Bio bio(BIO_new_file(path.c_str(), "rb"));
    if (!bio) return nullptr;
    return Pkey(is_private ? PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, nullptr)
                           : PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr));
}

// SHA-256 of the raw 32-byte Ed25519 public key; empty when `key` is not Ed25519.
std::string key_id_of(EVP_PKEY* key) {
    if (EVP_PKEY_base_id(key) != EVP_PKEY_ED25519) return {};
    unsigned char raw[32];
    std::size_t n = sizeof raw;
    if (EVP_PKEY_get_raw_public_key(key, raw, &n) != 1) return {};
    return bfr::sha256_hex(std::string(reinterpret_cast<const char*>(raw), n));
}

bool write_pem(const std::string& path, bool is_private, EVP_PKEY* key) {
    Bio bio(BIO_new_file(path.c_str(), "wb"));
    if (!bio) return false;
#ifndef _WIN32
    if (is_private) ::chmod(path.c_str(), 0600);
#endif
    const int ok = is_private ? PEM_write_bio_PrivateKey(bio.get(), key, nullptr, nullptr, 0, nullptr, nullptr)
                              : PEM_write_bio_PUBKEY(bio.get(), key);
    return ok == 1;
}

bool read_all(const std::string& path, std::string* text) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    text->assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return true;
}

}  // namespace

bool generate_signing_key(const std::string& private_pem, const std::string& public_pem, std::string* error) {
    std::unique_ptr<EVP_PKEY_CTX, void (*)(EVP_PKEY_CTX*)> ctx(EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr),
                                                                EVP_PKEY_CTX_free);
    EVP_PKEY* raw = nullptr;
    if (!ctx || EVP_PKEY_keygen_init(ctx.get()) != 1 || EVP_PKEY_keygen(ctx.get(), &raw) != 1) {
        if (error) *error = "this OpenSSL cannot generate Ed25519 keys";
        return false;
    }
    Pkey key(raw);
    std::error_code ec;
    if (fs::exists(private_pem, ec) || fs::exists(public_pem, ec)) {
        if (error) *error = "a key file already exists; it is never overwritten";
        return false;
    }
    if (!write_pem(private_pem, true, key.get()) || !write_pem(public_pem, false, key.get())) {
        if (error) *error = "could not write the key files";
        return false;
    }
    return true;
}

SealResult seal_run(const std::string& run, const std::string& private_pem, std::string* key_id) {
    SealResult out;
    std::error_code ec;
    if (!fs::is_directory(run, ec)) {
        out.error = run + " is not a run directory";
        return out;
    }
    std::vector<std::string> lines;
    if (!seal_lines(run, &lines)) {
        out.error = "could not read every file of the run";
        return out;
    }
    const std::string body = join(lines);
    out.digest = bfr::sha256_hex(body);
    std::ofstream file(run + "/seal.txt", std::ios::trunc | std::ios::binary);
    file << body << "seal\t" << out.digest << "\n";
    if (!file) {
        out.error = "could not write seal.txt";
        return out;
    }
    file.close();
    out.files = lines.size();
    std::error_code rm_ec;
    fs::remove(run + "/seal.sig", rm_ec);   // a stale signature must not outlive a new seal
    if (!private_pem.empty()) {
        const Pkey key = load_pem(private_pem, true);
        if (!key || EVP_PKEY_base_id(key.get()) != EVP_PKEY_ED25519) {
            out.error = "cannot read an Ed25519 private key from " + private_pem;
            return out;
        }
        std::string sealed;
        if (!read_all(run + "/seal.txt", &sealed)) {
            out.error = "could not re-read seal.txt";
            return out;
        }
        std::unique_ptr<EVP_MD_CTX, void (*)(EVP_MD_CTX*)> md(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        unsigned char sig[64];
        std::size_t sig_len = sizeof sig;
        if (!md || EVP_DigestSignInit(md.get(), nullptr, nullptr, nullptr, key.get()) != 1 ||
            EVP_DigestSign(md.get(), sig, &sig_len, reinterpret_cast<const unsigned char*>(sealed.data()),
                           sealed.size()) != 1) {
            out.error = "signing failed";
            return out;
        }
        const std::string id = key_id_of(key.get());
        std::ofstream sf(run + "/seal.sig", std::ios::trunc | std::ios::binary);
        sf << "ed25519\t" << id << "\t" << hex_of(sig, sig_len) << "\n";
        if (!sf) {
            out.error = "could not write seal.sig";
            return out;
        }
        if (key_id) *key_id = id;
    }
    out.ok = true;
    return out;
}

SealCheckResult verify_seal(const std::string& run, const std::string& public_pem) {
    SealCheckResult out;
    std::error_code ec;
    if (!fs::is_directory(run, ec)) {
        out.error = run + " is not a run directory";
        return out;
    }
    std::ifstream in(run + "/seal.txt", std::ios::binary);
    if (!in) {
        out.state = SealCheck::NoSeal;
        return out;
    }
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<std::string> lines;
    if (!seal_lines(run, &lines)) {
        out.error = "could not read every file of the run";
        return out;
    }
    const std::string body = join(lines);
    const std::string expect = "seal\t" + bfr::sha256_hex(body) + "\n";
    const bool intact = text.size() == body.size() + expect.size() && text.compare(0, body.size(), body) == 0 &&
                        text.compare(body.size(), expect.size(), expect) == 0;
    out.state = intact ? SealCheck::Intact : SealCheck::Broken;
    out.files = lines.size();

    std::string sigtext;
    if (read_all(run + "/seal.sig", &sigtext)) {
        while (!sigtext.empty() && (sigtext.back() == '\n' || sigtext.back() == '\r')) sigtext.pop_back();
        const std::size_t t1 = sigtext.find('\t');
        const std::size_t t2 = t1 == std::string::npos ? t1 : sigtext.find('\t', t1 + 1);
        std::vector<unsigned char> sig;
        const bool shaped = t2 != std::string::npos && sigtext.compare(0, t1, "ed25519") == 0 &&
                            from_hex(sigtext.substr(t2 + 1), &sig) && sig.size() == 64;
        if (shaped) out.key_id = sigtext.substr(t1 + 1, t2 - t1 - 1);
        if (public_pem.empty()) {
            out.signature = SealSignature::NoKey;
        } else {
            const Pkey key = load_pem(public_pem, false);
            if (!key || EVP_PKEY_base_id(key.get()) != EVP_PKEY_ED25519) {
                out.state = SealCheck::Error;
                out.error = "cannot read an Ed25519 public key from " + public_pem;
                return out;
            }
            std::unique_ptr<EVP_MD_CTX, void (*)(EVP_MD_CTX*)> md(EVP_MD_CTX_new(), EVP_MD_CTX_free);
            const bool good = shaped && md && EVP_DigestVerifyInit(md.get(), nullptr, nullptr, nullptr, key.get()) == 1 &&
                              EVP_DigestVerify(md.get(), sig.data(), sig.size(),
                                               reinterpret_cast<const unsigned char*>(text.data()), text.size()) == 1;
            out.signature = good ? SealSignature::Valid : SealSignature::Invalid;
        }
    }
    return out;
}

bool compare_runs(const std::string& run_a, const std::string& run_b, std::vector<RunDiffRow>* rows,
                  std::string* error) {
    RecoveryRecord a, b;
    std::string e;
    if (!load_record(run_a + "/recovery.txt", &a, &e)) {
        if (error) *error = run_a + ": " + e;
        return false;
    }
    if (!load_record(run_b + "/recovery.txt", &b, &e)) {
        if (error) *error = run_b + ": " + e;
        return false;
    }
    const auto key = [](const RecordRow& r) { return r.path + '\t' + std::to_string(r.generation); };
    std::map<std::string, const RecordRow*> ma, mb;
    for (const auto& r : a.rows) ma[key(r)] = &r;
    for (const auto& r : b.rows) mb[key(r)] = &r;
    rows->clear();
    for (const auto& [k, r] : ma) {
        const auto it = mb.find(k);
        if (it == mb.end()) {
            rows->push_back({DiffKind::Removed, r->path, r->tier, "", r->size, 0});
        } else if (it->second->size != r->size || it->second->tier != r->tier ||
                   it->second->data_state != r->data_state) {
            rows->push_back({DiffKind::Changed, r->path, r->tier, it->second->tier, r->size, it->second->size});
        }
    }
    for (const auto& [k, r] : mb) {
        if (ma.find(k) == ma.end()) rows->push_back({DiffKind::Added, r->path, "", r->tier, 0, r->size});
    }
    return true;
}

}  // namespace bfr::recover
