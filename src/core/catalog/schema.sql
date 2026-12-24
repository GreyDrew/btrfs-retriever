-- schema.sql
--
-- Btrfs Retriever catalog schema. Canonical DDL; catalog.cpp must not keep a
-- second copy of this text.
--
-- Principles:
--   1. Every row carries its provenance. Findings store what was seen; which
--      run, which root, which block it came from is a foreign key, not a
--      repeated column. The image path and block numbers are not duplicated
--      across tables.
--   2. The catalog is an index to the evidence, not the evidence. Block data
--      lives in the append-only index; the catalog records what the tool
--      concluded about it. When a conclusion is reversed, the row is not
--      edited — the reversal lands in conflicts.
--   3. Timestamps are ISO-8601 UTC strings. Lexical order equals chronological
--      order, and report tooling can print them without a timezone conversion.
--
-- This file contains DDL only. Connection pragmas and migrations belong to
-- catalog_store.cpp.

-- ----------------------------------------------------------------- runs ---

-- One scan/recovery attempt. Several runs may exist per image; every other
-- table traces back to a run through its foreign key.
CREATE TABLE IF NOT EXISTS runs (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    image_path   TEXT    NOT NULL,
    image_size   INTEGER NOT NULL,
    started_utc  TEXT    NOT NULL,
    finished_utc TEXT,
    status       TEXT    NOT NULL DEFAULT 'running',
    notes        TEXT,
    CHECK (image_size >= 0),
    CHECK (finished_utc IS NULL OR finished_utc >= started_utc)
);

-- ---------------------------------------------------------------- roots ---

-- A confirmed B-tree root. Several generations may exist per root_id, so the
-- generation is its own column and which one to trust is expressed as a state
-- value in the trust model (ADR-0005), not by choosing a row here.
CREATE TABLE IF NOT EXISTS roots (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id         INTEGER NOT NULL REFERENCES runs(id) ON DELETE CASCADE,
    root_id        INTEGER NOT NULL,
    generation     INTEGER NOT NULL,
    block_offset   INTEGER NOT NULL,
    block_logical  INTEGER NOT NULL,
    source         TEXT    NOT NULL,   -- primary | backup | found
    state          TEXT    NOT NULL,   -- trust-model state value (ADR-0005)
    created_utc    TEXT    NOT NULL,
    CHECK (generation > 0),
    CHECK (block_offset >= 0),
    CHECK (block_logical >= 0),
    CHECK (length(source) > 0),
    CHECK (length(state) > 0)
);

-- ---------------------------------------------------------------- files ---

-- Directory entries. missing means "the path existed but its data was not
-- found" — a distinct state that must be reportable as such, not folded into
-- an extraction error.
CREATE TABLE IF NOT EXISTS files (
    id       INTEGER PRIMARY KEY AUTOINCREMENT,
    root_id  INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
    path     TEXT    NOT NULL,
    size     INTEGER NOT NULL,
    mode     INTEGER NOT NULL,
    uid      INTEGER NOT NULL,
    gid      INTEGER NOT NULL,
    missing  INTEGER NOT NULL DEFAULT 0,
    CHECK (size >= 0),
    CHECK (missing IN (0, 1)),
    CHECK (length(path) > 0),
    UNIQUE (root_id, path)
);

-- --------------------------------------------------------------- extents ---

-- Extent-level mapping as confirmed on disk. Extent rather than block: most
-- loss happens in ranges, and finer units make "what survived" harder to
-- state accurately.
CREATE TABLE IF NOT EXISTS extents (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    root_id       INTEGER NOT NULL REFERENCES roots(id) ON DELETE CASCADE,
    logical       INTEGER NOT NULL,
    generation    INTEGER NOT NULL,
    length        INTEGER NOT NULL,
    block_offset  INTEGER NOT NULL,
    state         TEXT    NOT NULL,
    CHECK (generation > 0),
    CHECK (length > 0),
    CHECK (block_offset >= 0),
    CHECK (length(state) > 0)
);

-- ------------------------------------------------------------- conflicts --

-- Two candidates disagree about the same subject. Rows are never overwritten:
-- the fact that the verdict flipped is itself evidence, so it is appended.
CREATE TABLE IF NOT EXISTS conflicts (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id       INTEGER NOT NULL REFERENCES runs(id) ON DELETE CASCADE,
    kind         TEXT    NOT NULL,
    path         TEXT    NOT NULL,
    detail       TEXT    NOT NULL,
    created_utc  TEXT    NOT NULL
);

-- --------------------------------------------------------------- indexes --

CREATE INDEX IF NOT EXISTS idx_roots_run     ON roots(run_id);
CREATE INDEX IF NOT EXISTS idx_extents_root  ON extents(root_id, logical);
CREATE INDEX IF NOT EXISTS idx_conflicts_run ON conflicts(run_id, kind);
