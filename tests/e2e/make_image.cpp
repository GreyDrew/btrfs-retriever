// Writes a synthetic test image.
//   make_image basic|recovery OUT      a bare filesystem image
//   make_image subvol OUT              the recovery image in the layout of a Linux install (tree 5 -> "@")
//   make_image disk OUT                the recovery image inside an MBR disk (partition at 1 MiB)
//   make_image twovol OUT              two recovery images in a GPT disk
//   make_image e01 OUT_STEM            the MBR disk as OUT_STEM.E01
//   make_image vmdk OUT                the MBR disk as a monolithic sparse VMDK
#include <cstdio>
#include <cstring>
#include <string>

#include "support/disk_wrap.h"
#include "support/recovery_image.h"
#include "support/synthetic_image.h"

namespace {

bool write_bytes(const std::string& path, const bfr::testing::DiskBytes& b) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = std::fwrite(b.data(), 1, b.size(), f) == b.size();
  return std::fclose(f) == 0 && ok;
}

bfr::testing::DiskBytes mbr_disk() {
  bfr::testing::RecoveryImage fs;
  const std::uint64_t mib = 1ULL << 20;
  auto disk = bfr::testing::blank_disk(mib + fs.bytes().size() + mib);
  bfr::testing::place(disk, fs.bytes(), mib);
  bfr::testing::write_mbr(disk, {{&fs.bytes(), 2048}});
  return disk;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string mode = argc == 3 ? argv[1] : "";
  if (mode != "basic" && mode != "recovery" && mode != "disk" && mode != "twovol" && mode != "e01" && mode != "vdi" && mode != "vmdk" && mode != "snap" && mode != "subvol" && mode != "trunc") {
    std::fprintf(stderr, "usage: make_image [basic|recovery|subvol|snap|disk|twovol|e01|vdi|vmdk|trunc] OUT\n");
    return 2;
  }
  if (mode == "recovery") {
    bfr::testing::RecoveryImage image;
    return image.write_to(argv[2]) ? 0 : 1;
  }
  if (mode == "trunc") {
    bfr::testing::RecoveryImageOptions options;
    options.truncated_file = true;
    bfr::testing::RecoveryImage image(options);
    return image.write_to(argv[2]) ? 0 : 1;
  }
  if (mode == "subvol") {
    bfr::testing::RecoveryImageOptions options;
    options.subvolume_layout = true;
    bfr::testing::RecoveryImage image(options);
    return image.write_to(argv[2]) ? 0 : 1;
  }
  if (mode == "snap") {
    bfr::testing::RecoveryImageOptions options;
    options.subvolume_layout = true;
    options.snapshot_tree = true;
    bfr::testing::RecoveryImage image(options);
    return image.write_to(argv[2]) ? 0 : 1;
  }
  if (mode == "disk") return write_bytes(argv[2], mbr_disk()) ? 0 : 1;
  if (mode == "vmdk") return bfr::testing::write_vmdk_of(mbr_disk(), argv[2], 0xBEEF) ? 0 : 1;
  if (mode == "vdi") return bfr::testing::write_vdi(mbr_disk(), argv[2]).empty() ? 1 : 0;
  if (mode == "e01") return bfr::testing::write_e01(mbr_disk(), argv[2], 2).empty() ? 1 : 0;
  if (mode == "twovol") {
    bfr::testing::RecoveryImage a, b;
    const std::uint64_t mib = 1ULL << 20;
    auto disk = bfr::testing::blank_disk(mib + a.bytes().size() + b.bytes().size() + 2 * mib);
    bfr::testing::place(disk, a.bytes(), mib);
    bfr::testing::place(disk, b.bytes(), mib + a.bytes().size());
    bfr::testing::write_gpt(disk, {{&a.bytes(), 2048}, {&b.bytes(), (mib + a.bytes().size()) / 512}});
    return write_bytes(argv[2], disk) ? 0 : 1;
  }
  bfr::testing::SyntheticImage image;
  return image.write_to(argv[2]) ? 0 : 1;
}
