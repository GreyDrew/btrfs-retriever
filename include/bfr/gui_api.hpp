#ifndef BFR_GUI_API_HPP
#define BFR_GUI_API_HPP

/**
 * @file gui_api.hpp
 * @brief Public C++ API for GUI integration with btrfs-retriever
 * 
 * This header provides a stable, structured interface between the GUI layer
 * and the underlying bfr_core / btrfs_retriever_engine libraries. It replaces
 * CLI text parsing with typed return values, progress callbacks, and
 * cancellation support.
 * 
 * Design principles:
 * - No std::cout/stderr usage (GUI controls all output)
 * - Structured error handling via std::expected or error codes
 * - Progress reporting via callbacks (not polling)
 * - Thread-safe where applicable (GUI calls from main thread, jobs on workers)
 * - Platform-agnostic (no POSIX/Win32 specifics in this layer)
 */

#include <string>
#include <vector>
#include <optional>
#include <functional>
#include <chrono>
#include <cstdint>
#include <memory>
#include <variant>
#include <stdexcept>

// Forward declarations from internal libraries
namespace bfr {
    class ImageHandle;
    class ScanResult;
    class ManifestEntry;
    struct ExtractionPolicy;
    struct ExtractionResult;
    struct VerificationResult;
}

namespace bfr::gui {

// ============================================================================
// Error Handling
// ============================================================================

/**
 * @brief Severity levels for errors and warnings
 */
enum class ErrorSeverity {
    Info,       ///< Informational message
    Warning,    ///< Non-fatal issue (e.g., unsupported feature)
    Error,      ///< Recoverable error (e.g., single file extraction failed)
    Fatal       ///< Unrecoverable error (e.g., invalid image, I/O failure)
};

/**
 * @brief Structured error information
 */
struct GuiError {
    ErrorSeverity severity;
    int code;                    ///< Application-specific error code
    std::string message;         ///< Human-readable description
    std::string details;         ///< Technical details (for logs)
    std::string context;         ///< Operation context (e.g., "scan", "extract")
    
    GuiError(ErrorSeverity sev, int c, const std::string& msg, 
             const std::string& det = "", const std::string& ctx = "")
        : severity(sev), code(c), message(msg), details(det), context(ctx) {}
};

/**
 * @brief Result type that carries either success data or an error
 */
template<typename T>
using GuiResult = std::variant<T, GuiError>;

// Helper to check if result is success
template<typename T>
bool is_success(const GuiResult<T>& result) {
    return std::holds_alternative<T>(result);
}

// Helper to extract value or throw
template<typename T>
const T& get_value(const GuiResult<T>& result) {
    if (!is_success(result)) {
        throw std::runtime_error("Attempted to get value from error result");
    }
    return std::get<T>(result);
}

// ============================================================================
// Image Information
// ============================================================================

/**
 * @brief Basic information about a Btrfs image/device
 */
/// One region of a disk image that may hold a filesystem (from MBR/GPT or by probing).
struct PartitionEntry {
    int index = 0;               ///< 1-based, the number to pass as ImageSelection::partition
    std::string scheme;          ///< "gpt", "mbr", "scan", "whole"
    uint64_t offset = 0;         ///< bytes from the start of the medium
    uint64_t length = 0;
    std::string type;
    std::string name;
    bool btrfs = false;          ///< a btrfs superblock was found here
    std::string btrfs_label;
};

struct ImageLayoutInfo {
    std::string container;       ///< "raw", "block" or "e01"
    uint64_t media_size = 0;
    std::string table;           ///< "gpt", "mbr", "gpt+mbr", "none"
    std::vector<PartitionEntry> partitions;
    std::vector<std::string> notes;
};

/// Which region of the image to read. Open error 1006 = a VDI or VMDK snapshot disk needs its parent. Nothing set = the only btrfs region found.
struct ImageSelection {
    std::optional<int> partition;
    std::optional<uint64_t> offset;
    std::optional<uint64_t> length;
    std::string vdi_parent;      ///< VDI/VMDK snapshot disk: parent file (error 1006 asks for it)
    unsigned vdi_layer = 0;      ///< chain layer, 0 = newest (see ImageInfo::layers)
};

/// Options for a scan. hash_mode: "none", "quick" (default) or "full".
struct ScanRequest {
    std::string run_directory;
    std::string hash_mode = "quick";
    uint64_t fs_root_id = 5;
    bool enumerate_files = true;
    bool build_block_inventory = true;
    uint64_t max_files = 0;                    ///< 0 = engine default
    std::vector<uint64_t> superblock_offsets;  ///< empty = the standard three
};

struct ImageInfo {
    std::string path;            ///< Path to image file or device
    std::string container = "raw";  ///< "raw", "block" or "e01"
    uint64_t media_size = 0;     ///< whole medium; size_bytes is the selected region
    uint64_t region_offset = 0;  ///< where the selected region starts in the medium
    std::vector<std::string> layers;  ///< VDI/VMDK chain, newest first; empty for other formats
    unsigned layer = 0;          ///< the chain layer being read
    uint64_t size_bytes;         ///< Total size in bytes
    std::string format;          ///< "raw", "qcow2", etc.
    bool is_device;              ///< true if block device, false if file
    bool is_readable;            ///< Can we open it read-only?
    std::string error_message;   ///< If not readable, why?
    
    // Btrfs-specific metadata (populated after opening)
    std::optional<uint64_t> fsid;           ///< Filesystem UUID (as integer pair)
    std::optional<uint64_t> generation;     ///< Latest generation number
    std::optional<std::string> label;       ///< Volume label
    std::optional<uint32_t> nodesize;       ///< Node size (typically 16K or 64K)
    std::optional<uint32_t> sectorsize;     ///< Sector size (typically 4K)
    std::optional<std::string> checksum_type; ///< "crc32c", "xxhash", etc.
};

// ============================================================================
// Subvolume & Root Discovery (NEW)
// ============================================================================

/**
 * @brief Information about a Btrfs subvolume/root tree
 * 
 * This struct represents one root/subvolume discovered in the image.
 * It allows the GUI to present a "Time Machine" interface where users
 * can choose which subvolume and generation to scan/recover.
 */
struct BtrfsRootInfo {
    uint64_t root_id = 0;                    ///< The root ID (e.g., 5, 256, 257)
    std::string name;                        ///< Leaf name from the filesystem ("home", "<FS_TREE>"); empty if unknown
    uint64_t parent_id = 0;                  ///< Subvolume that contains this one (0 if unknown)
    uint64_t latest_generation = 0;          ///< Most recent generation number for this root
    std::vector<uint64_t> available_generations; ///< All generations found (sorted newest-first)
    std::string status;                      ///< "current", "orphan", "conflict", etc.
    bool is_snapshot = false;                ///< the root item names a parent subvolume uuid
    std::string label;                       ///< plain-language label ("Home folders"); never empty
    
    // Display helpers
    std::string display_name() const {
        if (name.empty()) {
            return "Root " + std::to_string(root_id);
        }
        std::string label = name + " (ID " + std::to_string(root_id);
        if (parent_id != 0) label += ", in " + std::to_string(parent_id);
        return label + ")";
    }
};

// ============================================================================
// Scan Progress & Results
// ============================================================================

/**
 * @brief Progress callback signature for long-running operations
 * 
 * @param current Current progress value (e.g., bytes processed, files scanned)
 * @param total Total expected value (may be 0 if unknown)
 * @param message Human-readable status message
 * @param should_cancel Set to true to request cancellation
 */
using ProgressCallback = std::function<void(
    uint64_t current,
    uint64_t total,
    const std::string& message,
    bool& should_cancel
)>;

/**
 * @brief Log message callback for streaming operation logs
 * 
 * @param timestamp Time when message was generated
 * @param level Log level ("INFO", "WARN", "ERROR")
 * @param message Log message content
 */
using LogCallback = std::function<void(
    std::chrono::system_clock::time_point timestamp,
    const std::string& level,
    const std::string& message
)>;

/**
 * @brief Summary of a superblock copy found during scan
 */
struct SuperblockCopy {
    uint64_t bytenr;             ///< Byte offset of superblock
    uint64_t generation;         ///< Generation number
    uint64_t flags;              ///< Superblock flags
    bool valid;                  ///< Passed validation checks
    std::string validation_errors; ///< If invalid, why?
};

/**
 * @brief Conflict or inconsistency found during scan
 */
struct ScanConflict {
    enum class Type {
        SuperblockMismatch,      ///< Multiple superblocks disagree
        RootTreeConflict,        ///< Multiple root trees at same generation
        FileConflict,            ///< Same path in multiple roots
        MetadataCorruption       ///< Checksum or structural error
    };
    
    Type type;
    std::string description;
    std::vector<std::string> evidence_ids; ///< References to evidence files
    std::optional<uint64_t> affected_bytenr; ///< Affected byte offset
    std::optional<std::string> affected_path; ///< Affected file path
};

/**
 * @brief Complete result from a filesystem scan
 */
struct ScanResultSummary {
    // Basic info
    std::string run_id;          ///< Unique identifier for this scan
    std::chrono::system_clock::time_point start_time;
    std::chrono::system_clock::time_point end_time;
    std::chrono::milliseconds duration;
    
    // Superblock analysis
    std::vector<SuperblockCopy> superblock_copies;
    std::optional<uint64_t> selected_superblock; ///< Which one was used
    
    // Tree scanning results
    uint64_t roots_found;        ///< Number of root trees discovered
    uint64_t files_indexed;      ///< Total files found across all roots
    
    // Issues detected
    std::vector<ScanConflict> conflicts;
    std::vector<std::string> warnings; ///< Non-fatal warnings
    std::vector<std::string> unsupported_features; ///< Features we can't handle
    
    // Status
    bool completed;              ///< Did scan finish normally?
    bool cancelled;              ///< Was scan cancelled by user?
    std::optional<GuiError> error; ///< If failed, what went wrong?
    
    // Paths to generated artifacts
    std::string manifest_path;   ///< Path to manifest.txt
    std::string catalog_path;    ///< Path to catalog.sqlite
    std::string index_dir;       ///< Path to index/*.rec directory
    std::string blocks_dir;      ///< Path to blocks/*.idx directory
};

// ============================================================================
// Manifest Entry (File/Directory Listing)
// ============================================================================

/**
 * @brief Status of a file/directory entry in the manifest
 */
enum class EntryStatus {
    Unknown,         ///< Not yet verified
    Verified,        ///< Checksums match, fully intact
    Partial,         ///< Some data recovered, some missing
    Corrupted,       ///< Data present but checksums fail
    Missing,         ///< Referenced but not found in any root
    Conflict,        ///< Exists in multiple roots with different content
    Unverified       ///< Present but verification not yet run
};

inline const char* to_string(EntryStatus status) {
    switch (status) {
        case EntryStatus::Unknown: return "Unknown";
        case EntryStatus::Verified: return "Verified";
        case EntryStatus::Partial: return "Partial";
        case EntryStatus::Corrupted: return "Corrupted";
        case EntryStatus::Missing: return "Missing";
        case EntryStatus::Conflict: return "Conflict";
        case EntryStatus::Unverified: return "Unverified";
    }
    return "Unknown";
}

/**
 * @brief A single file or directory entry from the manifest
 */
struct ManifestEntry {
    std::string path;            ///< Full path within filesystem
    bool is_directory;           ///< true if directory, false if file
    uint64_t size;               ///< Size in bytes (0 for directories)
    EntryStatus status;          ///< Current verification status
    
    // Location info
    std::optional<uint64_t> inode;        ///< Inode number
    std::optional<uint64_t> generation;   ///< Generation when last modified
    std::optional<uint64_t> transid;      ///< Transaction ID
    
    // Checksums
    std::optional<std::string> data_checksum;   ///< SHA256 or similar
    std::optional<std::string> metadata_checksum; ///< Metadata hash
    
    // Conflict info (if status == Conflict)
    std::optional<uint32_t> conflict_count; ///< Number of conflicting versions
    std::optional<std::string> primary_root_id; ///< Which root is considered primary
    
    // Evidence references
    std::vector<std::string> evidence_ids; ///< Links to evidence files
    
    // Extraction info
    bool extracted;              ///< Has this been extracted yet?
    std::optional<std::string> extracted_path; ///< Where it was extracted to
    std::optional<std::string> extraction_error; ///< If extraction failed, why?
};

/**
 * @brief Filter criteria for querying manifest entries
 */
struct ManifestFilter {
    std::optional<std::string> path_prefix;    ///< Only entries starting with this path
    std::optional<EntryStatus> status;          ///< Only entries with this status
    std::optional<bool> is_directory;           ///< Only files or only directories
    std::optional<uint64_t> min_size;           ///< Minimum file size
    std::optional<uint64_t> max_size;           ///< Maximum file size
    std::optional<std::string> search_text;     ///< Text search in path
    bool show_conflicts_only = false;           ///< Only show conflicted entries
    bool show_unverified_only = false;          ///< Only show unverified entries
    
    // Pagination
    uint32_t offset = 0;                        ///< Skip first N entries
    uint32_t limit = 0;                         ///< Max entries to return (0 = unlimited)
};

/**
 * @brief Query result for manifest entries
 */
struct ManifestQueryResult {
    std::vector<ManifestEntry> entries;
    uint64_t total_count;        ///< Total matching entries (before pagination)
    uint32_t returned_count;     ///< Actually returned in this batch
};

// ============================================================================
// Extraction
// ============================================================================

/**
 * @brief Policy for how extractions should behave
 */
struct ExtractionPolicy {
    std::string destination_dir; ///< Where to extract files
    std::string btrfs_restore_path; ///< Path to btrfs-restore binary
    bool overwrite_existing = false; ///< Overwrite files that already exist?
    bool dry_run = false;        ///< Preview without actually extracting?
    bool preserve_timestamps = true; ///< Keep original modification times?
    bool skip_directories = false; ///< Only extract files, not directory structure?
    
    // Advanced options
    std::optional<std::string> snapshot_name; ///< Extract from specific snapshot
    std::optional<uint64_t> generation;       ///< Extract from specific generation
};

/**
 * @brief Result of extracting a single file
 */
struct ExtractionFileResult {
    std::string source_path;     ///< Path in Btrfs filesystem
    std::string destination_path; ///< Where it was extracted to
    bool success;                ///< Did extraction succeed?
    uint64_t bytes_extracted;    ///< How many bytes were written
    std::optional<std::string> error_message; ///< If failed, why?
    std::string command_used;    ///< The actual btrfs-restore command run
};

/**
 * @brief Overall result of an extraction operation
 */
struct ExtractionResult {
    std::string run_id;          ///< Which run this extraction belongs to
    std::chrono::system_clock::time_point start_time;
    std::chrono::system_clock::time_point end_time;
    std::chrono::milliseconds duration;
    
    uint64_t total_files_requested; ///< How many files were requested
    uint64_t files_succeeded;    ///< Successfully extracted
    uint64_t files_skipped;      ///< Skipped (already exist, dry-run, etc.)
    uint64_t files_failed;       ///< Failed to extract
    
    std::vector<ExtractionFileResult> file_results; ///< Per-file details
    std::optional<GuiError> error; ///< If entire operation failed
    
    bool completed;              ///< Did it finish normally?
    bool cancelled;              ///< Was it cancelled?
};

// ============================================================================
// Verification
// ============================================================================

/**
 * @brief Result of verifying a single file
 */
struct VerificationFileResult {
    std::string path;            ///< File path
    bool checksum_valid;         ///< Does checksum match?
    bool exists_on_disk;         ///< Does extracted file exist?
    std::optional<std::string> expected_checksum;
    std::optional<std::string> actual_checksum;
    std::optional<std::string> error_message; ///< If verification failed
};

/**
 * @brief Overall result of a verification operation
 */
struct VerificationResult {
    std::string run_id;
    std::chrono::system_clock::time_point start_time;
    std::chrono::system_clock::time_point end_time;
    std::chrono::milliseconds duration;
    
    uint64_t total_files_checked;
    uint64_t files_valid;
    uint64_t files_invalid;
    uint64_t files_missing;
    
    std::vector<VerificationFileResult> file_results;
    std::optional<GuiError> error;
    
    bool completed;
    bool cancelled;
};

// ============================================================================
// Run Management
// ============================================================================

/**
 * @brief Metadata about a recovery run
 */
struct RunMetadata {
    std::string run_id;          ///< Unique run identifier
    std::string source_image_path; ///< Path to source image/device
    uint64_t source_image_size;  ///< Size of source image
    std::optional<std::string> source_image_hash; ///< SHA256 of source image
    
    std::chrono::system_clock::time_point created_at;
    std::chrono::system_clock::time_point last_modified;
    
    std::string phase;           ///< "scanning", "indexed", "extracting", "complete"
    uint32_t revision;           ///< Incremented on each re-scan
    
    // Health indicators
    bool manifest_valid;         ///< Is manifest.txt parseable?
    bool catalog_valid;          ///< Is catalog.sqlite accessible?
    bool index_chain_healthy;    ///< Are index/*.rec files consistent?
    
    // Statistics
    uint64_t total_entries;      ///< Files + directories in manifest
    uint64_t extracted_count;    ///< How many have been extracted
    uint64_t verified_count;     ///< How many have been verified
    
    std::string run_directory;   ///< Path to the run folder
};

// ============================================================================
// Main API Class
// ============================================================================

/**
 * @brief Primary interface for GUI-to-engine communication
 * 
 * This class provides all operations needed by the GUI. It is designed to be
 * instantiated once per application lifetime and reused across operations.
 * 
 * Thread safety: All methods are safe to call from the GUI main thread.
 * Long-running operations (scan, extract, verify) accept callbacks that
 * will be invoked on the calling thread (GUI should dispatch to worker).
 */
/**
 * @brief One file found by deleted-file recovery
 *
 * `tier` is "T1".."T5": an evidence level, not a probability (docs/confidence.md).
 */
struct RecoveredFile {
    std::string path;
    std::string kind;          ///< "deleted" or "previous_version"
    std::string tier;
    std::string source;        ///< "old_root" or "stale_leaves"
    uint64_t generation = 0;
    uint64_t inode = 0;
    uint64_t size = 0;
    std::string data_state;    ///< verified | unverified | partial | absent
    uint64_t bytes_readable = 0;
    std::string output;        ///< relative to the run directory; empty if not written
    std::string notes;
    uint64_t mtime = 0;        ///< seconds since 1970 from the inode; 0 = unknown
    uint64_t ctime = 0;
};

/** @brief What to look for and what to write; mirrors `bfr-cli recover` */
struct RecoverRequest {
    std::string run_directory;
    uint64_t fs_root_id = 5;
    bool all_generations = false;       ///< every backup root, not only the newest
    std::optional<uint64_t> generation; ///< exactly one backup root
    bool find_deleted = false;          ///< also sweep metadata chunks for stale leaves
    bool include_snapshots = false;     ///< also read snapshots of the chosen subvolume
    uint64_t max_scan_bytes = 0;        ///< sweep budget, 0 = unbounded
    std::string min_confidence = "T3";  ///< extract tiers up to this one
    std::string kind = "deleted";       ///< "deleted", "previous" (older versions of live files) or "all"
    std::vector<std::string> include_paths;  ///< prefixes or wildcards; empty = everything
    std::vector<std::string> exclude_paths;  ///< same syntax; wins over include
    bool extract = true;
    bool allow_overwrite = false;
    std::string output_directory;       ///< default: <run>/recovered
};

struct RecoverySummary {
    std::vector<RecoveredFile> files;
    uint64_t tier_counts[5] = {0, 0, 0, 0, 0};   ///< T1..T5
    uint64_t extracted = 0;
    uint64_t skipped = 0;
    uint64_t failed = 0;
    uint64_t filtered_out = 0;                   ///< found but rejected by kind/path filters
    uint64_t root_id = 0;                        ///< subvolume tree that was read
    bool complete = false;              ///< every source read cleanly and nothing failed
    std::vector<std::string> sources;   ///< one line per place metadata was looked for
    std::vector<std::string> warnings;
    std::string record_path;
    std::string output_directory;                ///< where extracted files were written
};


// ---- audit, seal and compare (shared with the CLI) -------------------------
struct AuditEntry {
    std::string severity;   ///< "info" | "notice" | "warning"
    std::string code;       ///< stable identifier
    std::string text;
};

enum class SealState { Intact, Broken, NoSeal };
enum class SealSignatureState { Unsigned, Valid, Invalid, NoKey };

struct SealInfo {
    SealState state = SealState::NoSeal;
    uint64_t files = 0;
    std::string digest;     ///< set by seal_run
    SealSignatureState signature = SealSignatureState::Unsigned;
    std::string key_id;     ///< signer's key id (SHA-256 of the raw public key)
};

struct RunDiffEntry {
    std::string change;     ///< "added" | "removed" | "changed"
    std::string path;
    std::string tier_a, tier_b;
    uint64_t size_a = 0, size_b = 0;
};

class GuiApi {
public:
    GuiApi();
    ~GuiApi();
    
    // Prevent copying (manages internal state)
    GuiApi(const GuiApi&) = delete;
    GuiApi& operator=(const GuiApi&) = delete;
    
    // Allow moving
    GuiApi(GuiApi&&) noexcept;
    GuiApi& operator=(GuiApi&&) noexcept;

    // ------------------------------------------------------------------------
    // Image Operations
    // ------------------------------------------------------------------------
    
    /**
     * @brief Open and inspect a Btrfs image or device
     * 
     * @param image_path Path to image file or block device
     * @return ImageInfo with basic metadata, or error if cannot open
     */
    GuiResult<ImageInfo> open_image(const std::string& image_path, const ImageSelection& selection = {});

    /**
     * @brief Read the partition layout of an image without opening it for work.
     * Use this to let the user choose when open_image reports several btrfs volumes
     * (error code 1004). For a VDI or VMDK snapshot pass its parent (and the layer, 0 = newest)
     * so the layout is read from the same chain open_image uses.
     */
    GuiResult<ImageLayoutInfo> inspect_image(const std::string& image_path,
                                             const std::string& vdi_parent = {},
                                             unsigned vdi_layer = 0);
    
    /**
     * @brief Close currently opened image (if any)
     */
    void close_image();
    
    /**
     * @brief Check if an image is currently open
     */
    bool has_open_image() const;

    // ------------------------------------------------------------------------
    // Subvolume & Root Discovery (NEW)
    // ------------------------------------------------------------------------
    
    /**
     * @brief Enumerate all Btrfs roots/subvolumes in the image
     * 
     * This method reads the root tree and returns information about every
     * subvolume/snapshot found, including their available generations.
     * This enables the GUI to present a "Time Machine" interface.
     * 
     * @param image_path Path to the image file
     * @return Vector of BtrfsRootInfo, or error if root tree is unreadable
     */
    GuiResult<std::vector<BtrfsRootInfo>> get_available_roots();

    // ------------------------------------------------------------------------
    // Scan Operations
    // ------------------------------------------------------------------------
    
    /**
     * @brief Start a full filesystem scan
     * 
     * This is a long-running operation. Progress and log callbacks will be
     * invoked periodically. The operation can be cancelled by setting
     * should_cancel to true in the progress callback.
     * 
     * @param run_directory Where to store scan artifacts (manifest, catalog, etc.)
     * @param progress_cb Callback for progress updates
     * @param log_cb Callback for log messages
     * @return ScanResultSummary when complete, or error
     */
    GuiResult<ScanResultSummary> scan_image(
        const std::string& run_directory,
        ProgressCallback progress_cb,
        LogCallback log_cb
    );

    /// Same, with options (hash mode, subvolume, limits).
    GuiResult<ScanResultSummary> scan_image(
        const ScanRequest& request,
        ProgressCallback progress_cb,
        LogCallback log_cb
    );

    /**
     * @brief Compute the full SHA-256 of a scanned run's volume and record it in the
     * manifest. Reads the whole region; cancellable through the progress callback.
     */
    GuiResult<std::string> hash_image(const std::string& run_directory,
                                      ProgressCallback progress_cb,
                                      LogCallback log_cb);
    
    /**
     * @brief Load an existing scan result from disk
     * 
     * @param run_directory Path to existing run folder
     * @return ScanResultSummary from previous scan, or error
     */
    GuiResult<ScanResultSummary> load_scan(const std::string& run_directory);

    // ------------------------------------------------------------------------
    // Deleted-file recovery
    // ------------------------------------------------------------------------

    /**
     * @brief Find, rate and optionally extract deleted files for a scanned run
     *
     * Opens the run's own image; no image needs to be open in this object.
     * Cancel by setting should_cancel in the progress callback.
     */
    GuiResult<RecoverySummary> recover_deleted(
        const RecoverRequest& request,
        ProgressCallback progress_cb,
        LogCallback log_cb
    );

    /** @brief Load the recovery.txt of an earlier recover run */
    GuiResult<RecoverySummary> load_recovery(const std::string& run_directory);

    /** @brief Observations about the open image: superblock copies, backup roots, root tree. Facts, not verdicts. */
    GuiResult<std::vector<AuditEntry>> audit_image();

    /** @brief Write seal.txt (SHA-256 of every file in the run). Tamper-evident, not a signature. */
    GuiResult<SealInfo> seal_run(const std::string& run_directory, const std::string& private_key_pem = {});
    GuiResult<SealInfo> verify_seal(const std::string& run_directory, const std::string& public_key_pem = {});
    /** @brief New Ed25519 signing key pair (PEM). Never overwrites. */
    GuiResult<bool> generate_signing_key(const std::string& private_pem, const std::string& public_pem);

    /** @brief Compare the recovery records of two runs. */
    GuiResult<std::vector<RunDiffEntry>> compare_runs(const std::string& run_a, const std::string& run_b);

    // ------------------------------------------------------------------------
    // Manifest Query Operations
    // ------------------------------------------------------------------------
    
    /**
     * @brief Query manifest entries with filtering and pagination
     * 
     * @param run_directory Path to run folder containing manifest
     * @param filter Criteria for filtering entries
     * @return Matching entries with total count
     */
    GuiResult<ManifestQueryResult> query_manifest(
        const std::string& run_directory,
        const ManifestFilter& filter
    );
    
    /**
     * @brief Get detailed information about a single entry
     * 
     * @param run_directory Path to run folder
     * @param entry_path Full path of the entry within Btrfs
     * @return Detailed ManifestEntry, or error if not found
     */
    GuiResult<ManifestEntry> get_entry_details(
        const std::string& run_directory,
        const std::string& entry_path
    );

    // ------------------------------------------------------------------------
    // Extraction Operations
    // ------------------------------------------------------------------------
    
    /**
     * @brief Extract files based on policy and selection
     * 
     * @param run_directory Path to run folder
     * @param policy Extraction configuration
     * @param paths_to_extract Specific paths to extract (empty = all)
     * @param progress_cb Progress callback
     * @param log_cb Log callback
     * @return ExtractionResult with per-file outcomes
     */
    GuiResult<ExtractionResult> extract_files(
        const std::string& run_directory,
        const ExtractionPolicy& policy,
        const std::vector<std::string>& paths_to_extract,
        ProgressCallback progress_cb,
        LogCallback log_cb
    );
    
    /**
     * @brief Preview extraction without actually doing it
     * 
     * Returns what would be extracted, estimated size, potential conflicts
     */
    GuiResult<ExtractionResult> preview_extraction(
        const std::string& run_directory,
        const ExtractionPolicy& policy,
        const std::vector<std::string>& paths_to_extract
    );

    // ------------------------------------------------------------------------
    // Verification Operations
    // ------------------------------------------------------------------------
    
    /**
     * @brief Verify extracted files against manifest checksums
     * 
     * @param run_directory Path to run folder
     * @param paths_to_verify Specific paths to verify (empty = all extracted)
     * @param progress_cb Progress callback
     * @param log_cb Log callback
     * @return VerificationResult with per-file validation status
     */
    GuiResult<VerificationResult> verify_extraction(
        const std::string& run_directory,
        const std::vector<std::string>& paths_to_verify,
        ProgressCallback progress_cb,
        LogCallback log_cb
    );

    // ------------------------------------------------------------------------
    // Run Management
    // ------------------------------------------------------------------------
    
    /**
     * @brief Get metadata about a run folder
     * 
     * Validates that the run folder is well-formed and returns summary stats
     */
    GuiResult<RunMetadata> get_run_metadata(const std::string& run_directory);

    /**
     * @brief Detect if image has changed since last scan
     * 
     * Compares current image hash/size/mtime with stored metadata
     */
    GuiResult<bool> detect_image_change(const std::string& run_directory);

    // ------------------------------------------------------------------------
    // Utility Operations
    // ------------------------------------------------------------------------
    
    /**
     * @brief Find btrfs-restore executable in PATH
     * 
     * @return Path to binary, or empty string if not found
     */
    std::string find_btrfs_restore() const;
    
    /**
     * @brief Get version information
     * 
     * @return Version string (e.g., "1.2.3")
     */
    std::string get_version() const;
    
    /**
     * @brief Generate a report in JSON or CSV format
     * 
     * @param run_directory Path to run folder
     * @param format "json" or "csv"
     * @param output_path Where to write the report
     * @return Success or error
     */
    GuiResult<bool> generate_report(
        const std::string& run_directory,
        const std::string& format,
        const std::string& output_path
    );

private:
    struct Impl;
    std::unique_ptr<Impl> pimpl_; ///< Implementation details (PIMPL idiom)
};

} // namespace bfr::gui

#endif // BFR_GUI_API_HPP
