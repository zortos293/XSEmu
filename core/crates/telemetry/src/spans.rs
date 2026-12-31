//! Private memory in the Core's ranges by the owner each is charged to (`telemetry.memory_spans`, off by default):
//! at each memory line, every range [`crate::ranges`] holds is walked for its committed private bytes, summed per
//! owner and set beside the books, with the ranges holding the most. What the books call unnamed RAM is private
//! memory in these ranges that no charge counts, so a range holding more than its owner's charge shows where.

use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, Ordering};

use crate::owner::Owner;

static ON: AtomicBool = AtomicBool::new(false);

pub fn set_on(on: bool) {
    ON.store(on, Ordering::Relaxed);
}

/// The line for the memory books: private bytes in the Core's ranges per owner, then the five ranges holding the
/// most; none while off.
pub fn line() -> Option<String> {
    if !ON.load(Ordering::Relaxed) {
        return None;
    }
    let held: Vec<_> =
        crate::ranges::held().iter().map(|(base, len, owner)| (base, len, owner, crate::sys::private_in(base, len))).collect();
    Some(format_line(&held))
}

fn format_line(held: &[(u64, u64, Option<Owner>, u64)]) -> String {
    const MB: f64 = 1024.0 * 1024.0;
    let name = |o: Option<Owner>| o.map_or("unlabelled", Owner::label);
    let mut by: BTreeMap<&str, (u64, usize)> = BTreeMap::new();
    for &(_, _, owner, private) in held {
        let e = by.entry(name(owner)).or_default();
        e.0 += private;
        e.1 += 1;
    }
    let mut owners: Vec<_> = by.into_iter().filter(|(_, (b, _))| *b > 0).collect();
    owners.sort_by_key(|(_, (b, _))| std::cmp::Reverse(*b));
    let owners: Vec<String> = owners.iter().map(|(n, (b, c))| format!("{n} {:.1} MB in {c} ranges", *b as f64 / MB)).collect();
    let mut most: Vec<_> = held.iter().filter(|r| r.3 > 0).collect();
    most.sort_by_key(|r| std::cmp::Reverse(r.3));
    let most: Vec<String> = most
        .iter()
        .take(5)
        .map(|&&(base, len, owner, private)| {
            format!("{base:#x} of {:.0} MB, {} {:.1} MB", len as f64 / MB, name(owner), private as f64 / MB)
        })
        .collect();
    format!(
        "memory spans: private in the Core's ranges: {}; most: {}",
        if owners.is_empty() { "none".to_owned() } else { owners.join(", ") },
        if most.is_empty() { "none".to_owned() } else { most.join("; ") }
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_line_sums_each_owners_ranges_biggest_first_and_names_the_ranges_holding_most() {
        const MB: u64 = 1 << 20;
        let held = [
            (0x1000_0000, 1024 * MB, Some(Owner::TitleHeap), 300 * MB),
            (0x5000_0000, 64 * MB, None, 500 * MB),
            (0x9000_0000, 16 * MB, Some(Owner::TitleHeap), 100 * MB),
            (0xa000_0000, 16 * MB, Some(Owner::GpuStaging), 0),
        ];
        assert_eq!(
            format_line(&held),
            "memory spans: private in the Core's ranges: unlabelled 500.0 MB in 1 ranges, title.heap 400.0 MB in 2 ranges; \
             most: 0x50000000 of 64 MB, unlabelled 500.0 MB; 0x10000000 of 1024 MB, title.heap 300.0 MB; 0x90000000 of 16 MB, title.heap 100.0 MB"
        );
    }
}
