//! The console address space: physical pages and bandwidth bands, page protections and their coherency class, page pools, per-64 KiB reader tracking, the VRAM budget and the title side of the memory census.
//!
//! Phase 2 brings the first piece, [`Region`]: address space reserved at a fixed address (where a
//! title expects its image), committed and protected page by page, with the committed bytes charged
//! to an owner. The rest comes with Phase 4 of docs/core/ARCHITECTURE.md.

pub mod commit;
pub mod console;
pub mod core_view;
pub mod gpu_visible;
pub mod pages;
pub mod profile;
mod protect;
#[cfg(windows)]
mod region;
pub mod sections;
pub mod title_alloc;
pub mod tracking;
pub mod watch;

pub use protect::{PAGE, Protect, page_span};
#[cfg(windows)]
pub use region::Region;

static RELEASES: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

/// How many times the title has given address space back ([`released`]): which allocation an
/// address is in changes only when this does.
pub fn releases() -> u64 {
    RELEASES.load(std::sync::atomic::Ordering::Acquire)
}

/// Records that the title gave address space back (a `VirtualFree` with `MEM_RELEASE`).
pub fn released() {
    RELEASES.fetch_add(1, std::sync::atomic::Ordering::AcqRel);
}

const BASES: usize = 4096;
static BASE_RELEASES: [std::sync::atomic::AtomicU64; BASES] = [const { std::sync::atomic::AtomicU64::new(0) }; BASES];

fn base_slot(base: u64) -> &'static std::sync::atomic::AtomicU64 {
    &BASE_RELEASES[((base >> 16).wrapping_mul(0x9e37_79b9_7f4a_7c15) >> 52) as usize % BASES]
}

/// How many times an allocation starting at `base` has been given back ([`released_at`]), shared by the bases that
/// hash alike: something opened over the allocation at `base` still describes the one there while this is unchanged.
pub fn releases_at(base: u64) -> u64 {
    base_slot(base).load(std::sync::atomic::Ordering::Acquire)
}

/// Records that the allocation starting at `base` was given back, by the title or by the Core.
pub fn released_at(base: u64) {
    base_slot(base).fetch_add(1, std::sync::atomic::Ordering::AcqRel);
    released();
}

#[cfg(all(test, windows))]
mod tests {
    use xsemu_telemetry::Owner;

    use crate::tracking::{ReaderId, Tracker, UNIT};
    use crate::{Protect, Region};

    #[test]
    fn writes_the_os_saw_reach_the_mirrors_that_read_them() {
        let len = 16 * UNIT as usize;
        let mut region = Region::reserve_watched(None, len, Owner::TitleGraphics).unwrap();
        region.commit(0, len, Protect::ReadWrite).unwrap();
        let base = region.base();
        let mut tracker = Tracker::new(base, len as u64);
        let (constants, vertices) = (ReaderId(1), ReaderId(2));
        tracker.add_reader(constants, base..base + UNIT);
        tracker.add_reader(vertices, base + 4 * UNIT..base + 12 * UNIT);
        let mut pages = Vec::new();
        region.take_written(&mut pages).unwrap();
        pages.clear();

        // SAFETY: the whole region is committed read-write and only this test touches it.
        let bytes = unsafe { region.bytes_mut() };
        bytes[100] = 1;
        for unit in [5, 6, 7, 14] {
            bytes[unit * UNIT as usize + 0x1234] = 2;
        }
        region.take_written(&mut pages).unwrap();
        let updates = tracker.written(pages.iter().copied());

        assert_eq!(updates.ranges[&constants], vec![base..base + UNIT]);
        assert_eq!(updates.ranges[&vertices], vec![base + 5 * UNIT..base + 8 * UNIT]);
        assert_eq!(updates.unread_units, 1);
        assert_eq!(updates.bytes(), 4 * UNIT);
    }
}
