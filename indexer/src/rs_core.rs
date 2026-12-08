//! WinRust `rust-search` core, ported into Flowtary's indexer (stage D).
//!
//! Portions Copyright 2026 Lemxy, MIT OR Apache-2.0
//! (upstream: plugins/rust-search/src/main.rs in https://github.com/Lemxy/WinRust).
//!
//! What changed from upstream:
//! - Initial scans and rebuilds are batched by record count. Every batch can
//!   checkpoint the index + cursor, so a scan can be paused and resumed.
//! - The full-volume scan is wrapped in the indexer's machine-wide resource
//!   recorder (`metrics::Recorder::start_guarded`). If the guard trips, the
//!   partial index is saved and the scan retries after a cooldown instead of
//!   forcing a full rebuild.
//! - A journal gap no longer triggers an unbounded rebuild loop: the rebuild is
//!   the same guarded, resumable scan, and the old index keeps serving queries
//!   until the new one is published.
//! - The named-pipe protocol and the on-disk snapshot format are unchanged, so
//!   Flowtary's existing thin client (src/rs_search_client.cpp) works as-is.
use anyhow::{Context, Result};
use std::{
    fs::{self, File},
    io::{self, BufWriter, Read, Write},
    mem::{size_of, ManuallyDrop},
    os::windows::io::FromRawHandle,
    path::{Path, PathBuf},
    ptr,
    sync::{Arc, Mutex},
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};
use windows_sys::Win32::{
    Foundation::*,
    Security::{
        Authorization::ConvertStringSecurityDescriptorToSecurityDescriptorW, SECURITY_ATTRIBUTES,
    },
    Storage::FileSystem::*,
    System::{IO::DeviceIoControl, Ioctl::*, Pipes::*},
};

use crate::policy::Cancellation;

/// Compact file index. A file's slot is its MFT record number (the low 48 bits of
/// the FRN; the sequence number is dropped), so lookup is a plain Vec index.
#[derive(Clone, Copy, Default)]
#[repr(C, packed(2))]
struct Ent {
    parent: u32,
    off: u32,
    len: u16,
}

const _: () = assert!(size_of::<Ent>() == 10);

#[derive(Default)]
struct Index {
    ents: Vec<Ent>,
    arena: Vec<u8>,
    live: usize,
    garbage: usize,
}

const MAGIC: &[u8; 8] = b"RSIDX001";
const REC_MASK: u64 = (1 << 48) - 1;
const MAX_REC: usize = 1 << 28;
const SHOW: usize = 100;

impl Index {
    fn new() -> Self {
        Self::default()
    }

    fn len(&self) -> usize {
        self.live
    }

    fn insert(&mut self, frn: u64, parent: u64, name: &str) {
        let rec = (frn & REC_MASK) as usize;
        if rec >= MAX_REC || name.len() > u16::MAX as usize {
            return;
        }
        if rec >= self.ents.len() {
            if rec >= self.ents.capacity() {
                self.ents
                    .reserve_exact(rec + 1 - self.ents.len() + (1 << 16));
            }
            self.ents.resize(rec + 1, Ent::default());
        }
        let old = self.ents[rec].len as usize;
        if old > 0 {
            self.garbage += old;
        } else {
            self.live += 1;
        }
        if self.arena.capacity() - self.arena.len() < name.len() {
            self.arena.reserve_exact(1 << 20);
        }
        let off = self.arena.len() as u32;
        self.arena.extend_from_slice(name.as_bytes());
        self.ents[rec] = Ent {
            parent: (parent & REC_MASK) as u32,
            off,
            len: name.len() as u16,
        };
        if self.garbage > (2 << 20) && self.garbage * 8 > self.arena.len() {
            self.compact();
        }
    }

    fn remove(&mut self, frn: u64) {
        if let Some(e) = self.ents.get_mut((frn & REC_MASK) as usize) {
            if e.len > 0 {
                self.garbage += e.len as usize;
                e.len = 0;
                self.live -= 1;
            }
        }
    }

    fn name(&self, e: &Ent) -> &str {
        // SAFETY: the arena only ever receives bytes of a &str, and (off, len)
        // always span one whole name.
        unsafe {
            std::str::from_utf8_unchecked(
                &self.arena[e.off as usize..e.off as usize + e.len as usize],
            )
        }
    }

    fn get(&self, rec: u32) -> Option<(u32, &str)> {
        self.ents
            .get(rec as usize)
            .filter(|e| e.len > 0)
            .map(|e| (e.parent, self.name(e)))
    }

    fn par_filter_map<T: Send>(&self, f: impl Fn(u32, &str) -> Option<T> + Sync) -> Vec<T> {
        let threads = std::thread::available_parallelism()
            .map_or(1, |n| n.get())
            .min(8);
        let chunk = self.ents.len().div_ceil(threads).max(1);
        std::thread::scope(|s| {
            let f = &f;
            let jobs: Vec<_> = self
                .ents
                .chunks(chunk)
                .enumerate()
                .map(|(ci, c)| {
                    s.spawn(move || {
                        let live = c.iter().enumerate().filter(|(_, e)| e.len > 0);
                        live.filter_map(|(i, e)| f((ci * chunk + i) as u32, self.name(e)))
                            .collect::<Vec<T>>()
                    })
                })
                .collect();
            jobs.into_iter().flat_map(|j| j.join().unwrap()).collect()
        })
    }

    fn compact(&mut self) {
        let mut arena = Vec::with_capacity(self.arena.len() - self.garbage);
        for e in self.ents.iter_mut().filter(|e| e.len > 0) {
            let s = e.off as usize;
            let off = arena.len() as u32;
            arena.extend_from_slice(&self.arena[s..s + e.len as usize]);
            e.off = off;
        }
        self.arena = arena;
        self.garbage = 0;
    }

    fn shrink(&mut self) {
        self.compact();
        self.ents.shrink_to_fit();
        self.arena.shrink_to_fit();
    }

    fn write_to(&self, w: &mut impl Write, jid: u64, usn: i64) -> io::Result<()> {
        w.write_all(MAGIC)?;
        for v in [
            jid,
            usn as u64,
            self.ents.len() as u64,
            self.arena.len() as u64,
            self.live as u64,
        ] {
            w.write_all(&v.to_le_bytes())?;
        }
        for e in &self.ents {
            w.write_all(&e.parent.to_le_bytes())?;
            w.write_all(&e.off.to_le_bytes())?;
            w.write_all(&e.len.to_le_bytes())?;
            w.write_all(&[0, 0])?;
        }
        w.write_all(&self.arena)
    }

    fn read_from(b: &[u8]) -> Option<(Index, u64, i64)> {
        const HEADER: usize = 8 + 5 * 8;
        if b.len() < HEADER || &b[..8] != MAGIC {
            return None;
        }
        let num = |i: usize| u64::from_le_bytes(b[8 + i * 8..16 + i * 8].try_into().unwrap());
        let (jid, usn, n_ents, arena_len, live) = (
            num(0),
            num(1) as i64,
            num(2) as usize,
            num(3) as usize,
            num(4) as usize,
        );
        if n_ents > MAX_REC || b.len() != HEADER + n_ents * 12 + arena_len {
            return None;
        }
        let arena = b[HEADER + n_ents * 12..].to_vec();
        let (mut ents, mut seen, mut used) = (Vec::with_capacity(n_ents), 0usize, 0usize);
        for c in b[HEADER..HEADER + n_ents * 12].chunks_exact(12) {
            let e = Ent {
                parent: u32::from_le_bytes(c[0..4].try_into().unwrap()),
                off: u32::from_le_bytes(c[4..8].try_into().unwrap()),
                len: u16::from_le_bytes(c[8..10].try_into().unwrap()),
            };
            if e.len > 0 {
                let name = arena.get(e.off as usize..e.off as usize + e.len as usize)?;
                std::str::from_utf8(name).ok()?;
                seen += 1;
                used += e.len as usize;
            }
            ents.push(e);
        }
        (seen == live).then(|| {
            (
                Index {
                    ents,
                    arena,
                    live,
                    garbage: arena_len.saturating_sub(used),
                },
                jid,
                usn,
            )
        })
    }
}

fn open_volume(drive: char) -> Result<HANDLE, String> {
    let path: Vec<u16> = format!("\\\\.\\{drive}:").encode_utf16().chain([0]).collect();
    // SAFETY: path is null terminated; the returned handle is checked below.
    let h = unsafe {
        CreateFileW(
            path.as_ptr(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            ptr::null(),
            OPEN_EXISTING,
            0,
            ptr::null_mut(),
        )
    };
    if h == INVALID_HANDLE_VALUE {
        return Err(format!(
            "cannot open {drive}: (error {}). Run from an elevated (admin) shell; volume must be NTFS.",
            // SAFETY: GetLastError has no preconditions.
            unsafe { GetLastError() }
        ));
    }
    Ok(h)
}

fn close_volume(h: HANDLE) {
    // SAFETY: h was returned by CreateFileW and is owned by this caller.
    unsafe { CloseHandle(h) };
}

/// Calls f(frn, parent frn, reason, name) for each USN_RECORD_V2.
fn records(b: &[u8], mut f: impl FnMut(u64, u64, u32, String)) {
    let mut off = 8;
    while off + 60 <= b.len() {
        let r = &b[off..];
        let len = u32::from_le_bytes(r[0..4].try_into().unwrap()) as usize;
        if len == 0 || u16::from_le_bytes(r[4..6].try_into().unwrap()) != 2 {
            break;
        }
        let frn = u64::from_le_bytes(r[8..16].try_into().unwrap());
        let parent = u64::from_le_bytes(r[16..24].try_into().unwrap());
        let reason = u32::from_le_bytes(r[40..44].try_into().unwrap());
        let nlen = u16::from_le_bytes(r[56..58].try_into().unwrap()) as usize;
        let noff = u16::from_le_bytes(r[58..60].try_into().unwrap()) as usize;
        if noff + nlen > r.len() {
            break;
        }
        let name: Vec<u16> = r[noff..noff + nlen]
            .chunks_exact(2)
            .map(|c| u16::from_le_bytes([c[0], c[1]]))
            .collect();
        f(frn, parent, reason, String::from_utf16_lossy(&name));
        off += len;
    }
}

fn journal(h: HANDLE, allow_create: bool) -> Result<USN_JOURNAL_DATA_V0, String> {
    // SAFETY: USN_JOURNAL_DATA_V0 is a plain-old-data struct; zero is a valid start.
    let mut j: USN_JOURNAL_DATA_V0 = unsafe { std::mem::zeroed() };
    let mut n = 0u32;
    let query = |j: &mut USN_JOURNAL_DATA_V0, n: &mut u32| {
        // SAFETY: j/n are valid writable references with the correct sizes.
        unsafe {
            DeviceIoControl(
                h,
                FSCTL_QUERY_USN_JOURNAL,
                ptr::null(),
                0,
                j as *mut _ as _,
                size_of::<USN_JOURNAL_DATA_V0>() as u32,
                n,
                ptr::null_mut(),
            ) != 0
        }
    };
    if query(&mut j, &mut n) {
        return Ok(j);
    }
    // SAFETY: GetLastError has no preconditions.
    let err = unsafe { GetLastError() };
    if err != ERROR_JOURNAL_NOT_ACTIVE || !allow_create {
        return Err(format!(
            "USN journal not available (error {err}); pass --allow-create-journal only after confirming this volume is disposable"
        ));
    }
    let create = CREATE_USN_JOURNAL_DATA {
        MaximumSize: 32 << 20,
        AllocationDelta: 8 << 20,
    };
    // SAFETY: create is a valid POD input; no output buffer is requested.
    let made = unsafe {
        DeviceIoControl(
            h,
            FSCTL_CREATE_USN_JOURNAL,
            &create as *const _ as _,
            size_of::<CREATE_USN_JOURNAL_DATA>() as u32,
            ptr::null_mut(),
            0,
            &mut n,
            ptr::null_mut(),
        ) != 0
    };
    if !made || !query(&mut j, &mut n) {
        return Err(format!(
            "USN journal not available and could not be made (error {})",
            // SAFETY: GetLastError has no preconditions.
            unsafe { GetLastError() }
        ));
    }
    Ok(j)
}

fn full_path(idx: &Index, drive: char, mut rec: u32) -> String {
    let mut parts = Vec::new();
    while let Some((parent, name)) = idx.get(rec) {
        parts.push(name);
        rec = parent;
        if parts.len() > 256 {
            break;
        }
    }
    parts.reverse();
    format!("{drive}:\\{}", parts.join("\\"))
}

fn contains_ci(name: &str, t: &str) -> bool {
    if name.is_ascii() && t.is_ascii() {
        let (h, n) = (name.as_bytes(), t.as_bytes());
        if n.is_empty() {
            return true;
        }
        if n.len() > h.len() {
            return false;
        }
        'at: for i in 0..=h.len() - n.len() {
            if h[i].to_ascii_lowercase() != n[0] {
                continue;
            }
            for j in 1..n.len() {
                if h[i + j].to_ascii_lowercase() != n[j] {
                    continue 'at;
                }
            }
            return true;
        }
        false
    } else {
        name.to_lowercase().contains(t)
    }
}

fn query(idx: &Index, drive: char, terms: &[String]) -> (Vec<String>, usize) {
    let mut hits: Vec<(u8, u8, usize, u32)> = idx.par_filter_map(|rec, n| {
        if !terms.iter().all(|t| contains_ci(n, t)) {
            return None;
        }
        let n = n.to_lowercase();
        let rank = if n == terms[0] {
            0
        } else if n.starts_with(&terms[0]) {
            1
        } else {
            2
        };
        Some((
            !(n.ends_with(".lnk") || n.ends_with(".exe")) as u8,
            rank,
            n.len(),
            rec,
        ))
    });
    let total = hits.len();
    const CAND: usize = 1000;
    if hits.len() > CAND {
        hits.select_nth_unstable(CAND - 1);
        hits.truncate(CAND);
    }
    let mut paths: Vec<(u8, u8, u8, usize, String)> = hits
        .into_iter()
        .map(|(_, rank, _, f)| {
            let p = full_path(idx, drive, f);
            let l = p.to_lowercase();
            let tier = if l.ends_with(".lnk") {
                if l.contains(START_MENU) { 0 } else { 1 }
            } else if l.ends_with(".exe") {
                2
            } else {
                3
            };
            let junk = JUNK.iter().any(|j| l.contains(j)) as u8;
            (tier, rank, junk, p.len(), p)
        })
        .collect();
    paths.sort_unstable();
    (paths.into_iter().take(SHOW).map(|t| t.4).collect(), total)
}

const START_MENU: &str = "\\start menu\\programs\\";
const JUNK: [&str; 2] = ["\\winsxs\\", "\\windowsapps\\"];

fn render(idx: &Index, drive: char, terms: &[String]) -> String {
    let (paths, total) = query(idx, drive, terms);
    let mut out = paths.join("\n");
    if !out.is_empty() {
        out.push('\n');
    }
    if total > SHOW {
        out += &format!("... {} more\n", total - SHOW);
    }
    out
}

fn pipe_security(allow: Option<&str>) -> Result<Option<SECURITY_ATTRIBUTES>, String> {
    let Some(sid) = allow else {
        return Ok(None);
    };
    let Some(rest) = sid.strip_prefix("S-1-") else {
        return Err(format!("bad --allow SID: {sid}"));
    };
    // The prefix's "S" is the only letter; the rest must be digits and dashes.
    if rest.is_empty() || !rest.chars().all(|c| c.is_ascii_digit() || c == '-') {
        return Err(format!("bad --allow SID: {sid}"));
    }
    let sddl: Vec<u16> = format!("D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;{sid})")
        .encode_utf16()
        .chain([0])
        .collect();
    let mut sd = ptr::null_mut();
    // SAFETY: sddl is null terminated; sd is a valid output pointer.
    let ok = unsafe {
        ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.as_ptr(),
            1,
            &mut sd,
            ptr::null_mut(),
        )
    };
    if ok == 0 {
        return Err(format!(
            "bad --allow SID (error {})",
            // SAFETY: GetLastError has no preconditions.
            unsafe { GetLastError() }
        ));
    }
    // sd intentionally lives as long as the pipe (i.e. the process).
    Ok(Some(SECURITY_ATTRIBUTES {
        nLength: size_of::<SECURITY_ATTRIBUTES>() as u32,
        lpSecurityDescriptor: sd,
        bInheritHandle: 0,
    }))
}

#[derive(Clone)]
pub struct ServeOptions {
    pub drive: char,
    pub allow: Option<String>,
    pub batch_records: usize,
    pub batch_gap_ms: u64,
    pub snapshot_dir: PathBuf,
    pub metrics_dir: PathBuf,
    pub allow_create_journal: bool,
    pub coordinate_queries: bool,
    /// Pages Input/sec ceiling for the scan guard. A full MFT/USN pass
    /// legitimately faults metadata in at 20k–45k pages/s on this host; the
    /// general 10k default would cancel every scan. Memory/commit/handle/pool
    /// growth limits stay at their conservative defaults.
    pub guard_pages_input_per_s: f64,
}

struct Shared {
    idx: Index,
    jid: u64,
    usn: i64,
    dirty: bool,
}

impl ServeOptions {
    fn snapshot_path(&self) -> PathBuf {
        self.snapshot_dir.join(format!("index-{}.bin", self.drive))
    }
    fn partial_path(&self) -> PathBuf {
        self.snapshot_dir
            .join(format!("index-{}.partial.bin", self.drive))
    }
    fn partial_meta_path(&self) -> PathBuf {
        self.snapshot_dir
            .join(format!("index-{}.partial.usn", self.drive))
    }
    fn pipe_name(&self) -> String {
        if self.coordinate_queries {
            format!("\\\\.\\pipe\\rs-search-{}", self.drive)
        } else {
            format!("\\\\.\\pipe\\rs-search-{}-isolated", self.drive)
        }
    }
}

fn save_snapshot(path: &Path, idx: &Index, jid: u64, usn: i64) -> io::Result<()> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    let tmp = path.with_extension("tmp");
    let mut w = BufWriter::new(File::create(&tmp)?);
    idx.write_to(&mut w, jid, usn)?;
    w.flush()?;
    fs::rename(&tmp, path)
}

fn load_saved(path: &Path, j: &USN_JOURNAL_DATA_V0) -> Option<(Index, i64)> {
    let (idx, jid, usn) = Index::read_from(&fs::read(path).ok()?)?;
    (jid == j.UsnJournalID && usn >= j.FirstUsn && usn <= j.NextUsn).then_some((idx, usn))
}

fn load_partial(path: &Path, meta: &Path, j: &USN_JOURNAL_DATA_V0) -> Option<(Index, u64, i64)> {
    let start_usn: i64 = fs::read_to_string(meta).ok()?.trim().parse().ok()?;
    if start_usn < j.FirstUsn || start_usn > j.NextUsn {
        return None;
    }
    let (idx, jid, cursor) = Index::read_from(&fs::read(path).ok()?)?;
    (jid == j.UsnJournalID && cursor >= 0).then_some((idx, cursor as u64, start_usn))
}

fn save_partial_meta(path: &Path, usn: i64) {
    let _ = fs::write(path, format!("{usn}\n"));
}

/// One batched, resumable `FSCTL_ENUM_USN_DATA` pass. `checkpoint` is called
/// after every `batch_records` and once more when cancellation is observed.
fn scan_batched(
    h: HANDLE,
    mut idx: Index,
    start_cursor: u64,
    batch_records: usize,
    batch_gap: Duration,
    cancel: &Cancellation,
    mut checkpoint: impl FnMut(&Index, u64) -> Result<()>,
) -> Result<(Index, u64)> {
    let mut med = MFT_ENUM_DATA_V0 {
        StartFileReferenceNumber: start_cursor,
        LowUsn: 0,
        HighUsn: i64::MAX,
    };
    let mut buf = vec![0u8; 1 << 20];
    let mut since_checkpoint = 0usize;
    loop {
        if cancel.is_cancelled() {
            checkpoint(&idx, med.StartFileReferenceNumber)?;
            anyhow::bail!("resource guard cancelled the scan");
        }
        let mut n = 0u32;
        // SAFETY: med/buf are valid buffers with the supplied sizes; h is an open volume.
        let ok = unsafe {
            DeviceIoControl(
                h,
                FSCTL_ENUM_USN_DATA,
                &med as *const _ as _,
                size_of::<MFT_ENUM_DATA_V0>() as u32,
                buf.as_mut_ptr() as _,
                buf.len() as u32,
                &mut n,
                ptr::null_mut(),
            )
        };
        if ok == 0 {
            // SAFETY: GetLastError has no preconditions.
            let e = unsafe { GetLastError() };
            if e == ERROR_HANDLE_EOF {
                idx.shrink();
                checkpoint(&idx, med.StartFileReferenceNumber)?;
                return Ok((idx, med.StartFileReferenceNumber));
            }
            anyhow::bail!("FSCTL_ENUM_USN_DATA failed (error {e})");
        }
        let b = &buf[..n as usize];
        if b.len() < 8 {
            anyhow::bail!("short USN reply");
        }
        med.StartFileReferenceNumber = u64::from_le_bytes(b[..8].try_into().unwrap());
        let mut count = 0usize;
        records(b, |frn, parent, _, name| {
            idx.insert(frn, parent, &name);
            count += 1;
        });
        since_checkpoint += count;
        if since_checkpoint >= batch_records {
            checkpoint(&idx, med.StartFileReferenceNumber)?;
            eprintln!(
                "checkpoint: {} entries, cursor {}",
                idx.len(),
                med.StartFileReferenceNumber
            );
            since_checkpoint = 0;
            if !batch_gap.is_zero() {
                thread::sleep(batch_gap);
            }
        }
    }
}

fn guarded_scan(
    opts: &ServeOptions,
    host_cancel: &Cancellation,
) -> Result<(Index, USN_JOURNAL_DATA_V0, i64)> {
    let h = open_volume(opts.drive).map_err(anyhow::Error::msg)?;
    let result = (|| -> Result<(Index, USN_JOURNAL_DATA_V0, i64)> {
        let j = journal(h, opts.allow_create_journal).map_err(anyhow::Error::msg)?;
        let partial = opts.partial_path();
        // A partial index is only resumable together with the journal position
        // from before the original scan started: replaying from there catches
        // every change made while the scan (or its paused gaps) was running.
        let (mut idx, cursor, tail_usn) = match load_partial(&partial, &opts.partial_meta_path(), &j)
        {
            Some((idx, cursor, usn)) => {
                eprintln!(
                    "resuming partial index: {} entries, cursor {cursor}, usn {usn}",
                    idx.len()
                );
                (idx, cursor, usn)
            }
            None => (Index::new(), 0, j.NextUsn),
        };
        save_partial_meta(&opts.partial_meta_path(), tail_usn);
        let cancel = Cancellation::child_of(host_cancel);
        let metrics = opts.metrics_dir.join(format!(
            "rs-guard-{}.jsonl",
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .map_or(0, |d| d.as_secs())
        ));
        let mut budget = crate::policy::Budget::default();
        budget.maximum_pages_input_per_s = opts.guard_pages_input_per_s;
        budget.maximum_disk_busy_percent = 95.0;
        budget.maximum_machine_cpu_percent = 90.0;
        // Checkpoint files are written with BufWriter and land in the file
        // cache; paged pool legitimately grows by a few hundred MiB during a
        // full scan and is reclaimable. The nonpaged/commit/handle limits stay
        // at the conservative defaults.
        budget.maximum_paged_growth_bytes = 768 * 1024 * 1024;
        let recorder = crate::metrics::Recorder::start_guarded(
            &metrics,
            Duration::from_secs(1),
            Some((budget, cancel.clone())),
        )?;
        recorder.phase("rs_preflight")?;
        thread::sleep(Duration::from_secs(3));
        recorder.phase("rs_initial_scan")?;
        let jid = j.UsnJournalID;
        let partial_path = partial.clone();
        let start = Instant::now();
        let scan = scan_batched(
            h,
            std::mem::take(&mut idx),
            cursor,
            opts.batch_records.max(1),
            Duration::from_millis(opts.batch_gap_ms),
            &cancel,
            |idx, cursor| {
                save_snapshot(&partial_path, idx, jid, cursor as i64)
                    .map_err(anyhow::Error::from)
            },
        );
        recorder.phase("rs_cooldown")?;
        thread::sleep(Duration::from_secs(2));
        let _ = recorder.finish();
        let (idx, _cursor) = scan?;
        eprintln!(
            "initial scan complete: {} entries in {:?}",
            idx.len(),
            start.elapsed()
        );
        Ok((idx, j, tail_usn))
    })();
    close_volume(h);
    result
}

fn tail(drive: char, sh: &Mutex<Shared>) -> Result<(), String> {
    let h = open_volume(drive)?;
    let mask = USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_NEW_NAME;
    let mut buf = vec![0u8; 1 << 16];
    let (jid, mut usn) = {
        let g = sh.lock().unwrap();
        (g.jid, g.usn)
    };
    loop {
        let rd = READ_USN_JOURNAL_DATA_V0 {
            StartUsn: usn,
            ReasonMask: mask,
            ReturnOnlyOnClose: 0,
            Timeout: 250,
            BytesToWaitFor: 1,
            UsnJournalID: jid,
        };
        let mut n = 0u32;
        // SAFETY: rd/buf are valid buffers; h is an open volume.
        let ok = unsafe {
            DeviceIoControl(
                h,
                FSCTL_READ_USN_JOURNAL,
                &rd as *const _ as _,
                size_of::<READ_USN_JOURNAL_DATA_V0>() as u32,
                buf.as_mut_ptr() as _,
                buf.len() as u32,
                &mut n,
                ptr::null_mut(),
            )
        };
        if ok == 0 {
            let e = unsafe { GetLastError() };
            close_volume(h);
            return Err(format!("journal read failed (error {e})"));
        }
        let b = &buf[..n as usize];
        if b.len() < 8 {
            close_volume(h);
            return Err("short journal reply".into());
        }
        usn = i64::from_le_bytes(b[..8].try_into().unwrap());
        let mut g = sh.lock().unwrap();
        if b.len() > 8 {
            records(b, |frn, parent, reason, name| {
                if reason & USN_REASON_FILE_DELETE != 0 {
                    g.idx.remove(frn);
                } else {
                    g.idx.insert(frn, parent, &name);
                }
            });
            g.dirty = true;
        }
        g.usn = usn;
    }
}

fn save_loop(opts: ServeOptions, sh: Arc<Mutex<Shared>>) {
    loop {
        thread::sleep(Duration::from_secs(600));
        let mut g = sh.lock().unwrap();
        if !g.dirty {
            continue;
        }
        match save_snapshot(&opts.snapshot_path(), &g.idx, g.jid, g.usn) {
            Ok(()) => g.dirty = false,
            Err(e) => eprintln!("cannot save index: {e}"),
        }
    }
}

fn maintain(opts: ServeOptions, sh: Arc<Mutex<Shared>>, host_cancel: Cancellation) {
    loop {
        if let Err(e) = tail(opts.drive, &sh) {
            eprintln!("{e}; starting controlled rebuild");
            loop {
                if host_cancel.is_cancelled() {
                    return;
                }
                match guarded_scan(&opts, &host_cancel) {
                    Ok((idx, j, tail_usn)) => {
                        if let Err(e) = save_snapshot(&opts.snapshot_path(), &idx, j.UsnJournalID, tail_usn) {
                            eprintln!("cannot publish rebuilt index: {e}");
                        }
                        *sh.lock().unwrap() = Shared {
                            idx,
                            jid: j.UsnJournalID,
                            usn: tail_usn,
                            dirty: false,
                        };
                        let _ = fs::remove_file(opts.partial_path());
                        let _ = fs::remove_file(opts.partial_meta_path());
                        eprintln!("index rebuilt");
                        break;
                    }
                    Err(e) => {
                        eprintln!("rebuild paused: {e}; retrying in 60s");
                        thread::sleep(Duration::from_secs(60));
                    }
                }
            }
        }
    }
}

fn serve_pipe(opts: ServeOptions, sh: Arc<Mutex<Shared>>) -> Result<(), String> {
    let sa = pipe_security(opts.allow.as_deref())?;
    let name: Vec<u16> = opts.pipe_name().encode_utf16().chain([0]).collect();
    // SAFETY: name is null terminated; sa (if any) is a valid SECURITY_ATTRIBUTES.
    let pipe = unsafe {
        CreateNamedPipeW(
            name.as_ptr(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_WAIT,
            1,
            1 << 16,
            1 << 16,
            0,
            sa.as_ref().map_or(ptr::null(), |s| s as *const _),
        )
    };
    if pipe == INVALID_HANDLE_VALUE {
        return Err(format!(
            "cannot create pipe (error {}); is a server already running?",
            // SAFETY: GetLastError has no preconditions.
            unsafe { GetLastError() }
        ));
    }
    loop {
        // SAFETY: pipe is an unconnected, valid server end.
        let ok = unsafe { ConnectNamedPipe(pipe, ptr::null_mut()) };
        // SAFETY: GetLastError has no preconditions.
        if ok != 0 || unsafe { GetLastError() } == ERROR_PIPE_CONNECTED {
            // ManuallyDrop: the handle is reused for the next client.
            // SAFETY: pipe is a valid handle owned by this loop.
            let mut f = ManuallyDrop::new(unsafe { File::from_raw_handle(pipe as _) });
            let mut buf = [0u8; 4096];
            if let Ok(n) = f.read(&mut buf) {
                let terms: Vec<String> = String::from_utf8_lossy(&buf[..n])
                    .split_whitespace()
                    .map(|t| t.to_lowercase())
                    .collect();
                if !terms.is_empty() {
                    let guard = sh.lock().unwrap();
                    let out = render(&guard.idx, opts.drive, &terms);
                    drop(guard);
                    let _ = f.write_all(out.as_bytes());
                    let _ = f.sync_all();
                }
            }
        }
        // SAFETY: pipe is a valid connected server end.
        unsafe { DisconnectNamedPipe(pipe) };
    }
}

/// `flowtary-indexer serve-rs --drive C --allow S-1-5-...`
pub fn serve_cli(args: &[String]) -> Result<()> {
    let get = |name: &str, default: &str| {
        args.iter()
            .position(|a| a == name)
            .and_then(|i| args.get(i + 1))
            .cloned()
            .unwrap_or_else(|| default.to_string())
    };
    let drive = get("--drive", "C")
        .chars()
        .next()
        .unwrap_or('C')
        .to_ascii_uppercase();
    let allow = args
        .iter()
        .position(|a| a == "--allow")
        .and_then(|i| args.get(i + 1))
        .cloned();
    let batch_records: usize = get("--batch-records", "200000").parse().context("--batch-records")?;
    let batch_gap_ms: u64 = get("--batch-gap-ms", "100").parse().context("--batch-gap-ms")?;
    anyhow::ensure!((10_000..=1_000_000).contains(&batch_records), "--batch-records must be 10000..1000000");
    anyhow::ensure!(batch_gap_ms <= 10_000, "--batch-gap-ms must be <= 10000");
    let guard_pages_input_per_s: f64 = get("--guard-pages-input", "100000")
        .parse()
        .context("--guard-pages-input")?;
    anyhow::ensure!(
        (1_000.0..=10_000_000.0).contains(&guard_pages_input_per_s),
        "--guard-pages-input must be 1000..10000000"
    );
    let install_dir = std::env::current_exe()
        .context("current_exe")?
        .parent()
        .context("exe directory")?
        .to_path_buf();
    let snapshot_dir = args
        .iter()
        .position(|a| a == "--snapshot-dir")
        .and_then(|i| args.get(i + 1))
        .map(PathBuf::from)
        .unwrap_or_else(|| {
            std::env::var_os("LOCALAPPDATA")
                .map(PathBuf::from)
                .unwrap_or_else(|| install_dir.clone())
                .join("rs-search")
        });
    let metrics_dir = args
        .iter()
        .position(|a| a == "--metrics-dir")
        .and_then(|i| args.get(i + 1))
        .map(PathBuf::from)
        .unwrap_or_else(|| install_dir.join("rs-metrics"));
    let opts = ServeOptions {
        drive,
        allow,
        batch_records,
        batch_gap_ms,
        snapshot_dir,
        metrics_dir,
        allow_create_journal: args.iter().any(|a| a == "--allow-create-journal"),
        coordinate_queries: !args.iter().any(|a| a == "--isolated-pipe"),
        guard_pages_input_per_s,
    };

    // The boot task has no console: send diagnostics to an admin-only log.
    let log_path = args
        .iter()
        .position(|a| a == "--log")
        .and_then(|i| args.get(i + 1))
        .map(PathBuf::from)
        .unwrap_or_else(|| install_dir.join(format!("serve-rs-{}.log", opts.drive)));
    if let Ok(f) = fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(&log_path)
    {
        use std::os::windows::io::IntoRawHandle;
        use windows_sys::Win32::System::Console::{SetStdHandle, STD_ERROR_HANDLE};
        // SAFETY: f owns a valid file handle; SetStdHandle takes ownership of it.
        unsafe { SetStdHandle(STD_ERROR_HANDLE, f.into_raw_handle() as _) };
    }
    eprintln!("serve-rs start: drive={} pipe={}", opts.drive, opts.pipe_name());

    let host_cancel = Cancellation::default();
    let scan_only = args.iter().any(|a| a == "--scan-only");
    let (idx, jid, tail_usn) = {
        let h = open_volume(opts.drive).map_err(anyhow::Error::msg)?;
        let j = journal(h, opts.allow_create_journal).map_err(anyhow::Error::msg)?;
        close_volume(h);
        match load_saved(&opts.snapshot_path(), &j) {
            Some((saved, usn)) => {
                eprintln!("loaded saved index: {} entries, usn {usn}", saved.len());
                (saved, j.UsnJournalID, usn)
            }
            None => loop {
                match guarded_scan(&opts, &host_cancel) {
                    Ok((scanned, jj, usn)) => break (scanned, jj.UsnJournalID, usn),
                    Err(e) if scan_only => return Err(e),
                    Err(e) => {
                        eprintln!("initial scan paused: {e}; retrying in 60s");
                        thread::sleep(Duration::from_secs(60));
                    }
                }
            },
        }
    };
    // tail_usn was captured before the scan (or restored with the partial), so
    // the journal replay covers every change made while scanning.
    save_snapshot(&opts.snapshot_path(), &idx, jid, tail_usn).map_err(anyhow::Error::from)?;
    let _ = fs::remove_file(opts.partial_path());
    let _ = fs::remove_file(opts.partial_meta_path());
    if scan_only {
        println!(
            "{}",
            serde_json::json!({
                "entries": idx.len(),
                "journal_id": jid,
                "tail_usn": tail_usn,
                "snapshot": opts.snapshot_path(),
            })
        );
        return Ok(());
    }
    let sh = Arc::new(Mutex::new(Shared {
        idx,
        jid,
        usn: tail_usn,
        dirty: false,
    }));
    let m = sh.clone();
    let mo = opts.clone();
    thread::spawn(move || maintain(mo, m, Cancellation::default()));
    let s = sh.clone();
    let so = opts.clone();
    thread::spawn(move || save_loop(so, s));
    serve_pipe(opts, sh).map_err(anyhow::Error::msg)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> Index {
        let mut idx = Index::new();
        idx.insert(5, 0, "Users");
        idx.insert(6, 5, "Docs");
        idx.insert(7, 6, "Report Final.TXT");
        idx.insert(8, 6, "report");
        idx
    }

    #[test]
    fn snapshot_roundtrip_and_query() {
        let idx = sample();
        let mut b = Vec::new();
        idx.write_to(&mut b, 42, 1000).unwrap();
        let (back, jid, usn) = Index::read_from(&b).unwrap();
        assert_eq!((jid, usn), (42, 1000));
        assert_eq!(full_path(&back, 'C', 7), "C:\\Users\\Docs\\Report Final.TXT");
        assert_eq!(query(&back, 'C', &["report".into()]).1, 2);
    }

    #[test]
    fn corrupt_snapshot_is_rejected() {
        let good = {
            let mut b = Vec::new();
            sample().write_to(&mut b, 1, 2).unwrap();
            b
        };
        assert!(Index::read_from(&good[..good.len() - 1]).is_none());
        let mut bad = good.clone();
        bad[0] ^= 0xff;
        assert!(Index::read_from(&bad).is_none());
    }
}
