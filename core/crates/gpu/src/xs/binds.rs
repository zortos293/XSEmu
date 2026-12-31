//! `gpu.binds_diag` (diagnostics, off by default): which dispatches reach a watched buffer through their root
//! arguments, and whether each one ran or was dropped and why, so a run shows which pass that should drain or reset
//! a buffer never reaches the GPU. A call reaches a buffer when a root address lies in it (the live buffer holding
//! the address; a root address in no live buffer reaches none), or when a V# over it sits in the readable part of the first [`SCANNED`] bytes at an address its root arguments name: a table, a root address, or a root constant
//! or pair of constants read as one (user data the program loads descriptors through). The setting is the buffer's
//! title GPU address, or, below 2^32, the first 32 bits of a program's id (as `gpu.time_calls` and frame.txt show it):
//! the buffers that program's calls reach are then watched from its first call on. Each program and outcome is logged
//! the first time and then each time its count doubles. Plain Rust but for reading the title memory scanned
//! ([`super::list`]).

use std::collections::BTreeMap;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};

use xsemu_telemetry::Owner;
use xsemu_telemetry::alloc::owner_scope;

use super::binder::Arg;
use super::call_times::Program;
use crate::formats::descriptors::BufferDescriptor;

/// The bytes read at each address a call's root arguments name.
pub const SCANNED: usize = 0x800;
/// The most buffers a program's calls make watched.
const WATCHED_MAX: usize = 64;

static SETTING: AtomicU64 = AtomicU64::new(0);
static STATE: Mutex<State> = Mutex::new(State { watched: Vec::new(), seen: BTreeMap::new() });

struct State {
    /// The watched buffers: (start, end).
    watched: Vec<(u64, u64)>,
    /// Calls seen by first program and outcome.
    seen: BTreeMap<(u64, String), u64>,
}

/// Takes `gpu.binds_diag`: 0 off, below 2^32 a program id's first 32 bits, else a title GPU address.
pub fn set(setting: u64) {
    SETTING.store(setting, Ordering::Relaxed);
    let mut s = STATE.lock().unwrap_or_else(|e| e.into_inner());
    s.watched = if setting >= 1 << 32 { vec![(setting, setting + 1)] } else { Vec::new() };
    s.seen.clear();
}

pub fn on() -> bool {
    SETTING.load(Ordering::Relaxed) != 0
}

/// The title addresses `args` name that a scan reads from: tables, root addresses, and each root constant and each
/// pair of constants read as an address, keeping those that could be one.
pub fn pointers(args: &[Arg]) -> Vec<u64> {
    let mut out = Vec::new();
    for a in args {
        match a {
            Arg::Address(x) | Arg::Table(x) => out.push(*x),
            Arg::Constants(c) => {
                out.extend(c.iter().map(|&d| u64::from(d)));
                out.extend(c.windows(2).map(|p| u64::from(p[0]) | u64::from(p[1]) << 32));
            }
            Arg::Unset => {}
        }
    }
    out.retain(|&p| p >= 0x1_0000 && p & 3 == 0 && p < 1 << 48);
    out.sort_unstable();
    out.dedup();
    out
}

/// The root addresses in `args`, which reach the buffer they lie in themselves.
pub fn addresses(args: &[Arg]) -> Vec<u64> {
    args.iter().filter_map(|a| if let Arg::Address(x) = a { Some(*x) } else { None }).collect()
}

/// The plausible V#s in `words`, read at `at`, 16 bytes apart: where each sits, and the buffer's start and end.
pub fn buffers_in(at: u64, words: &[u32]) -> Vec<(u64, u64, u64)> {
    let (chunks, _) = words.as_chunks::<4>();
    chunks
        .iter()
        .enumerate()
        .filter_map(|(k, v)| BufferDescriptor::plausible(v).map(|b| (at + 16 * k as u64, b.address, b.address + b.size())))
        .collect()
}

/// A call of `kind` (a dispatch) running `programs`, reaching `buffers` through V#s (where each sits, the buffer's start
/// and end) and `direct` through root addresses (each address, and the start and end of the buffer holding it), with the outcome `dropped` (`None` for a call that ran): logs it if it reaches a watched
/// buffer, after making the buffers of the program the setting names watched.
pub fn note(kind: &str, programs: &[Program], buffers: &[(u64, u64, u64)], direct: &[(u64, u64, u64)], dropped: Option<&str>) {
    let setting = SETTING.load(Ordering::Relaxed);
    if setting == 0 {
        return;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    let mut s = STATE.lock().unwrap_or_else(|e| e.into_inner());
    if setting < 1 << 32 && programs.iter().any(|p| p.id >> 32 == setting) {
        for &(_, start, end) in buffers.iter().chain(direct) {
            if s.watched.len() < WATCHED_MAX && !s.watched.contains(&(start, end)) {
                s.watched.push((start, end));
                eprintln!("xsemu-core: gpu.binds_diag: watching {start:#x}..{end:#x}, which {} reaches", names(programs));
            }
        }
    }
    let overlaps = |start: u64, end: u64| s.watched.iter().any(|&(lo, hi)| start < hi && lo < end);
    let reach: Vec<String> = buffers
        .iter()
        .filter(|&&(_, start, end)| overlaps(start, end))
        .map(|&(at, start, end)| format!("V# at {at:#x} over {start:#x}..{end:#x}"))
        .chain(
            direct
                .iter()
                .filter(|&&(_, start, end)| overlaps(start, end))
                .map(|&(a, start, end)| format!("root address {a:#x} in {start:#x}..{end:#x}")),
        )
        .collect();
    if reach.is_empty() {
        return;
    }
    let outcome = dropped.map_or_else(|| "ran".to_string(), |why| format!("dropped: {}", why.split(':').next().unwrap_or(why)));
    let first = programs.first().map_or(0, |p| p.id);
    let n = s.seen.entry((first, outcome.clone())).or_insert(0);
    *n += 1;
    if n.is_power_of_two() {
        let detail = dropped.map_or_else(String::new, |why| format!(" ({why})"));
        eprintln!("xsemu-core: gpu.binds_diag: {kind} {} reaching {}: {outcome}{detail}, {n} so far", names(programs), reach.join(", "));
    }
}

fn names(programs: &[Program]) -> String {
    programs.iter().map(|p| format!("{:016x}/{}", p.id, p.dwords)).collect::<Vec<_>>().join("+")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pointers_are_tables_root_addresses_and_constants_that_could_be_addresses() {
        let args = [Arg::Table(0x5_0000), Arg::Constants(vec![0x9bb5_b000, 0x1, 7]), Arg::Address(0x6_0000), Arg::Unset];
        assert_eq!(pointers(&args), vec![0x5_0000, 0x6_0000, 0x9bb5_b000, 0x1_9bb5_b000]);
        assert_eq!(addresses(&args), vec![0x6_0000]);
    }

    #[test]
    fn a_programs_buffers_are_watched_from_its_first_call() {
        let p = |id: u64| Program { id, dwords: 9 };
        set(0xda61_c17b);
        note("dispatch", &[p(0x1234_0000_0000_0000)], &[(0x10, 0x9000, 0x9100)], &[], None);
        assert!(STATE.lock().unwrap().watched.is_empty(), "another program's buffers aren't watched");
        note("dispatch", &[p(0xda61_c17b_0000_0001)], &[(0x10, 0x9000, 0x9100)], &[], None);
        assert_eq!(STATE.lock().unwrap().watched, vec![(0x9000, 0x9100)]);
        note("dispatch", &[p(0x5555_0000_0000_0000)], &[(0x20, 0x9080, 0x9090)], &[], Some("still compiling: queued"));
        assert_eq!(STATE.lock().unwrap().seen.get(&(0x5555_0000_0000_0000, "dropped: still compiling".to_string())), Some(&1));
        note("dispatch", &[p(0xda61_c17b_0000_0001)], &[], &[(0xa010, 0xa000, 0xa100)], None);
        assert_eq!(STATE.lock().unwrap().watched, vec![(0x9000, 0x9100), (0xa000, 0xa100)], "a root-bound buffer is learnt too");
        note("dispatch", &[p(0x6666_0000_0000_0000)], &[], &[(0xa020, 0xa000, 0xa100)], None);
        assert_eq!(STATE.lock().unwrap().seen.get(&(0x6666_0000_0000_0000, "ran".to_string())), Some(&1));
        set(0);
    }

    #[test]
    fn a_scan_finds_each_plausible_v_sharp() {
        let v = BufferDescriptor::raw(0x5000_0000, 0x600).encode();
        let words = [[0u32; 4], v, [u32::MAX; 4]].concat();
        assert_eq!(buffers_in(0x1000, &words), vec![(0x1010, 0x5000_0000, 0x5000_0600)]);
    }
}
