//! What the title's presented planes are made from, found backwards a frame at a time: a texture the title presents as
//! a plane feeds the present, and so does each texture a draw or dispatch that writes one reads. Such a draw or dispatch
//! waits for its pipeline rather than being skipped while it compiles (up to `gpu.wait_limit_ms`, its jobs first), so
//! the passes that make what's shown run as soon as they can. A draw writes its render targets; a dispatch, whose
//! writes the bind can't tell from its reads, counts as writing each texture it binds. Each texture is marked with how
//! many passes back from the present it is, up to [`DEEPEST`], or nearer once found nearer; at most [`PLANES`] planes and
//! [`MOST`] other textures are marked. Past [`MOST`], a new mark takes the place of one no call has reached for [`AGE`]
//! presents, else of one further back than it, so marks left from loading and the deep reaches of wide dispatches
//! never keep a frame's own nearer inputs out. Each newly marked texture and each program that first waits for this
//! reason is logged once. Plain Rust ([`super::list`] and
//! [`super::draw`] give it the addresses).

use std::collections::{HashMap, HashSet, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Mutex, RwLock};

use xsemu_telemetry::Owner;
use xsemu_telemetry::alloc::owner_scope;

use super::call_times::Program;

/// The most passes back from the present a texture is marked at.
pub const DEEPEST: u8 = 8;
/// The most textures marked further back than the planes.
pub const MOST: usize = 256;
/// The most presented planes marked, apart from [`MOST`]: a newer one takes the oldest one's place.
pub const PLANES: usize = 64;
/// The presents after which a mark no call has reached gives its place to a new one.
pub const AGE: u64 = 120;

/// A marked texture: how many passes back from the present it is (0 a presented plane), and the present a call last
/// reached it at.
struct Mark {
    depth: u8,
    seen: AtomicU64,
}

/// The presents so far.
static FRAME: AtomicU64 = AtomicU64::new(0);

static ON: AtomicBool = AtomicBool::new(true);
/// Whether any texture is marked: the per-call checks read nothing before the first present.
static ANY: AtomicBool = AtomicBool::new(false);
/// Each marked texture's title address, with how many passes back from the present it is (0 a presented plane).
static MARKED: RwLock<Option<HashMap<u64, Mark>>> = RwLock::new(None);
/// The presented planes marked, oldest first.
static PLANES_MARKED: Mutex<VecDeque<u64>> = Mutex::new(VecDeque::new());
/// The first program of each pipeline logged as writing what feeds the present.
static LOGGED: Mutex<Option<HashSet<u64>>> = Mutex::new(None);

/// Marks what feeds the present back from the presented planes from now on (`gpu.wait_feeding_passes`), or the planes
/// alone, so only draws into them wait.
pub fn set(on: bool) {
    ON.store(on, Ordering::Relaxed);
}

/// Whether any texture is marked, so a call's textures are worth reading.
pub fn any() -> bool {
    ANY.load(Ordering::Relaxed)
}

/// Whether what feeds the present is followed back from the planes (`gpu.wait_feeding_passes`): else only draws into a
/// presented plane wait, and nothing a dispatch binds makes it wait.
pub fn backwards() -> bool {
    ON.load(Ordering::Relaxed)
}

/// The frames the title presented so far.
pub fn presents() -> u64 {
    FRAME.load(Ordering::Relaxed)
}

/// The title presented a frame.
pub fn new_frame() {
    FRAME.fetch_add(1, Ordering::Relaxed);
}

/// The texture at `address` is presented as a plane; past [`PLANES`], the oldest plane marked is let go for it.
pub fn presented(address: u64) {
    if address == 0 || depth_of(address) == Some(0) {
        return;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    let mut planes = PLANES_MARKED.lock().unwrap_or_else(|e| e.into_inner());
    let mut marked = MARKED.write().unwrap_or_else(|e| e.into_inner());
    let marked = marked.get_or_insert_with(HashMap::new);
    if planes.len() >= PLANES
        && let Some(old) = planes.pop_front()
    {
        marked.remove(&old);
    }
    planes.push_back(address);
    marked.insert(address, Mark { depth: 0, seen: AtomicU64::new(FRAME.load(Ordering::Relaxed)) });
    ANY.store(true, Ordering::Relaxed);
    eprintln!("xsemu-core: gpu: texture {address:#x} is presented: the passes that make it wait for their pipelines");
}

/// How many passes back from the present `address` is, if marked.
fn depth_of(address: u64) -> Option<u8> {
    MARKED.read().unwrap_or_else(|e| e.into_inner()).as_ref()?.get(&address).map(|m| m.depth)
}

/// How many passes back from the present the nearest of `addresses` is, if any is marked: a call writing it waits. The
/// marks found are seen now.
pub fn nearest(addresses: impl IntoIterator<Item = u64>) -> Option<u8> {
    if !any() {
        return None;
    }
    let marked = MARKED.read().unwrap_or_else(|e| e.into_inner());
    let marked = marked.as_ref()?;
    let now = FRAME.load(Ordering::Relaxed);
    addresses
        .into_iter()
        .filter_map(|a| marked.get(&a))
        .map(|m| {
            m.seen.store(now, Ordering::Relaxed);
            m.depth
        })
        .min()
}

/// A call of `programs` writing what feeds the present `depth` passes back, reading `reads`: marks each of them one pass
/// further back, and logs the programs the first time.
pub fn wrote(depth: u8, reads: &[u64], programs: &[Program]) {
    if !ON.load(Ordering::Relaxed) {
        return;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    if let Some(first) = programs.first() {
        let mut logged = LOGGED.lock().unwrap_or_else(|e| e.into_inner());
        if logged.get_or_insert_with(HashSet::new).insert(first.id) {
            eprintln!(
                "xsemu-core: gpu: {} writes what feeds the present ({depth} passes back): it waits for its pipeline",
                names(programs)
            );
        }
    }
    mark(reads, depth.saturating_add(1), programs);
}

/// Marks each of `addresses` `depth` passes back from the present, or nearer one marked further back, unless it is too
/// far back or past [`MOST`] no mark gives its place ([`victim`]).
fn mark(addresses: &[u64], depth: u8, programs: &[Program]) {
    if depth > DEEPEST {
        return;
    }
    let now = FRAME.load(Ordering::Relaxed);
    let new = {
        let marked = MARKED.read().unwrap_or_else(|e| e.into_inner());
        let Some(marked) = marked.as_ref() else { return };
        let mut new = false;
        for a in addresses.iter().filter(|&&a| a != 0) {
            match marked.get(a) {
                Some(m) if m.depth <= depth => m.seen.store(now, Ordering::Relaxed),
                _ => new = true,
            }
        }
        new && (others(marked) < MOST || victim(marked, depth, now).is_some())
    };
    if !new {
        return;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    let mut marked = MARKED.write().unwrap_or_else(|e| e.into_inner());
    let marked = marked.get_or_insert_with(HashMap::new);
    for &a in addresses {
        if a == 0 || marked.get(&a).is_some_and(|m| m.depth <= depth) {
            continue;
        }
        if !marked.contains_key(&a) && others(marked) >= MOST {
            let Some(old) = victim(marked, depth, now) else { continue };
            marked.remove(&old);
        }
        marked.insert(a, Mark { depth, seen: AtomicU64::new(now) });
        eprintln!("xsemu-core: gpu: texture {a:#x} feeds the present ({depth} passes back), read by {}", names(programs));
    }
}

/// How many textures besides the planes `marked` holds.
fn others(marked: &HashMap<u64, Mark>) -> usize {
    marked.values().filter(|m| m.depth != 0).count()
}

/// The mark besides the planes a new one `depth` passes back takes the place of at present `now`: the longest unseen of
/// those no call reached for [`AGE`] presents (the furthest back first), else the furthest back of those further back
/// than it.
fn victim(marked: &HashMap<u64, Mark>, depth: u8, now: u64) -> Option<u64> {
    let others = marked.iter().filter(|(_, m)| m.depth != 0);
    let stale = others.clone().filter(|(_, m)| now.saturating_sub(m.seen.load(Ordering::Relaxed)) > AGE);
    stale
        .min_by_key(|(_, m)| (m.seen.load(Ordering::Relaxed), std::cmp::Reverse(m.depth)))
        .or_else(|| {
            others.filter(|(_, m)| m.depth > depth).max_by_key(|(_, m)| (m.depth, std::cmp::Reverse(m.seen.load(Ordering::Relaxed))))
        })
        .map(|(&a, _)| a)
}

fn names(programs: &[Program]) -> String {
    programs.iter().map(|p| format!("{:016x}/{}", p.id, p.dwords)).collect::<Vec<_>>().join("+")
}

#[cfg(test)]
pub(super) fn reset() {
    *MARKED.write().unwrap() = None;
    PLANES_MARKED.lock().unwrap().clear();
    *LOGGED.lock().unwrap() = None;
    ANY.store(false, Ordering::Relaxed);
    FRAME.store(0, Ordering::Relaxed);
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The tests share the marks.
    static SERIAL: Mutex<()> = Mutex::new(());

    #[test]
    fn marks_go_back_a_pass_at_a_time_from_the_presented_plane_and_stop_at_the_deepest() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        reset();
        assert_eq!(nearest([0x1000]), None, "nothing marked before a present");
        presented(0x1000);
        assert_eq!(nearest([0x2000, 0x1000]), Some(0));
        wrote(0, &[0x2000, 0x3000], &[Program { id: 1, dwords: 4 }]);
        assert_eq!(nearest([0x2000]), Some(1));
        assert_eq!(nearest([0x3000, 0x1000]), Some(0), "the nearest of them");
        wrote(1, &[0x1000], &[]);
        assert_eq!(nearest([0x1000]), Some(0), "a mark never moves further back");
        wrote(3, &[0x5000], &[]);
        wrote(0, &[0x5000], &[]);
        assert_eq!(nearest([0x5000]), Some(1), "but nearer once found nearer");
        wrote(DEEPEST, &[0x4000], &[]);
        assert_eq!(nearest([0x4000]), None, "no further back than the deepest");
        wrote(DEEPEST - 1, &[0x4000], &[]);
        assert_eq!(nearest([0x4000]), Some(DEEPEST));
        reset();
    }

    #[test]
    fn the_marks_stop_at_the_most() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        reset();
        presented(0x10);
        let many: Vec<u64> = (1..=MOST as u64 + 10).map(|k| 0x10 + k * 0x100).collect();
        wrote(0, &many, &[]);
        assert_eq!(MARKED.read().unwrap().as_ref().unwrap().len(), MOST + 1, "the plane and the most others");
        assert_eq!(nearest([*many.last().unwrap()]), None);
        wrote(1, &[0xdead_0000], &[]);
        assert_eq!(nearest([0xdead_0000]), None, "as near as the rest: nothing gives its place");
        presented(0x7);
        assert_eq!(nearest([0x7]), Some(0), "a presented plane is marked however full the others are");
        (0..PLANES as u64).for_each(|k| presented(0x9 + 4 * k));
        assert_eq!(
            MARKED.read().unwrap().as_ref().unwrap().values().filter(|m| m.depth == 0).count(),
            PLANES,
            "and the planes have their own most"
        );
        assert_eq!(nearest([0x10]), None, "the oldest plane let go for a newer one");
        assert_eq!(nearest([0x9 + 4 * (PLANES as u64 - 1)]), Some(0), "the newest kept");
        reset();
    }

    #[test]
    fn past_the_most_a_nearer_mark_or_one_after_the_others_aged_takes_a_place() {
        let _serial = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
        reset();
        presented(0x10);
        let deep: Vec<u64> = (1..=MOST as u64).map(|k| 0x10 + k * 0x100).collect();
        wrote(3, &deep, &[]);
        new_frame();
        assert_eq!(nearest([deep[1]]), Some(4), "reached a present later than the rest");
        wrote(0, &[0xb222_0000], &[]);
        assert_eq!(nearest([0xb222_0000]), Some(1), "a frame's nearer input takes a deeper one's place");
        assert_eq!(MARKED.read().unwrap().as_ref().unwrap().len(), MOST + 1, "the most kept");
        wrote(4, &[0xcafe_0000], &[]);
        assert_eq!(nearest([0xcafe_0000]), None, "as deep as the rest: no place for it yet");
        (0..=AGE).for_each(|_| new_frame());
        assert_eq!(nearest([deep[1]]), Some(4), "reached now");
        wrote(7, &[0xcafe_0000], &[]);
        assert_eq!(nearest([0xcafe_0000]), Some(8), "after AGE presents an unreached mark gives its place, however deep");
        assert_eq!(nearest([deep[1]]), Some(4), "and one reached keeps it");
        reset();
    }
}
