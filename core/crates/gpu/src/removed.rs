//! The host device going away (a GPU hang, a fault, a driver reset): nothing the title waits on
//! moves after it, so the Core says so once, with the reason, and with `gpu.dred` on, what the
//! GPU was doing (DRED's breadcrumbs: each list's last command reached, and the marker before it, which names each
//! indirect call: its kind, programs and records) and the faulting address.

use std::sync::atomic::{AtomicBool, Ordering};

use windows::Win32::Graphics::Direct3D12::*;
use windows::core::Interface;

static REPORTED: AtomicBool = AtomicBool::new(false);
/// Whether calls are marked for DRED's breadcrumbs ([`mark`]): with `gpu.dred` on.
static MARKS: AtomicBool = AtomicBool::new(false);
/// Whether DRED keeps breadcrumbs and page faults ([`enable_dred`]): with `gpu.dred` on.
static DRED: AtomicBool = AtomicBool::new(false);

/// The commands DRED keeps per list: a ring of its last 64Ki, which the counts run past.
const HISTORY: u32 = 65536;

/// Turns DRED's breadcrumbs and page-fault reports on for devices made from now on.
pub fn enable_dred() -> Result<(), String> {
    let mut settings: Option<ID3D12DeviceRemovedExtendedDataSettings> = None;
    // SAFETY: a plain query.
    unsafe { D3D12GetDebugInterface(&mut settings) }.map_err(|e| format!("DRED isn't available: {e}"))?;
    let settings = settings.ok_or("no DRED settings")?;
    // SAFETY: a valid settings interface.
    unsafe {
        settings.SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        settings.SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    }
    DRED.store(true, Ordering::Relaxed);
    match settings.cast::<ID3D12DeviceRemovedExtendedDataSettings1>() {
        Ok(settings) => {
            // SAFETY: as above.
            unsafe { settings.SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON) };
            MARKS.store(true, Ordering::Relaxed);
        }
        Err(e) => {
            eprintln!("xsemu-core: gpu.dred: this system's D3D12 keeps no markers beside the breadcrumbs ({e}); a removal names no call")
        }
    }
    Ok(())
}

/// Whether calls are marked for DRED ([`mark`]).
pub fn marks() -> bool {
    MARKS.load(Ordering::Relaxed)
}

/// Records `text` on `list` as a marker DRED keeps beside its breadcrumbs, so a removal names the call after it.
pub fn mark(list: &ID3D12GraphicsCommandList, text: &str) {
    let wide: Vec<u16> = text.encode_utf16().chain([0]).collect();
    // SAFETY: a recording list; a Unicode marker (metadata 0) of `wide`'s bytes, its terminator included.
    unsafe { list.SetMarker(0, Some(wide.as_ptr().cast()), (wide.len() * 2) as u32) };
}

/// Reports the device's removal, the first time a caller sees it; false while the device is fine.
pub fn check(device: &ID3D12Device) -> bool {
    // SAFETY: a plain query of a valid device.
    let Err(e) = (unsafe { device.GetDeviceRemovedReason() }) else { return false };
    if !REPORTED.swap(true, Ordering::Relaxed) {
        eprintln!(
            "xsemu-core: gpu: the host device was removed ({:#010x}: {}); nothing on the GPU moves from here",
            e.code().0 as u32,
            e.message()
        );
        if let Ok(dred) = device.cast::<ID3D12DeviceRemovedExtendedData>() {
            for line in report(&dred) {
                eprintln!("xsemu-core: gpu: {line}");
            }
        }
    }
    true
}

fn wide(p: windows::core::PCWSTR) -> String {
    // SAFETY: DRED's names are null or terminated strings it owns until the device goes.
    if p.is_null() { "(unnamed)".into() } else { unsafe { p.to_string() }.unwrap_or_default() }
}

/// DRED's account: every list the GPU hadn't finished, with how far it got and the command it
/// stopped at, then the faulting address and the allocations at it.
fn report(dred: &ID3D12DeviceRemovedExtendedData) -> Vec<String> {
    if !DRED.load(Ordering::Relaxed) {
        return vec!["dred: off (gpu.dred), so no breadcrumbs or page fault were kept; turn it on to see where the GPU stopped".into()];
    }
    let mut out = Vec::new();
    // SAFETY: DRED's own structures, valid while the device lives.
    unsafe {
        let plain = || dred.GetAutoBreadcrumbsOutput().map(|c| nodes(c.pHeadAutoBreadcrumbNode)).unwrap_or_default();
        let unfinished = |n: &[Node]| n.iter().any(|n| n.done < n.count);
        let nodes = match dred.cast::<ID3D12DeviceRemovedExtendedData1>().and_then(|d| d.GetAutoBreadcrumbsOutput1()) {
            Ok(crumbs) => {
                let marked = nodes1(crumbs.pHeadAutoBreadcrumbNode);
                let without = if unfinished(&marked) { Vec::new() } else { plain() };
                if unfinished(&without) {
                    out.push("dred: the breadcrumbs with markers show no unfinished list; those without do".into());
                    without
                } else {
                    marked
                }
            }
            Err(e) => {
                out.push(format!("dred: the breadcrumbs come without their markers ({e})"));
                plain()
            }
        };
        let marked: usize = nodes.iter().map(|n| n.marks.len()).sum();
        let before = out.len();
        for n in &nodes {
            let done = n.done;
            if done >= n.count {
                continue;
            }
            let stopped = if u64::from(done) + u64::from(HISTORY) < u64::from(n.count) {
                "a command older than the 64Ki DRED keeps".into()
            } else {
                op_name(n.ops[(done % HISTORY) as usize])
            };
            let mark = n
                .marks
                .iter()
                .rfind(|(at, _)| *at <= done)
                .map_or_else(|| unmarked(&n.marks, marked, marks()), |(at, text)| format!(", after marker {at}: {text}"));
            out.push(format!("dred: queue {}, list {}: {done} of {} commands done, stopped at {stopped}{mark}", n.queue, n.list, n.count));
        }
        let listed = out.len() > before;
        let fault = dred.GetPageFaultAllocationOutput().ok().filter(|f| f.PageFaultVA != 0);
        if !listed {
            out.push("dred: no unfinished list (the removal came from outside a list)".into());
        }
        if fault.is_none() {
            out.push(if listed {
                "dred: no page fault".into()
            } else {
                "dred: no page fault either: the GPU wasn't stopped in a command of the Core's, so the removal likely came from the \
                 driver or the system (on NVIDIA, for one, its shader heap filling as pipelines are made, or a driver reset)"
                    .into()
            });
        }
        if let Some(fault) = fault {
            let count = |mut n: *const D3D12_DRED_ALLOCATION_NODE| {
                let mut names = Vec::new();
                while let Some(a) = n.as_ref() {
                    names.push(wide(a.ObjectNameW));
                    n = a.pNext;
                }
                names
            };
            out.push(format!(
                "dred: page fault at {:#x}; allocations there: {:?}; freed there lately: {:?}",
                fault.PageFaultVA,
                count(fault.pHeadExistingAllocationNode),
                count(fault.pHeadRecentFreedAllocationNode)
            ));
        }
    }
    out
}

/// One list's breadcrumbs as DRED kept them: its queue and name, its commands, how many the GPU finished, the commands'
/// ops (the last 64Ki), and the markers recorded among them by command index.
struct Node {
    queue: String,
    list: String,
    count: u32,
    done: u32,
    ops: Vec<D3D12_AUTO_BREADCRUMB_OP>,
    marks: Vec<(u32, String)>,
}

/// # Safety
/// `ops` holds `count` ops, up to [`HISTORY`], and `done` is null or a value DRED owns.
unsafe fn node(
    queue: windows::core::PCWSTR,
    list: windows::core::PCWSTR,
    count: u32,
    done: *const u32,
    ops: *const D3D12_AUTO_BREADCRUMB_OP,
) -> Node {
    // SAFETY: the caller's contract.
    let (done, ops) =
        unsafe { (done.as_ref().copied().unwrap_or(0), std::slice::from_raw_parts(ops, count.min(HISTORY) as usize).to_vec()) };
    Node { queue: wide(queue), list: wide(list), count, done, ops, marks: Vec::new() }
}

/// # Safety
/// `n` is DRED's list of nodes.
unsafe fn nodes(mut n: *const D3D12_AUTO_BREADCRUMB_NODE) -> Vec<Node> {
    let mut out = Vec::new();
    // SAFETY: the caller's contract.
    while let Some(x) = unsafe { n.as_ref() } {
        // SAFETY: as above.
        out.push(unsafe {
            node(x.pCommandQueueDebugNameW, x.pCommandListDebugNameW, x.BreadcrumbCount, x.pLastBreadcrumbValue, x.pCommandHistory)
        });
        n = x.pNext;
    }
    out
}

/// # Safety
/// `n` is DRED's list of nodes, with their markers.
unsafe fn nodes1(mut n: *const D3D12_AUTO_BREADCRUMB_NODE1) -> Vec<Node> {
    let mut out = Vec::new();
    // SAFETY: the caller's contract.
    while let Some(x) = unsafe { n.as_ref() } {
        // SAFETY: as above.
        let mut node = unsafe {
            node(x.pCommandQueueDebugNameW, x.pCommandListDebugNameW, x.BreadcrumbCount, x.pLastBreadcrumbValue, x.pCommandHistory)
        };
        if !x.pBreadcrumbContexts.is_null() {
            // SAFETY: DRED's `BreadcrumbContextsCount` markers.
            let marks = unsafe { std::slice::from_raw_parts(x.pBreadcrumbContexts, x.BreadcrumbContextsCount as usize) };
            node.marks = marks.iter().map(|m| (m.BreadcrumbIndex, wide(m.pContextString))).collect();
            node.marks.sort_by_key(|m| m.0);
        }
        out.push(node);
        n = x.pNext;
    }
    out
}

/// Why an unfinished list's line names no call: none of its `marks` comes before where it stopped (the first one's
/// index given), or it has none, with the `marked` markers of every list and whether calls were marked at all (`on`).
fn unmarked(marks: &[(u32, String)], marked: usize, on: bool) -> String {
    match marks.first() {
        Some((at, _)) => format!(", before its first marker (at {at})"),
        None if !on => ", no calls marked (gpu.dred's markers were off)".into(),
        None => format!(", no marker on this list ({marked} on all lists)"),
    }
}

fn op_name(op: D3D12_AUTO_BREADCRUMB_OP) -> String {
    let name = match op {
        D3D12_AUTO_BREADCRUMB_OP_DRAWINSTANCED => "DrawInstanced",
        D3D12_AUTO_BREADCRUMB_OP_DRAWINDEXEDINSTANCED => "DrawIndexedInstanced",
        D3D12_AUTO_BREADCRUMB_OP_EXECUTEINDIRECT => "ExecuteIndirect",
        D3D12_AUTO_BREADCRUMB_OP_DISPATCH => "Dispatch",
        D3D12_AUTO_BREADCRUMB_OP_COPYBUFFERREGION => "CopyBufferRegion",
        D3D12_AUTO_BREADCRUMB_OP_COPYTEXTUREREGION => "CopyTextureRegion",
        D3D12_AUTO_BREADCRUMB_OP_COPYRESOURCE => "CopyResource",
        D3D12_AUTO_BREADCRUMB_OP_RESOURCEBARRIER => "ResourceBarrier",
        D3D12_AUTO_BREADCRUMB_OP_CLEARRENDERTARGETVIEW => "ClearRenderTargetView",
        D3D12_AUTO_BREADCRUMB_OP_CLEARDEPTHSTENCILVIEW => "ClearDepthStencilView",
        D3D12_AUTO_BREADCRUMB_OP_WRITEBUFFERIMMEDIATE => "WriteBufferImmediate",
        D3D12_AUTO_BREADCRUMB_OP_RESOLVEQUERYDATA => "ResolveQueryData",
        D3D12_AUTO_BREADCRUMB_OP_SETPIPELINESTATE1 => "SetPipelineState1",
        D3D12_AUTO_BREADCRUMB_OP_BARRIER => "Barrier",
        _ => return format!("breadcrumb op {}", op.0),
    };
    name.into()
}

#[cfg(test)]
mod tests {
    use super::*;

    const CHILD: &str = "XSEMU_REMOVED_CHILD";

    /// A device removed on purpose is reported. D3D12 hands every caller the same device per
    /// adapter, so the removal runs in a process of its own, the test binary run again for the
    /// ignored test below.
    #[test]
    fn a_removed_device_is_reported() {
        let out = std::process::Command::new(std::env::current_exe().unwrap())
            .args(["--exact", "removed::tests::removal_in_its_own_process", "--ignored", "--nocapture"])
            .env(CHILD, "1")
            .output()
            .unwrap();
        let text = String::from_utf8_lossy(&out.stdout).into_owned() + &String::from_utf8_lossy(&out.stderr);
        assert!(out.status.success(), "{text}");
        assert!(text.contains("SKIPPED") || text.contains("the host device was removed"), "{text}");
    }

    /// A stopped list with no marker before its stop says why its line names no call.
    #[test]
    fn a_list_without_a_marker_before_its_stop_says_why() {
        assert_eq!(unmarked(&[(200, "ExecuteIndirect".into())], 3, true), ", before its first marker (at 200)");
        assert_eq!(unmarked(&[], 0, false), ", no calls marked (gpu.dred's markers were off)");
        assert_eq!(unmarked(&[], 7, true), ", no marker on this list (7 on all lists)");
    }

    #[test]
    #[ignore = "run by a_removed_device_is_reported in a process of its own"]
    fn removal_in_its_own_process() {
        assert!(std::env::var_os(CHILD).is_some(), "only in its own process: it removes the adapter's one device");
        let Ok(gpu) = crate::device::Gpu::new(true) else {
            eprintln!("SKIPPED: no software adapter makes a device here");
            return;
        };
        assert!(!check(&gpu.device), "a fresh device is fine");
        let Ok(d5) = gpu.device.cast::<ID3D12Device5>() else {
            eprintln!("SKIPPED: this host can't remove a device on purpose");
            return;
        };
        // SAFETY: the device of this process alone.
        unsafe { d5.RemoveDevice() };
        assert!(check(&gpu.device));
        assert!(check(&gpu.device), "still removed, reported once");
    }
}
