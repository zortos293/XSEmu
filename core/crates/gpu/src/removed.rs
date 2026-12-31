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
    if let Ok(settings) = settings.cast::<ID3D12DeviceRemovedExtendedDataSettings1>() {
        // SAFETY: as above.
        unsafe { settings.SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON) };
        MARKS.store(true, Ordering::Relaxed);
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
    let mut out = Vec::new();
    // SAFETY: DRED's own structures, valid while the device lives.
    unsafe {
        let nodes = match dred.cast::<ID3D12DeviceRemovedExtendedData1>().and_then(|d| d.GetAutoBreadcrumbsOutput1()) {
            Ok(crumbs) => nodes1(crumbs.pHeadAutoBreadcrumbNode),
            Err(_) => dred.GetAutoBreadcrumbsOutput().map(|c| nodes(c.pHeadAutoBreadcrumbNode)).unwrap_or_default(),
        };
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
            let mark =
                n.marks.iter().rfind(|(at, _)| *at <= done).map(|(at, text)| format!(", after marker {at}: {text}")).unwrap_or_default();
            out.push(format!("dred: queue {}, list {}: {done} of {} commands done, stopped at {stopped}{mark}", n.queue, n.list, n.count));
        }
        if out.is_empty() {
            out.push("dred: no unfinished list (breadcrumbs off, or the fault was outside a list)".into());
        }
        if let Ok(fault) = dred.GetPageFaultAllocationOutput() {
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
