// Manifest round trip, index chain integrity, path safety and restore regex.
#include <bfr/extraction.hpp>
#include <bfr/index.hpp>
#include <bfr/manifest.hpp>

#include <regex>

#ifdef _WIN32
#include <process.h>
static inline int bfr_getpid() { return _getpid(); }
#else
#include <unistd.h>
static inline int bfr_getpid() { return ::getpid(); }
#endif

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
static int failures = 0;
static void check(bool ok, const char* what) {
  if (!ok) { std::printf("FAIL: %s\n", what); ++failures; }
}

static bool regex_matches(const std::string& pattern, const std::string& text) {
  try {
    std::regex re(pattern, std::regex::extended);
    return std::regex_search(text, re);
  } catch (const std::regex_error&) {
    return false;
  }
}

int main() {
  const fs::path dir = fs::temp_directory_path() / ("bfr_records_" + std::to_string(bfr_getpid()));
  fs::create_directories(dir);

  // Manifest round trip with awkward names.
  bfr::Manifest m;
  m.run_id = "r1";
  m.source.path = "/x/img with space";
  m.source.size = 123;
  const std::string names[] = {" lead", "trail ", "tab\there", "new\nline", "back\\slash", "plain/dir/file"};
  for (const auto& n : names) {
    check(m.record_status(n, bfr::Status::kPartial, 1), "record_status creates");
    m.find(n)->size = 7;
  }
  const std::string mp = (dir / "manifest.txt").string();
  std::string err;
  check(bfr::save_manifest(m, mp, &err), "save manifest");
  bfr::Manifest back;
  check(bfr::load_manifest(mp, &back, &err), "load manifest");
  check(back.entries.size() == 6, "all entries survive");
  for (const auto& n : names) check(back.find(n) != nullptr && back.find(n)->size == 7, "awkward name survives");
  check(back.source.path == m.source.path, "source path with space survives");

  // Status ladder: demotion refused, terminal states stay.
  check(m.record_status("plain/dir/file", bfr::Status::kWritten, 2), "promotion allowed");
  check(!m.record_status("plain/dir/file", bfr::Status::kPartial, 3), "demotion refused");
  check(!m.record_status("plain/dir/file", bfr::Status::kWritten, 0), "empty evidence id refused");

  // Index chain.
  const std::string idir = (dir / "index").string();
  bfr::Index index(idir);
  check(index.load(&err), "empty index loads");
  for (int i = 0; i < 3; ++i) {
    bfr::IndexRecord r;
    r.created_utc = "2026-01-01T00:00:0" + std::to_string(i) + "Z";
    r.source_sha256 = "ab";
    r.note = "step " + std::to_string(i);
    r.statuses["f"] = bfr::Status::kPartial;
    check(index.append(r, &err), "append");
  }
  bfr::Index reload(idir);
  check(reload.load(&err) && reload.size() == 3, "chain of 3 loads");
  check(reload.records()[1].parent_revision == reload.records()[0].revision, "chain order is parent order");
  std::string victim;
  for (auto& e : fs::directory_iterator(idir)) if (e.path().extension() == ".rec") { victim = e.path().string(); break; }
  { std::ifstream in(victim); std::string c((std::istreambuf_iterator<char>(in)), {}); in.close();
    const auto p = c.find("step"); if (p != std::string::npos) c[p] = 'S';
    std::ofstream out(victim, std::ios::trunc); out << c; }
  bfr::Index tampered(idir);
  check(!tampered.load(&err), "edited record is detected");

  // Path safety and regex.
  check(bfr::is_safe_relative_path("a/b.txt"), "plain path safe");
  for (const char* bad : {"", "/abs", "../x", "a/../b", "a//b", "a/./b", "a/"}) check(!bfr::is_safe_relative_path(bad), bad);
  check(!bfr::is_safe_relative_path(std::string("a\0b", 3)), "NUL rejected");
  const std::string re = bfr::restore_path_regex("docs/a.b (1)[x].txt");
  check(regex_matches(re, "/docs/a.b (1)[x].txt"), "regex matches entry");
  check(regex_matches(re, "/docs"), "regex matches parent dir");
  check(regex_matches(re, "/"), "regex matches root");
  check(!regex_matches(re, "/docs/aXb (1)[x].txt"), "dots are escaped");
  check(!regex_matches(re, "/docs/a.b (1)[x].txt2"), "regex is anchored");
  check(!regex_matches(re, "/other"), "unrelated path rejected");

  fs::remove_all(dir);
  if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
  std::puts("test_records ok");
}