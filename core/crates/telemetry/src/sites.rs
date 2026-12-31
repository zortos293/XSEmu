//! Memory by the place in the code that charged it (`telemetry.memory_sites`, off by default): each [`owner_scope`]
//! and [`charge`] call site, with its owner and domain, gets a small index, every heap block carries the index of the
//! scope it was allocated under beside its owner, and the bytes and blocks alive are kept per index. Off, no scope
//! or charge takes an index and nothing is counted.
//!
//! [`owner_scope`]: crate::alloc::owner_scope
//! [`charge`]: crate::ledger::charge

use std::collections::HashMap;
use std::panic::Location;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};

use crate::owner::{Domain, Owner};

/// Indices a run can hand out; index 0 is "no site" and the last stands for every site past the others.
const SITES: usize = 256;

static ON: AtomicBool = AtomicBool::new(false);
static BYTES: [AtomicI64; SITES] = [const { AtomicI64::new(0) }; SITES];
static BLOCKS: [AtomicI64; SITES] = [const { AtomicI64::new(0) }; SITES];

type Key = (usize, u8, u8);

struct Table {
    index: HashMap<Key, u8>,
    places: Vec<(&'static Location<'static>, Owner, Domain)>,
}

static TABLE: Mutex<Option<Table>> = Mutex::new(None);

/// Counts memory by site from now on, or stops taking new indices.
pub fn set_on(on: bool) {
    ON.store(on, Ordering::Relaxed);
}

pub fn is_on() -> bool {
    ON.load(Ordering::Relaxed)
}

/// The index of `at` charging `owner` in `domain`, or 0 while counting is off.
pub(crate) fn site(at: &'static Location<'static>, owner: Owner, domain: Domain) -> u8 {
    if !is_on() {
        return 0;
    }
    let key = (std::ptr::from_ref(at) as usize, owner as u8, domain as u8);
    let mut table = TABLE.lock().unwrap_or_else(|e| e.into_inner());
    let table = table.get_or_insert_with(|| Table { index: HashMap::new(), places: Vec::new() });
    if let Some(&i) = table.index.get(&key) {
        return i;
    }
    if table.places.len() >= SITES - 2 {
        return (SITES - 1) as u8;
    }
    table.places.push((at, owner, domain));
    let i = table.places.len() as u8;
    table.index.insert(key, i);
    i
}

/// Adds `bytes` (negative to take them back) and `blocks` to site `index`; nothing for index 0.
pub(crate) fn add(index: u8, bytes: i64, blocks: i64) {
    if index != 0 {
        BYTES[index as usize].fetch_add(bytes, Ordering::Relaxed);
        BLOCKS[index as usize].fetch_add(blocks, Ordering::Relaxed);
    }
}

/// The sites holding the most memory now, biggest first, at most `n`: each named by its owner, domain and place (the
/// sites past the table's room together, of any owner, as "other sites"), with the bytes and blocks alive.
pub fn top(n: usize) -> Vec<(String, u64, u64)> {
    let table = TABLE.lock().unwrap_or_else(|e| e.into_inner());
    let Some(table) = table.as_ref() else { return Vec::new() };
    let mut rows: Vec<_> = table
        .places
        .iter()
        .enumerate()
        .map(|(k, (at, owner, domain))| {
            let i = k + 1;
            let file = at.file().replace('\\', "/");
            let file = file.rfind("crates/").map_or(file.as_str(), |p| &file[p + "crates/".len()..]).to_owned();
            let named = format!("{} {} {file}:{}", owner.label(), domain.label(), at.line());
            (named, BYTES[i].load(Ordering::Relaxed).max(0) as u64, BLOCKS[i].load(Ordering::Relaxed).max(0) as u64)
        })
        .chain((table.places.len() >= SITES - 2).then(|| {
            let i = SITES - 1;
            ("other sites".to_owned(), BYTES[i].load(Ordering::Relaxed).max(0) as u64, BLOCKS[i].load(Ordering::Relaxed).max(0) as u64)
        }))
        .filter(|r| r.1 > 0)
        .collect();
    rows.sort_by_key(|r| std::cmp::Reverse(r.1));
    rows.truncate(n);
    rows
}

/// The sites holding the most memory as a log line, while counting is on.
pub fn line() -> Option<String> {
    if !is_on() {
        return None;
    }
    const MB: f64 = 1024.0 * 1024.0;
    let rows: Vec<String> = top(24)
        .into_iter()
        .map(|(named, bytes, blocks)| {
            let blocks = if blocks > 0 { format!(" in {blocks} blocks") } else { String::new() };
            format!("{named} {:.1} MB{blocks}", bytes as f64 / MB)
        })
        .collect();
    Some(format!("memory sites: {}", if rows.is_empty() { "none holds any".to_owned() } else { rows.join(", ") }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::alloc::{TaggedAlloc, owner_scope};
    use crate::ledger::charge;
    use std::alloc::{GlobalAlloc, Layout, System};

    static A: TaggedAlloc<System> = TaggedAlloc::new(System);

    fn held(at: &str) -> Option<(u64, u64)> {
        top(SITES).into_iter().find(|r| r.0 == at).map(|r| (r.1, r.2))
    }

    #[test]
    fn heap_blocks_and_charges_are_counted_at_the_place_that_charged_them_while_on() {
        let layout = Layout::from_size_align(1000, 8).unwrap();
        let off = {
            let _scope = owner_scope(Owner::Overlay);
            // SAFETY: non-zero layout.
            unsafe { A.alloc(layout) }
        };
        set_on(true);
        let scoped = line!() + 2;
        let p = {
            let _scope = owner_scope(Owner::Overlay);
            // SAFETY: non-zero layout.
            unsafe { A.alloc(layout) }
        };
        let here = format!("overlay RAM telemetry/src/sites.rs:{scoped}");
        assert_eq!(held(&here), Some((1000, 1)));
        let charged = line!() + 1;
        let mut c = charge(Owner::Overlay, Domain::Vram, 4096);
        let there = format!("overlay VRAM telemetry/src/sites.rs:{charged}");
        assert_eq!(held(&there), Some((4096, 0)));
        c.resize(1024);
        assert_eq!(held(&there), Some((1024, 0)));
        drop(c);
        assert_eq!(held(&there), None);
        // SAFETY: from A.alloc with this layout; the block allocated before counting began carries no site.
        unsafe {
            let p = A.realloc(p, layout, 3000);
            assert_eq!(held(&here), Some((3000, 1)));
            A.dealloc(p, Layout::from_size_align(3000, 8).unwrap());
            A.dealloc(off, layout);
        }
        assert_eq!(held(&here), None);
        assert!(line().is_some_and(|l| l.starts_with("memory sites: ")));
        set_on(false);
        assert_eq!(line(), None);
    }
}
