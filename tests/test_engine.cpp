// End-to-end tests of the scan engine against synthetic btrfs-format images.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <fstream>
#include <iterator>
#ifdef _WIN32
#include <process.h>
static inline int bfr_getpid() { return _getpid(); }
#else
#include <unistd.h>
static inline int bfr_getpid() { return ::getpid(); }
#endif

#include "core/catalog/catalog.h"
#include "core/image/image.h"
#include "core/index/block_index.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/csum.h"
#include "core/metadata/superblock.h"
#include "core/scan/scan.h"
#include "core/scan/audit.h"
#include "support/synthetic_image.h"

namespace {

namespace fs = std::filesystem;
using namespace bfr;
using bfr::testing::Bytes;
using bfr::testing::ImageOptions;
using bfr::testing::SyntheticImage;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    std::cerr << "FAIL: " << what << "\n";
    ++g_failures;
  }
}

struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() / ("bfr_engine_" + std::to_string(bfr_getpid()));
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

TempDir& temp() {
  static TempDir dir;
  return dir;
}

// Opens a synthetic image through the real file path.
bool open_image(const SyntheticImage& synthetic, const std::string& name, image::Image* out) {
  const std::string path = (temp().path / name).string();
  if (!synthetic.write_to(path)) return false;
  std::string error;
  return image::Image::open_readonly(path, *out, error) == image::OpenError::None;
}

scan::ScanResult scan_synthetic(const SyntheticImage& synthetic, const std::string& name) {
  image::Image image;
  if (!open_image(synthetic, name, &image)) {
    scan::ScanResult broken;
    broken.error = "could not open";
    return broken;
  }
  return scan::scan_image(image, scan::ScanOptions{});
}

const metadata::FsFile* find_file(const scan::ScanResult& r, const std::string& path) {
  for (const auto& file : r.files.files) {
    if (file.path == path) return &file;
  }
  return nullptr;
}

void test_crc32c() {
  const std::uint8_t text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  check(metadata::csum::crc32c(text, sizeof text) == 0xE3069283u, "crc32c check value");
  const std::uint32_t part = metadata::csum::crc32c(text, 4);
  check(metadata::csum::update(part, text + 4, 5) == 0xE3069283u, "crc32c is incremental");

  Bytes block(4096, 7);
  bfr::testing::seal_block(block);
  check(metadata::csum::block_checksum_ok(block.data(), block.size()), "sealed block verifies");
  block[100] ^= 1;
  check(!metadata::csum::block_checksum_ok(block.data(), block.size()), "flipped bit is caught");
}

void test_image_basics() {
  image::Image image;
  std::string error;
  check(image::Image::open_readonly((temp().path / "missing.img").string(), image, error) ==
            image::OpenError::NotFound,
        "missing file is NotFound");
  check(!image.valid(), "failed open leaves the image invalid");
  check(image::Image::open_readonly(temp().path.string(), image, error) == image::OpenError::NotAnImage,
        "a directory is not an image");

  SyntheticImage synthetic;
  check(open_image(synthetic, "basic.img", &image), "synthetic image opens");
  check(image.size_bytes() == SyntheticImage::kSize, "size is reported");
  std::uint8_t byte = 0;
  check(!image.read_at(SyntheticImage::kSize, &byte, 1, error), "read past the end fails");
  check(image.read_at(SyntheticImage::kSize - 1, &byte, 1, error), "last byte is readable");
  check(!image.read_at(SyntheticImage::kSize - 1, &byte, 2, error), "range crossing the end fails");

  const char* mounts =
      "36 35 98:0 /mnt1 /mnt2 rw,noatime master:1 - ext3 /dev/root rw\n"
      "37 35 8:17 / /data rw - btrfs /dev/sdb1 rw\n";
  check(image::mountinfo_lists_device(mounts, 8, 17), "mounted device is found in mountinfo");
  check(!image::mountinfo_lists_device(mounts, 8, 18), "other device is not found");
}

void test_superblock_selection() {
  SyntheticImage synthetic;
  const std::uint64_t at = ondisk::kSuperblockOffsets[0];
  Bytes copy(synthetic.bytes().begin() + at, synthetic.bytes().begin() + at + 4096);

  const metadata::CopyCheck good = metadata::parse_superblock(copy.data(), copy.size(), at);
  check(good.valid, "synthetic superblock parses");
  check(good.superblock.nodesize == 16384 && good.superblock.sectorsize == 4096, "geometry decoded");
  check(good.superblock.generation == 10 && good.superblock.num_devices == 1, "generation decoded");
  check(good.superblock.label == "synthetic", "label decoded");
  check(good.superblock.device_id == 1, "device id decoded");

  Bytes bad_magic = copy;
  bad_magic[ondisk::sb::magic] ^= 1;
  check(metadata::parse_superblock(bad_magic.data(), bad_magic.size(), at).reason ==
            metadata::RejectReason::bad_magic, "bad magic is reported as such");

  Bytes bad_csum = copy;
  bad_csum[ondisk::sb::generation] ^= 1;
  check(metadata::parse_superblock(bad_csum.data(), bad_csum.size(), at).reason ==
            metadata::RejectReason::bad_csum, "bad checksum is reported as such");

  check(metadata::parse_superblock(copy.data(), copy.size(), at + 4096).reason ==
            metadata::RejectReason::bytenr_mismatch, "a copy at the wrong offset is rejected");
  check(metadata::parse_superblock(copy.data(), 100, at).reason == metadata::RejectReason::short_read,
        "a short buffer is rejected");

  // Highest generation wins; a tie goes to the lowest offset.
  Bytes newer = copy;
  util::put_le64(newer.data() + ondisk::sb::generation, 99);
  bfr::testing::seal_block(newer);
  std::vector<metadata::CopyCheck> copies = {
      metadata::parse_superblock(copy.data(), copy.size(), at),
      metadata::parse_superblock(newer.data(), newer.size(), at)};
  copies[1].offset = ondisk::kSuperblockOffsets[1];
  const metadata::Selection selection = metadata::select_copies(copies);
  check(selection.has_selection && selection.selected.generation == 99, "newest generation is selected");
  check(selection.stale_offsets.size() == 1, "the older copy is reported as stale");

  Bytes other_fs = newer;
  other_fs[ondisk::sb::fsid] ^= 0xFF;
  bfr::testing::seal_block(other_fs);
  copies.push_back(metadata::parse_superblock(other_fs.data(), other_fs.size(), at));
  copies.back().offset = ondisk::kSuperblockOffsets[2];
  const metadata::Selection mixed = metadata::select_copies(copies);
  check(!mixed.fsid_consistent && mixed.conflicting_offsets.size() == 1, "a different fsid is a conflict");

  check(metadata::unsupported_incompat_flags(0x1 | 0x8 | 0x100).empty(), "ordinary flags are supported");
  const auto flags = metadata::unsupported_incompat_flags((1ULL << 7) | (1ULL << 40));
  check(flags.size() == 2 && flags[0] == "RAID56", "RAID56 is named");
  check(flags.size() == 2 && flags[1].rfind("unknown(", 0) == 0, "an unknown bit is reported, not ignored");
}

void test_chunk_map() {
  metadata::ChunkMap map;
  metadata::Chunk a;
  a.logical = 1 << 20;
  a.length = 1 << 20;
  a.stripe_length = 65536;
  a.stripes = {{1, 4096 * 10, {}}};
  std::string reason;
  check(map.add(a, reason), "first chunk is added");
  metadata::Chunk overlap = a;
  overlap.logical = (1 << 20) + 4096;
  check(!map.add(overlap, reason), "an overlapping chunk is refused");

  check(map.map_range(1 << 20, 4096).status == metadata::MapStatus::Mapped, "range inside a chunk maps");
  const metadata::RangeMap split = map.map_range((2 << 20) - 4096, 8192);
  check(split.status == metadata::MapStatus::Partial && split.uncovered_bytes == 4096,
        "range running off the end is partial");
  check(map.map_range(0, 4096).status == metadata::MapStatus::Uncovered, "unmapped range is uncovered");
  map.add_unsupported(8 << 20, 1 << 20);
  check(map.map_range(8 << 20, 4096).status == metadata::MapStatus::UnsupportedProfile,
        "range inside an unsupported chunk says so");

  std::vector<std::uint64_t> copies;
  check(map.locate((1 << 20) + 8192, 4096, &copies) && copies.size() == 1 && copies[0] == 4096 * 10 + 8192,
        "locate returns the device offset");
  check(!map.locate((2 << 20) - 100, 4096, &copies), "locate refuses a range that leaves its chunk");

  const metadata::ChunkGeometry geometry{4096, 1};
  metadata::Chunk raid1;
  raid1.length = 1 << 20;
  raid1.stripe_length = 65536;
  raid1.stripes = {{1, 4096, {}}, {2, 4096, {}}};
  check(!metadata::validate_chunk(raid1, geometry).empty(), "a two-device chunk is refused");
}

void test_scan_complete() {
  SyntheticImage synthetic;
  const scan::ScanResult r = scan_synthetic(synthetic, "scan.img");
  check(r.outcome == scan::ScanOutcome::Ok, "scan finishes: " + r.error);
  check(r.complete, "a clean image scans complete");
  check(r.superblocks.selected.generation == 10, "selected superblock generation");
  check(r.chunks.map.size() == 2, "both chunks are mapped");
  check(r.roots.states.size() == 3, "three roots are classified");
  check(r.roots.summary.current == 3 && r.roots.summary.clean(), "every root is current");

  check(r.files_enumerated && r.files.files.size() == 3, "three files are listed");
  const auto* alpha = find_file(r, "alpha.txt");
  check(alpha != nullptr && alpha->size == 11 && alpha->has_inode, "alpha.txt has its size");
  const auto* note = find_file(r, "docs/note.txt");
  check(note != nullptr && note->size == 42, "a file in a subdirectory gets its full path");
  check(r.files.directories == 1, "directory count");

  // chunk leaf + root leaf + fs internal + two fs leaves
  check(r.blocks.size() == 5, "five tree blocks are inventoried, got " + std::to_string(r.blocks.size()));
  const auto* internal = r.blocks.find_logical(SyntheticImage::kFsInternalLogical);
  check(internal != nullptr && internal->level == 1 && internal->tree == 5, "internal node record");
  check(internal != nullptr && internal->file_offset ==
            SyntheticImage::meta_physical(SyntheticImage::kFsInternalLogical),
        "block records the device offset it was read from");

  // Block index round trip.
  index::BlockIndex copy;
  index::LoadState state;
  std::string error;
  const std::string path = (temp().path / "blocks.idx").string();
  check(r.blocks.save(path, &error), "block index saves");
  check(copy.load(path, &state, &error) && state == index::LoadState::Clean && copy.size() == 5,
        "block index loads clean");
}

void test_dup_fallback_and_damage() {
  {
    SyntheticImage synthetic;
    // Damage the first copy of a leaf; the DUP mirror must serve it.
    synthetic.flip_byte(SyntheticImage::meta_physical(SyntheticImage::kFsLeafALogical, 0) + 200);
    const scan::ScanResult r = scan_synthetic(synthetic, "dup.img");
    check(r.outcome == scan::ScanOutcome::Ok && r.complete && r.files.files.size() == 3,
          "a damaged first DUP copy is covered by the second");
  }
  {
    SyntheticImage synthetic;
    synthetic.flip_byte(SyntheticImage::meta_physical(SyntheticImage::kFsLeafALogical, 0) + 200);
    synthetic.flip_byte(SyntheticImage::meta_physical(SyntheticImage::kFsLeafALogical, 1) + 200);
    const scan::ScanResult r = scan_synthetic(synthetic, "lost.img");
    check(r.outcome == scan::ScanOutcome::Ok, "a lost leaf does not stop the scan");
    check(!r.complete, "a lost leaf makes the scan incomplete");
    check(find_file(r, "docs/note.txt") == nullptr && r.files.files.empty(),
          "files behind a lost leaf are not invented");
    check(!r.warnings.empty(), "the damage is reported");
  }
  {
    SyntheticImage synthetic;
    // Point the second child of the internal node at the first leaf again.
    Bytes node = synthetic.read_meta(SyntheticImage::kFsInternalLogical);
    util::put_le64(node.data() + ondisk::kHeaderSize + ondisk::kKeyPtrSize + 17,
                   SyntheticImage::kFsLeafALogical);
    bfr::testing::seal_block(node);
    synthetic.write_meta(SyntheticImage::kFsInternalLogical, node);
    const scan::ScanResult r = scan_synthetic(synthetic, "loop.img");
    check(r.outcome == scan::ScanOutcome::Ok && !r.complete, "a node reached twice is damage, not a hang");
  }
}

void test_refusals() {
  {
    ImageOptions options;
    options.metadata_chunk_type = ondisk::kBgMetadata | ondisk::kBgRaid1;
    SyntheticImage synthetic(options);
    const scan::ScanResult r = scan_synthetic(synthetic, "raid1.img");
    check(r.outcome == scan::ScanOutcome::Unsupported, "a RAID1 chunk is refused, not mapped");
    check(!r.unsupported.empty(), "the unsupported chunk is named");
  }
  {
    ImageOptions options;
    options.num_devices = 2;
    SyntheticImage synthetic(options);
    check(scan_synthetic(synthetic, "multi.img").outcome == scan::ScanOutcome::Unsupported,
          "a two-device filesystem is refused");
  }
  {
    ImageOptions options;
    options.incompat_flags = 0x1 | (1ULL << 7);
    SyntheticImage synthetic(options);
    check(scan_synthetic(synthetic, "raid56.img").outcome == scan::ScanOutcome::Unsupported,
          "the RAID56 incompat flag stops the scan");
  }
  {
    ImageOptions options;
    options.incompat_flags = 1ULL << 40;
    SyntheticImage synthetic(options);
    check(scan_synthetic(synthetic, "unknown.img").outcome == scan::ScanOutcome::Unsupported,
          "an unknown incompat flag stops the scan");
  }
  {
    ImageOptions options;
    options.csum_type = 1;
    SyntheticImage synthetic(options);
    check(scan_synthetic(synthetic, "xxhash.img").outcome == scan::ScanOutcome::NoSuperblock,
          "an unsupported checksum type leaves no usable superblock");
  }
  {
    SyntheticImage synthetic;
    synthetic.flip_byte(ondisk::kSuperblockOffsets[0] + ondisk::sb::generation);
    const scan::ScanResult r = scan_synthetic(synthetic, "nosb.img");
    check(r.outcome == scan::ScanOutcome::NoSuperblock && !r.error.empty(),
          "a corrupt only-superblock is NoSuperblock with a reason");
  }
  {
    scan::ScanOptions options;
    options.device_count = 2;
    SyntheticImage synthetic;
    image::Image image;
    check(open_image(synthetic, "opts.img", &image), "opens");
    check(scan::scan_image(image, options).outcome == scan::ScanOutcome::InvalidOptions,
          "invalid options are reported as such");
  }
}

void test_names_and_missing_inodes() {
  ImageOptions options;
  options.top_level_files = {{"ok.txt", 257, 3}, {"bad/name", 258, 3}, {"orphan.txt", 261, 9, false}, {"gone.txt", 262, 4, true, 0}};
  options.include_subdir = false;
  SyntheticImage synthetic(options);
  const scan::ScanResult r = scan_synthetic(synthetic, "names.img");
  check(r.outcome == scan::ScanOutcome::Ok, "scan with odd names finishes: " + r.error);
  check(r.files.skipped_names == 1 && find_file(r, "bad/name") == nullptr,
        "a name containing '/' is skipped, not turned into a path");
  const auto* orphan = find_file(r, "orphan.txt");
  check(orphan != nullptr && !orphan->has_inode, "an entry without an inode item is listed as having none");
  check(r.files.orphan_inodes == 1, "an inode with nlink 0 is counted as an orphan");
  bool audit_orphans = false;
  for (const auto& f : scan::audit_scan(r)) audit_orphans = audit_orphans || f.code == "orphan_inodes";
  check(audit_orphans, "audit reports the orphan inode count");
  check(metadata::is_safe_component("a b") && !metadata::is_safe_component("..") &&
            !metadata::is_safe_component("") && !metadata::is_safe_component("x/y"),
        "component safety rules");
}

void test_block_index_damage() {
  index::BlockIndex idx;
  std::string error;
  for (std::uint64_t i = 1; i <= 4; ++i) {
    check(idx.append({i * 4096, i * 16384, i, 5, 0}, &error), "append in order");
  }
  check(!idx.append({4096, 1, 1, 5, 0}, &error), "out-of-order append is refused");
  check(!idx.append({999999, 1, 1, 5, 9}, &error), "level above 7 is refused");

  const std::string path = (temp().path / "damage.idx").string();
  check(idx.save(path, &error), "saves");

  auto read_all = [&] {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  auto write_all = [&](const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  };
  const std::string original = read_all();
  index::BlockIndex loaded;
  index::LoadState state;

  write_all(original.substr(0, original.size() - 10));
  check(loaded.load(path, &state, &error) && state == index::LoadState::TornTail && loaded.size() == 3,
        "a truncated last record is a torn tail and keeps the prefix");

  std::string last_flipped = original;
  last_flipped[last_flipped.size() - 8] ^= 0x55;
  write_all(last_flipped);
  check(loaded.load(path, &state, &error) && state == index::LoadState::TornTail && loaded.size() == 3,
        "a bad last record is a torn tail");

  std::string middle_flipped = original;
  middle_flipped[20 + 44 + 3] ^= 0x55;  // inside record 2
  write_all(middle_flipped);
  check(loaded.load(path, &state, &error) && state == index::LoadState::Corrupt && loaded.size() == 1,
        "a bad record before the end is corruption, with the good prefix kept");

  write_all("not an index");
  check(!loaded.load(path, &state, &error), "a foreign file is refused");
}

void test_catalog() {
  catalog::Store store;
  std::string error;
  check(store.open((temp().path / "catalog.sqlite").string(), &error), "catalog opens: " + error);
  catalog::Repo repo(store);

  std::int64_t run = 0;
  check(repo.begin_run("/images/a.img", 1234, "2026-12-05T10:00:00Z", &run, &error), "run begins");
  catalog::RootRow root;
  root.run_id = run;
  root.root_id = 5;
  root.generation = 10;
  root.block_offset = 100;
  root.block_logical = 200;
  root.source = "primary";
  root.state = "current";
  root.created_utc = "2026-12-05T10:00:01Z";
  std::int64_t root_row = 0;
  check(repo.insert_root(root, &root_row, &error), "root inserted");

  catalog::FileRow file;
  file.root_row = root_row;
  file.path = "a/b.txt";
  file.size = 5;
  check(repo.insert_file(file, &error), "file inserted");
  check(!repo.insert_file(file, &error), "a duplicate path under one root is refused");

  catalog::FileRow orphan = file;
  orphan.root_row = 9999;
  orphan.path = "x";
  check(!repo.insert_file(orphan, &error), "a file under a missing root is refused (foreign keys on)");

  catalog::RootRow bad = root;
  bad.source = "";
  check(!repo.insert_root(bad, nullptr, &error), "an empty source violates the schema check");

  check(repo.insert_conflict({run, "path_conflict", "a/b.txt", "two inodes", "2026-12-05T10:00:02Z"}, &error),
        "conflict inserted");
  check(repo.finish_run(run, "complete", "2026-12-05T10:00:03Z", "ok", &error), "run finishes");
  check(!repo.finish_run(777, "complete", "2026-12-05T10:00:03Z", "", &error), "finishing a missing run fails");

  std::uint64_t n = 0;
  check(repo.count("files", run, &n, &error) && n == 1, "one file counted");
  check(repo.count("conflicts", run, &n, &error) && n == 1, "one conflict counted");
  std::vector<catalog::RunSummary> runs;
  check(repo.list_runs(&runs, &error) && runs.size() == 1 && runs[0].status == "complete",
        "run listed with its status");
}

}  // namespace

int main() {
  test_crc32c();
  test_image_basics();
  test_superblock_selection();
  test_chunk_map();
  test_scan_complete();
  test_dup_fallback_and_damage();
  test_refusals();
  test_names_and_missing_inodes();
  test_block_index_damage();
  test_catalog();

  std::cout << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
