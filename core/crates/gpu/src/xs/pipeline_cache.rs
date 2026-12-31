//! The compiled-pipeline cache: each host pipeline's compiled form, as the driver hands it out (`GetCachedBlob`),
//! kept in a folder on the PC under a digest of everything its description holds (each stage's DXIL and the rest of
//! the description, the pointers in it left out) and the adapter and driver it was compiled by, so the next launch gives it back to the driver (`CachedPSO`) instead
//! of having it compile the pipeline again. One file per pipeline, written once beside it and renamed into place, so a
//! run that is stopped part way keeps every pipeline it finished. A file that doesn't read back, or whose digest doesn't
//! match its bytes, is a miss; a blob the driver turns down anyway is compiled again and kept
//! over the old one; a file that can't be written is counted, never an error. A pipeline the driver gave up compiling
//! (`E_OUTOFMEMORY`) is kept the same way, as a refusal, so it isn't compiled again on this adapter and driver: NVIDIA's
//! compiler keeps much of the memory such a compile used. The driver's own caches are its own: this one lives in the
//! run's sandbox. Plain Rust.

use std::path::PathBuf;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU32, AtomicU64, Ordering};

use xsemu_shader::dxil::md5::md5;

const MAGIC: &[u8; 4] = b"XSC1";
const REFUSED: &[u8; 4] = b"XSR1";

pub struct Stats {
    /// Compiled pipelines read back, given to the driver and taken; given and turned down; and none kept.
    pub taken: AtomicU64,
    pub turned_down: AtomicU64,
    pub missing: AtomicU64,
    /// Compiled pipelines kept on the PC, and ones that couldn't be.
    pub kept: AtomicU64,
    pub unwritten: AtomicU64,
    /// The HRESULT the driver last turned a compiled pipeline down with.
    pub turned_down_with: AtomicU32,
    /// Pipelines the driver gave up compiling, kept as refusals; and compiles a kept refusal answered.
    pub refusals_kept: AtomicU64,
    pub refusals_taken: AtomicU64,
}

pub static STATS: Stats = Stats {
    taken: AtomicU64::new(0),
    turned_down: AtomicU64::new(0),
    missing: AtomicU64::new(0),
    kept: AtomicU64::new(0),
    unwritten: AtomicU64::new(0),
    turned_down_with: AtomicU32::new(0),
    refusals_kept: AtomicU64::new(0),
    refusals_taken: AtomicU64::new(0),
};

static FOLDER: Mutex<Option<PathBuf>> = Mutex::new(None);
/// The adapter and driver the kept forms are for, which every key holds.
static HOST: Mutex<Vec<u8>> = Mutex::new(Vec::new());

/// Keeps compiled pipelines in `folder` from now on (made if missing), or stops with `None`; `host` names the adapter
/// and driver (`Gpu::driver_identity`), so another one's forms are never looked up.
pub fn set_folder(folder: Option<PathBuf>, host: &[u8]) -> std::io::Result<()> {
    if let Some(f) = &folder {
        std::fs::create_dir_all(f)?;
    }
    *HOST.lock().unwrap_or_else(|e| e.into_inner()) = host.to_vec();
    *FOLDER.lock().unwrap_or_else(|e| e.into_inner()) = folder;
    Ok(())
}

/// Whether compiled pipelines are kept.
pub fn enabled() -> bool {
    FOLDER.lock().unwrap_or_else(|e| e.into_inner()).is_some()
}

/// The key of a pipeline whose description is made of `parts`, on the adapter and driver `set_folder` was given.
pub fn key(parts: &[&[u8]]) -> [u8; 16] {
    let host = HOST.lock().unwrap_or_else(|e| e.into_inner()).clone();
    let mut data = Vec::with_capacity(host.len() + parts.iter().map(|p| p.len() + 8).sum::<usize>());
    for p in std::iter::once(&host[..]).chain(parts.iter().copied()) {
        data.extend_from_slice(&(p.len() as u64).to_le_bytes());
        data.extend_from_slice(p);
    }
    md5(&data)
}

fn path(key: &[u8; 16]) -> Option<PathBuf> {
    named(key, "xpc")
}

fn refusal_path(key: &[u8; 16]) -> Option<PathBuf> {
    named(key, "xpr")
}

fn named(key: &[u8; 16], extension: &str) -> Option<PathBuf> {
    let folder = FOLDER.lock().unwrap_or_else(|e| e.into_inner()).clone()?;
    Some(folder.join(format!("{}.{extension}", key.iter().map(|b| format!("{b:02x}")).collect::<String>())))
}

fn encode(blob: &[u8]) -> Vec<u8> {
    let mut out = MAGIC.to_vec();
    out.extend_from_slice(&(blob.len() as u64).to_le_bytes());
    out.extend_from_slice(blob);
    out.extend_from_slice(&md5(blob));
    out
}

fn decode(file: &[u8]) -> Option<Vec<u8>> {
    let rest = file.strip_prefix(MAGIC)?;
    let (len, rest) = rest.split_first_chunk::<8>()?;
    let len = usize::try_from(u64::from_le_bytes(*len)).ok()?;
    if rest.len() != len.checked_add(16)? {
        return None;
    }
    let (blob, digest) = rest.split_at(len);
    (md5(blob) == digest).then(|| blob.to_vec())
}

/// The compiled pipeline kept under `key`, if pipelines are kept and that one reads back whole.
pub fn load(key: &[u8; 16]) -> Option<Vec<u8>> {
    let path = path(key)?;
    let blob = std::fs::read(path).ok().and_then(|f| decode(&f));
    if blob.is_none() {
        STATS.missing.fetch_add(1, Ordering::Relaxed);
    }
    blob
}

/// Whether a compiled pipeline is kept under `key`, whole, without counting a miss.
pub fn has(key: &[u8; 16]) -> bool {
    path(key).and_then(|p| std::fs::read(p).ok()).is_some_and(|f| decode(&f).is_some())
}

/// Keeps `blob` under `key`, if pipelines are kept.
pub fn store(key: &[u8; 16], blob: &[u8]) {
    let Some(path) = path(key) else { return };
    let counter = if write(&path, &encode(blob)) { &STATS.kept } else { &STATS.unwritten };
    counter.fetch_add(1, Ordering::Relaxed);
}

/// Whether the driver gave up compiling the pipeline under `key` before, on this adapter and driver.
pub fn refused(key: &[u8; 16]) -> bool {
    refusal_path(key).and_then(|p| std::fs::read(p).ok()).is_some_and(|f| f == REFUSED)
}

/// Keeps that the driver gave up compiling the pipeline under `key`, if pipelines are kept.
pub fn store_refusal(key: &[u8; 16]) {
    let Some(path) = refusal_path(key) else { return };
    let counter = if write(&path, REFUSED) { &STATS.refusals_kept } else { &STATS.unwritten };
    counter.fetch_add(1, Ordering::Relaxed);
}

/// The kept pipelines a warm-up gave the driver under one executable name (`CachedPSO`), by key, which names the adapter
/// and driver: NVIDIA's driver keeps what it makes of a compiled form in a cache of its own for each executable name, so
/// a read-back counts only under the name it ran under. One file in the cache's folder for each name, its keys appended
/// 16 bytes at a time; a torn last key is cut off as the file is read, so the keys after it line up.
pub struct ReadBacks {
    keys: Mutex<std::collections::HashSet<[u8; 16]>>,
    file: Option<PathBuf>,
}

impl ReadBacks {
    /// The keys read back under `name` (compared in lower case), from the folder pipelines are kept in; none, and none
    /// kept, while pipelines aren't.
    pub fn under(name: &str) -> ReadBacks {
        let name = name.to_lowercase();
        let file = FOLDER
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .clone()
            .map(|f| f.join(format!("read-back-{}.xrb", md5(name.as_bytes()).iter().map(|b| format!("{b:02x}")).collect::<String>())));
        let bytes = file.as_ref().and_then(|f| std::fs::read(f).ok()).unwrap_or_default();
        let (whole, torn) = bytes.as_chunks::<16>();
        if !torn.is_empty()
            && let Some(f) = &file
            && std::fs::write(f, whole.as_flattened()).is_err()
        {
            STATS.unwritten.fetch_add(1, Ordering::Relaxed);
        }
        ReadBacks { keys: Mutex::new(whole.iter().copied().collect()), file }
    }

    pub fn has(&self, key: &[u8; 16]) -> bool {
        self.keys.lock().unwrap_or_else(|e| e.into_inner()).contains(key)
    }

    /// Adds `key`, kept for the warm-ups after when pipelines are kept.
    pub fn mark(&self, key: &[u8; 16]) {
        use std::io::Write;
        let mut keys = self.keys.lock().unwrap_or_else(|e| e.into_inner());
        if !keys.insert(*key) {
            return;
        }
        if let Some(f) = &self.file {
            let appended = std::fs::OpenOptions::new().create(true).append(true).open(f).and_then(|mut f| f.write_all(key));
            if appended.is_err() {
                STATS.unwritten.fetch_add(1, Ordering::Relaxed);
            }
        }
    }
}

/// Writes `bytes` beside `path` and renames them into place; false if either fails.
fn write(path: &std::path::Path, bytes: &[u8]) -> bool {
    static WRITES: AtomicU64 = AtomicU64::new(0);
    let tmp = path.with_extension(format!("{}-{}.tmp", std::process::id(), WRITES.fetch_add(1, Ordering::Relaxed)));
    let written = std::fs::write(&tmp, bytes).and_then(|()| std::fs::rename(&tmp, path));
    if written.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    written.is_ok()
}

/// What the cache did, or that it keeps nothing on the PC.
pub fn describe() -> String {
    if FOLDER.lock().unwrap_or_else(|e| e.into_inner()).is_none() {
        return "off".into();
    }
    let get = |n: &AtomicU64| n.load(Ordering::Relaxed);
    let s = &STATS;
    format!(
        "{} read back and taken, {} turned down by the driver{}, {} not kept; {} kept, {} not written; {} refusals kept, {} compiles a kept refusal answered",
        get(&s.taken),
        get(&s.turned_down),
        match s.turned_down_with.load(Ordering::Relaxed) {
            0 => String::new(),
            hr => format!(" (last {hr:#010x})"),
        },
        get(&s.missing),
        get(&s.kept),
        get(&s.unwritten),
        get(&s.refusals_kept),
        get(&s.refusals_taken)
    )
}

/// The folder and the host are the process's: tests that set or read them take turns, the compile lever too.
#[cfg(test)]
pub(super) static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_kept_blob_reads_back_and_a_torn_or_altered_one_is_a_miss() {
        let file = encode(b"compiled");
        assert_eq!(decode(&file).as_deref(), Some(&b"compiled"[..]));
        assert_eq!(decode(&file[..file.len() - 1]), None);
        let mut altered = file.clone();
        altered[13] ^= 1;
        assert_eq!(decode(&altered), None);
        assert_eq!(decode(b"XSC0"), None);
    }

    #[test]
    fn keys_tell_apart_parts_that_join_to_the_same_bytes() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        assert_ne!(key(&[b"ab", b"c"]), key(&[b"a", b"bc"]));
        assert_eq!(key(&[b"ab", b"c"]), key(&[b"ab", b"c"]));
    }

    /// Keys read back under a name are found again under that name, in any case, and not under another; a torn last key
    /// is left out.
    #[test]
    fn read_backs_are_kept_per_executable_name() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        let dir = std::env::temp_dir().join(format!("xsemu-read-back-test-{}", std::process::id()));
        set_folder(Some(dir.clone()), b"adapter, driver 1").unwrap();
        let (a, b) = (key(&[b"a"]), key(&[b"b"]));
        let here = ReadBacks::under("xsemu-core.exe");
        here.mark(&a);
        here.mark(&a);
        assert!(here.has(&a) && !here.has(&b));
        let again = ReadBacks::under("XSEmu-Core.EXE");
        assert!(again.has(&a) && !again.has(&b), "read back from the folder, the name in any case");
        assert!(!ReadBacks::under("xsemu-core-2.exe").has(&a), "another name's driver cache holds none of it");
        let file =
            std::fs::read_dir(&dir).unwrap().filter_map(|e| e.ok()).map(|e| e.path()).find(|p| p.extension().is_some_and(|x| x == "xrb"));
        let file = file.unwrap();
        assert_eq!(std::fs::metadata(&file).unwrap().len(), 16, "a key marked twice is kept once");
        std::fs::write(&file, [&a[..], &b[..7]].concat()).unwrap();
        let torn = ReadBacks::under("xsemu-core.exe");
        assert!(torn.has(&a) && !torn.has(&b));
        torn.mark(&b);
        let after = ReadBacks::under("xsemu-core.exe");
        assert!(after.has(&a) && after.has(&b), "a key marked after a torn one reads back whole");
        set_folder(None, &[]).unwrap();
        let off = ReadBacks::under("xsemu-core.exe");
        off.mark(&b);
        assert!(off.has(&b), "kept in memory while pipelines aren't kept");
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_stored_blob_loads_from_the_folder() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        let dir = std::env::temp_dir().join(format!("xsemu-pipeline-cache-test-{}", std::process::id()));
        set_folder(Some(dir.clone()), b"adapter, driver 1").unwrap();
        let k = key(&[b"pipeline"]);
        store(&k, b"blob");
        assert_eq!(load(&k).as_deref(), Some(&b"blob"[..]));
        assert_eq!(load(&key(&[b"other"])), None);
        assert!(has(&k) && !has(&key(&[b"other"])));
        assert!(!refused(&k), "a kept form is no refusal");
        store_refusal(&key(&[b"other"]));
        assert!(refused(&key(&[b"other"])) && !has(&key(&[b"other"])), "a refusal is no kept form");
        set_folder(Some(dir.clone()), b"adapter, driver 2").unwrap();
        assert_ne!(key(&[b"pipeline"]), k, "another driver's forms are under other keys");
        assert!(!refused(&key(&[b"other"])), "another driver's refusals are under other keys");
        set_folder(None, &[]).unwrap();
        assert_eq!(load(&k), None);
        std::fs::remove_dir_all(dir).unwrap();
    }
}
