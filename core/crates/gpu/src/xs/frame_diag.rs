//! `gpu.frame_diag` (diagnostics, off by default): what one frame the title presents is made of, at chosen times.
//! The capture opens at the first present at or after `gpu.frame_diag_at` seconds and closes two presents later on
//! that queue; the frame diagnosed is the submits between those two, and calls are logged from the opening, so the
//! lists it runs, which titles record a frame ahead, are seen whole. Every draw and dispatch the title records is
//! logged with its list, its programs, its render and depth targets and whether it ran, was skipped while its pipeline
//! compiles, was skipped because it traces rays with `gpu.raytracing` off, or was
//! dropped (and why); every clear, PIX event and `ExecuteCommandLists` with it. Each texture a barrier moves out of a
//! write state (render target, unordered access, depth write, copy or resolve destination) is copied at that point in
//! its list, where its state is the barrier's after state, into a readback buffer; the presented planes are copied
//! once the queue's work before the present is done. A thread of its own then writes each as a thumbnail PNG with
//! min, max and mean per channel into `xsemu-frame-diag/frame-<n>/` in the sandbox, and `frame.txt` walks the
//! frame list by list. Repeats every `gpu.frame_diag_every` seconds, `gpu.frame_diag_count` frames in all.
//!
//! Three more readbacks for what a black lit image can come from. Under `gpu.frame_diag_buffers_of`, each draw or
//! dispatch running a program whose id starts with those 32 bits has the first `gpu.frame_diag_buffer_bytes` of every buffer it
//! binds (each root CBV, SRV or UAV, and each V# at a place the translation traced) copied right after it, as an
//! exposure value is read. A title writes packed light as R32_UINT through one texture and samples it through an
//! R9G9B9E5 one placed at the same address: at the frame's close each live R9G9B9E5 texture and each texture at its
//! address that is filled from title memory is copied from the state the title's submitted transitions left it in,
//! and an R32 one there is copied whatever its size each time a barrier moves it out of a write state, its texels
//! read as 9E5 too. Under
//! `gpu.frame_diag_watch_at`, `gpu.frame_diag_watch_bytes` of title memory there are read on the CPU at each
//! `ExecuteCommandLists`, as the GPU work done by then left them.

use std::fmt::Write as _;
use std::mem::ManuallyDrop;
use std::path::PathBuf;
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT;
use xsemu_telemetry::alloc::owner_scope;
use xsemu_telemetry::thread::{Role, spawn};
use xsemu_telemetry::{Charge, Domain, Owner, charge};

use super::com::Hresult;
use super::frame_image::{Layout, Picture, pix_text, png, too_small};

/// The most textures one frame copies, and the most bytes their copies take.
const MOST_SNAPS: usize = 160;
const MOST_BYTES: u64 = 1536 << 20;
/// The most copies of one texture in a frame.
const MOST_PER_TEXTURE: usize = 6;
/// The most events one frame logs.
const MOST_EVENTS: usize = 400_000;
/// The most bytes of one buffer a call binds that are copied (`gpu.frame_diag_buffer_bytes`), the most such copies a
/// frame takes, and the size of the readback buffers they share.
const MOST_BUFFER_BYTES: u32 = 4096;
const MOST_BUFFERS: usize = 2048;
const POOL_BYTES: u64 = 64 << 10;
/// The most textures bound by the calls `gpu.frame_diag_buffers_of` names that a frame copies.
const MOST_INPUTS: usize = 192;
/// The most R9G9B9E5 textures a frame copies with the textures at their addresses.
const MOST_ALIAS_GROUPS: usize = 32;
/// DXGI_FORMAT_R9G9B9E5_SHAREDEXP, and the 32-bit formats a title writes its bits through.
const RGB9E5: u32 = 67;
const R32: [u32; 4] = [39, 40, 41, 42];
/// A copy's first and last words before the GPU writes them: still there at the drain, it never ran.
const SENTINEL: u32 = 0xD1A6_5EED;
/// States that write a texture.
const WRITES: i32 = 0x4 | 0x8 | 0x10 | 0x400 | 0x1000;
const COPY_SOURCE: i32 = 0x800;

static ARMED: AtomicBool = AtomicBool::new(false);
static RECORDING: AtomicBool = AtomicBool::new(false);
static STATE: Mutex<Option<Diag>> = Mutex::new(None);

struct Diag {
    folder: PathBuf,
    start: Instant,
    next: Duration,
    every: Duration,
    left: u32,
    taken: u32,
    /// Textures whose width and height are both under this many texels aren't copied (`gpu.frame_diag_min_size`).
    min_size: u32,
    /// The first 32 bits of the program ids whose calls' buffers are copied (`gpu.frame_diag_buffers_of` and
    /// `gpu.frame_diag_buffers_also`; 0, none).
    buffers_of: [u32; 2],
    /// The most bytes of each such buffer copied (`gpu.frame_diag_buffer_bytes`).
    buffer_bytes: u64,
    /// Title memory read at each `ExecuteCommandLists`: its address and bytes (`gpu.frame_diag_watch_at`).
    watch: Option<(u64, u32)>,
    /// Host textures a named call read whose state its list didn't know: later frames copy them at each of their
    /// transitions out of a write state, whatever their size and past the snapshots' count; by host texture, with the
    /// title address it was read at, so a host texture made later at a released one's pointer isn't taken for it.
    wanted: std::collections::HashMap<usize, u64>,
    capture: Option<Capture>,
    queue: Option<(ID3D12CommandQueue, ID3D12Fence, u64)>,
}

enum Outcome {
    Ran,
    /// What its pipeline waited for (`pipeline::ready`).
    Compiling(String),
    RaysOff,
    Dropped(String),
}

enum Event {
    Call {
        list: usize,
        kind: &'static str,
        outcome: Outcome,
        programs: Vec<u64>,
        targets: Vec<usize>,
        depth: Option<usize>,
    },
    Clear {
        list: usize,
        what: &'static str,
        resource: usize,
        value: [f32; 4],
    },
    Pix {
        list: usize,
        begin: Option<bool>,
        text: String,
    },
    Snap {
        list: usize,
        index: usize,
    },
    Execute {
        queue: usize,
        kind: &'static str,
        lists: Vec<usize>,
        /// The watched title memory's dwords as the CPU read them then, or why not.
        watched: Option<Result<Vec<u32>, &'static str>>,
    },
    /// A buffer the call before it binds: its title address and size, and its copy (an index into `buffers`) or why
    /// there is none.
    Buffer {
        list: usize,
        address: u64,
        bytes: u64,
        copy: Result<usize, String>,
    },
    Reset {
        list: usize,
    },
    /// A texture the call before it reads: its title address, its host texture where one lives there, and its copy (an
    /// index into `copies`) or why there is none.
    Input {
        list: usize,
        address: u64,
        resource: Option<usize>,
        copy: Result<usize, String>,
    },
    /// The present that starts the frame diagnosed: submits after it are the frame's.
    Started,
}

struct Copy {
    resource: usize,
    buffer: ID3D12Resource,
    _charge: Charge,
    footprint: D3D12_PLACED_SUBRESOURCE_FOOTPRINT,
    bytes: u64,
    format: u32,
    width: u32,
    height: u32,
    depth: bool,
    before: i32,
    after: i32,
    /// An R32 texture placed where an R9G9B9E5 one is: its texels are read as 9E5 too.
    alias_9e5: bool,
    /// A texture a call `gpu.frame_diag_buffers_of` names reads, copied after it rather than at a transition.
    input: bool,
}

/// Part of a buffer copied into the readback buffer `pool` at `offset`, `len` bytes.
struct BufferCopy {
    pool: usize,
    offset: u64,
    len: u64,
}

struct Capture {
    number: u32,
    at: Duration,
    queue: usize,
    events: Vec<Event>,
    copies: Vec<Copy>,
    planes: Vec<Copy>,
    copy_bytes: u64,
    /// The readback buffers buffer copies share, the copies, and what the GPU reads them from, held until the drain.
    pools: Vec<(ID3D12Resource, Charge)>,
    pool_used: u64,
    buffers: Vec<BufferCopy>,
    held: Vec<ID3D12Resource>,
    chunks: Vec<std::sync::Arc<super::resource::Chunk>>,
    /// Each R9G9B9E5 texture's address with its copy and those of the textures there.
    aliases: Vec<(u64, Copy)>,
    /// The host textures placed where an R9G9B9E5 texture is, as the capture opened: copied whatever their size.
    alias_hosts: Vec<usize>,
    /// The console textures the frame's close and the calls' inputs copy, held with their backing until the drain.
    kept: Kept,
    /// The state each host texture is in at the end of a list's recording so far, by list and texture, where a
    /// transition of the whole texture in that list says.
    states: std::collections::HashMap<(usize, usize), i32>,
    /// How many of `copies` are inputs of the calls `gpu.frame_diag_buffers_of` names, or snapshots of the textures
    /// among them whose state wasn't known (`Diag::wanted`), and whether the other snapshots reached [`MOST_SNAPS`].
    inputs: usize,
    snaps_full: bool,
    refused: Vec<String>,
    lost_events: u64,
    /// Presents on the capture's queue since it opened: the frame is the submits between the first and the second.
    presents: u32,
}

// SAFETY: the D3D12 objects are free-threaded; everything else is plain data behind the mutex.
unsafe impl Send for Diag {}

/// Console resources a capture holds until its drain.
#[derive(Default)]
struct Kept(Vec<super::com::ComPtr<super::resource::Resource>>);

// SAFETY: console resources are reference counted atomically and released from any thread.
unsafe impl Send for Kept {}
// SAFETY: as above, moved to the drain thread whole.
unsafe impl Send for Capture {}

fn lock() -> std::sync::MutexGuard<'static, Option<Diag>> {
    STATE.lock().unwrap_or_else(|e| e.into_inner())
}

/// What the diagnosis takes beyond its frames: the smallest texture copied, whose calls' buffers are copied and the
/// title memory watched at each submit.
#[derive(Clone, Copy, Debug, Default)]
pub struct Reads {
    pub min_size: u32,
    pub buffers_of: u32,
    pub buffers_also: u32,
    pub buffer_bytes: u32,
    pub watch_at: u64,
    pub watch_bytes: u32,
}

/// Turns the diagnosis on (`at` seconds from now, `count` frames `every` seconds apart, reading what `reads` says) into
/// `folder`, or off.
pub fn set(folder: Option<PathBuf>, at: u64, every: u64, count: u32, reads: Reads) {
    let _scope = owner_scope(Owner::Telemetry);
    let mut s = lock();
    *s = folder.filter(|_| at > 0 && count > 0).map(|folder| Diag {
        folder,
        start: Instant::now(),
        next: Duration::from_secs(at),
        every: Duration::from_secs(every),
        left: count,
        taken: 0,
        min_size: reads.min_size,
        buffers_of: [reads.buffers_of, reads.buffers_also],
        buffer_bytes: u64::from(reads.buffer_bytes.clamp(16, MOST_BUFFER_BYTES) & !3),
        watch: (reads.watch_at != 0).then_some((reads.watch_at, reads.watch_bytes.clamp(4, 4096) & !3)),
        wanted: std::collections::HashMap::new(),
        capture: None,
        queue: None,
    });
    ARMED.store(s.is_some(), Ordering::Release);
    RECORDING.store(false, Ordering::Release);
}

/// Whether the diagnosis is on: lists then note their targets' resources.
pub fn armed() -> bool {
    ARMED.load(Ordering::Relaxed)
}

/// Whether a frame is being logged now.
pub fn recording() -> bool {
    RECORDING.load(Ordering::Relaxed)
}

fn with_capture(f: impl FnOnce(&mut Capture)) {
    let _scope = owner_scope(Owner::Telemetry);
    if let Some(c) = lock().as_mut().and_then(|d| d.capture.as_mut()) {
        f(c);
    }
}

fn push(c: &mut Capture, e: Event) {
    if c.events.len() < MOST_EVENTS {
        c.events.push(e);
    } else {
        c.lost_events += 1;
    }
}

/// A draw or dispatch the list `list` recorded, or didn't, with its programs and targets.
pub fn call(
    list: usize,
    kind: &'static str,
    result: &Result<(), (Hresult, String)>,
    programs: Vec<u64>,
    targets: Vec<usize>,
    depth: Option<usize>,
) {
    let outcome = match result {
        Ok(()) => Outcome::Ran,
        Err((super::compile::COMPILING, why)) => Outcome::Compiling(why.clone()),
        Err((super::compile::RAYS_OFF, _)) => Outcome::RaysOff,
        Err((hr, why)) => Outcome::Dropped(format!("{hr:#010x} {}", why.chars().take(160).collect::<String>())),
    };
    with_capture(|c| push(c, Event::Call { list, kind, outcome, programs, targets, depth }));
}

/// A clear of `resource`'s view.
pub fn clear(list: usize, what: &'static str, resource: usize, value: [f32; 4]) {
    if recording() {
        with_capture(|c| push(c, Event::Clear { list, what, resource, value }));
    }
}

/// A PIX event begun (`Some(true)`), ended (`Some(false)`) or a marker (`None`), with its payload.
pub fn pix(list: usize, begin: Option<bool>, payload: &[u8]) {
    if recording() {
        let text = pix_text(payload);
        with_capture(|c| push(c, Event::Pix { list, begin, text }));
    }
}

/// A list reset for a new recording: its events after this are another recording's.
pub fn reset(list: usize) {
    if recording() {
        with_capture(|c| push(c, Event::Reset { list }));
    }
}

/// `ExecuteCommandLists` on a queue, with the watched title memory as the GPU's work done by now left it.
pub fn execute(queue: usize, kind: &'static str, lists: Vec<usize>) {
    if !recording() {
        return;
    }
    let _scope = owner_scope(Owner::Telemetry);
    let mut s = lock();
    let Some(d) = s.as_mut() else { return };
    let watched = d.watch.map(|(at, n)| watched(at, n));
    if let Some(c) = d.capture.as_mut() {
        push(c, Event::Execute { queue, kind, lists, watched });
    }
}

/// The `n` bytes of title memory at `at` as dwords, read on the CPU.
fn watched(at: u64, n: u32) -> Result<Vec<u32>, &'static str> {
    let end = at.checked_add(u64::from(n)).ok_or("past the address space")?;
    if !at.is_multiple_of(4) || !xsemu_memory::gpu_visible::all(at..end) {
        return Err("not title memory the GPU may reach, or not dword aligned");
    }
    // SAFETY: committed title memory (the title gave the GPU access to all of it), read a dword at a time as it changes.
    Ok((0..u64::from(n / 4)).map(|k| unsafe { ((at + 4 * k) as *const u32).read_volatile() }).collect())
}

/// The dword of title memory at `at`, read on the CPU, where the title gave the GPU access to it.
pub fn title_word(at: u64) -> Option<u32> {
    watched(at, 4).ok()?.first().copied()
}

/// Whether the calls of a pipeline running `programs` have their buffers copied (`gpu.frame_diag_buffers_of`).
pub fn wants_buffers(programs: impl IntoIterator<Item = u64>) -> bool {
    if !recording() {
        return false;
    }
    let of = lock().as_ref().map_or([0; 2], |d| d.buffers_of);
    of != [0; 2] && programs.into_iter().any(|p| of.iter().any(|&o| o != 0 && (p >> 32) as u32 == o))
}

/// A buffer a call binds, for [`buffers`]: its title address and size, and the host buffer pieces under its first
/// [`buffer_bytes`] with the title memory heap they hold open, or why there are none.
pub type Bound = (u64, u64, Result<(Vec<(ID3D12Resource, u64, u64)>, Option<std::sync::Arc<super::resource::Chunk>>), String>);

/// The most bytes of a bound buffer [`buffers`] copies.
pub fn buffer_bytes(bytes: u64) -> u64 {
    bytes.min(lock().as_ref().map_or(0, |d| d.buffer_bytes))
}

/// Copies the first bytes of each buffer the call `l` just recorded for list `list` binds, after a global barrier, so
/// they are what the call left there.
pub fn buffers(device: &ID3D12Device, l: &ID3D12GraphicsCommandList, list: usize, bound: Vec<Bound>) {
    let _scope = owner_scope(Owner::Telemetry);
    let mut s = lock();
    let Some(d) = s.as_mut() else { return };
    let most = d.buffer_bytes;
    let Some(c) = d.capture.as_mut() else { return };
    let enhanced = super::commands::enhanced(l);
    let mut fenced = false;
    for (address, bytes, spans) in bound {
        let copy = match (spans, &enhanced) {
            (Err(why), _) => Err(why),
            (Ok(_), None) => Err("the host has no enhanced barriers, which the copy needs".into()),
            (Ok(_), Some(_)) if c.buffers.len() >= MOST_BUFFERS => Err(format!("past the {MOST_BUFFERS} buffer copies a frame takes")),
            (Ok((pieces, chunk)), Some(l7)) => {
                let len = pieces.iter().map(|p| p.2).sum::<u64>().min(most) & !3;
                match slot(device, c, len) {
                    Err(why) => Err(why),
                    Ok((pool, offset)) => {
                        let to = c.pools[pool].0.clone();
                        // SAFETY: a recording host list; the pieces and the readback buffer are held until the drain.
                        unsafe {
                            if !fenced {
                                l7.Barrier(&[everything()]);
                                fenced = true;
                            }
                            let mut at = 0;
                            for (host, from, n) in &pieces {
                                let n = (*n).min(len - at);
                                if n == 0 {
                                    break;
                                }
                                l.CopyBufferRegion(&to, offset + at, host, *from, n);
                                at += n;
                            }
                        }
                        c.held.extend(pieces.into_iter().map(|p| p.0));
                        c.chunks.extend(chunk);
                        c.buffers.push(BufferCopy { pool, offset, len });
                        Ok(c.buffers.len() - 1)
                    }
                }
            }
        };
        push(c, Event::Buffer { list, address, bytes, copy });
    }
    if let (true, Some(l7)) = (fenced, &enhanced) {
        // SAFETY: a recording host list.
        unsafe { l7.Barrier(&[everything()]) };
    }
}

/// A global barrier between all work before and after it.
fn everything() -> D3D12_BARRIER_GROUP {
    static GLOBAL: D3D12_GLOBAL_BARRIER = D3D12_GLOBAL_BARRIER {
        SyncBefore: D3D12_BARRIER_SYNC_ALL,
        SyncAfter: D3D12_BARRIER_SYNC_ALL,
        AccessBefore: D3D12_BARRIER_ACCESS_COMMON,
        AccessAfter: D3D12_BARRIER_ACCESS_COMMON,
    };
    D3D12_BARRIER_GROUP { Type: D3D12_BARRIER_TYPE_GLOBAL, NumBarriers: 1, Anonymous: D3D12_BARRIER_GROUP_0 { pGlobalBarriers: &GLOBAL } }
}

/// Room for `len` bytes (8 or more) in the capture's readback buffers, its first and last words set to [`SENTINEL`].
fn slot(device: &ID3D12Device, c: &mut Capture, len: u64) -> Result<(usize, u64), String> {
    if len < 8 {
        return Err("under 8 bytes".into());
    }
    if c.pools.is_empty() || c.pool_used + len > POOL_BYTES {
        let buffer = crate::d3d::buffer(device, D3D12_HEAP_TYPE_READBACK, POOL_BYTES, D3D12_RESOURCE_STATE_COPY_DEST)
            .map_err(|e| format!("no readback buffer: {e}"))?;
        c.pools.push((buffer, charge(Owner::Telemetry, Domain::Ram, POOL_BYTES)));
        c.pool_used = 0;
    }
    let (pool, offset) = (c.pools.len() - 1, c.pool_used);
    let buffer = &c.pools[pool].0;
    let mut p = std::ptr::null_mut();
    // SAFETY: a readback buffer of POOL_BYTES, mapped and written at the slot's ends, which no recorded copy writes yet.
    unsafe {
        if buffer.Map(0, Some(&D3D12_RANGE { Begin: 0, End: 0 }), Some(&mut p)).is_err() || p.is_null() {
            return Err("the readback buffer couldn't be mapped".into());
        }
        let base = p.cast::<u8>().add(offset as usize);
        base.cast::<u32>().write_unaligned(SENTINEL);
        base.add(len as usize - 4).cast::<u32>().write_unaligned(SENTINEL);
        buffer.Unmap(0, Some(&D3D12_RANGE { Begin: offset as usize, End: (offset + len) as usize }));
    }
    c.pool_used += len;
    Ok((pool, offset))
}

fn transition(r: &ID3D12Resource, before: i32, after: i32) -> D3D12_RESOURCE_BARRIER {
    D3D12_RESOURCE_BARRIER {
        Type: D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        Flags: D3D12_RESOURCE_BARRIER_FLAG_NONE,
        Anonymous: D3D12_RESOURCE_BARRIER_0 {
            Transition: ManuallyDrop::new(D3D12_RESOURCE_TRANSITION_BARRIER {
                // SAFETY: a bitwise copy without AddRef, used while `r` lives and never dropped as an owner.
                pResource: unsafe { std::mem::transmute_copy(r) },
                Subresource: 0,
                StateBefore: D3D12_RESOURCE_STATES(before),
                StateAfter: D3D12_RESOURCE_STATES(after),
            }),
        },
    }
}

/// A readback buffer for `r`'s first subresource, its first and last words set to [`SENTINEL`].
fn readback(
    device: &ID3D12Device,
    r: &ID3D12Resource,
) -> Result<(ID3D12Resource, D3D12_PLACED_SUBRESOURCE_FOOTPRINT, u64, D3D12_RESOURCE_DESC), String> {
    // SAFETY: a live resource.
    let desc = unsafe { r.GetDesc() };
    if desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER || desc.SampleDesc.Count > 1 {
        return Err("a buffer or multisampled".into());
    }
    let mut footprint = D3D12_PLACED_SUBRESOURCE_FOOTPRINT::default();
    let mut total = 0u64;
    // SAFETY: a valid description and out pointers.
    unsafe { device.GetCopyableFootprints(&desc, 0, 1, 0, Some(&mut footprint), None, None, Some(&mut total)) };
    if total < 8 || total == u64::MAX {
        return Err(format!("no copyable footprint of 8 bytes or more (format {}, {total} bytes)", desc.Format.0));
    }
    let buffer = crate::d3d::buffer(device, D3D12_HEAP_TYPE_READBACK, total, D3D12_RESOURCE_STATE_COPY_DEST)
        .map_err(|e| format!("no readback buffer: {e}"))?;
    let mut p = std::ptr::null_mut();
    // SAFETY: a readback buffer of `total` bytes, mapped, written at both ends and unmapped.
    unsafe {
        if buffer.Map(0, Some(&D3D12_RANGE { Begin: 0, End: 0 }), Some(&mut p)).is_ok() && !p.is_null() {
            let words = p.cast::<u32>();
            let n = (total / 4) as usize;
            words.write_unaligned(SENTINEL);
            words.add(n - 1).write_unaligned(SENTINEL);
            buffer.Unmap(0, Some(&D3D12_RANGE { Begin: 0, End: total as usize }));
        }
    }
    Ok((buffer, footprint, total, desc))
}

fn copy_into(l: &ID3D12GraphicsCommandList, from: &ID3D12Resource, to: &ID3D12Resource, footprint: D3D12_PLACED_SUBRESOURCE_FOOTPRINT) {
    let dst = D3D12_TEXTURE_COPY_LOCATION {
        // SAFETY: borrowed without AddRef for the call.
        pResource: unsafe { std::mem::transmute_copy(to) },
        Type: D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
        Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 { PlacedFootprint: footprint },
    };
    let src = D3D12_TEXTURE_COPY_LOCATION {
        // SAFETY: as above.
        pResource: unsafe { std::mem::transmute_copy(from) },
        Type: D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
        Anonymous: D3D12_TEXTURE_COPY_LOCATION_0 { SubresourceIndex: 0 },
    };
    // SAFETY: a recording list, a texture in the copy source state and a readback buffer its footprint fits.
    unsafe { l.CopyTextureRegion(&dst, 0, 0, 0, &src, None) };
}

fn is_depth(format: DXGI_FORMAT) -> bool {
    matches!(format.0, 19 | 20 | 21 | 39 | 40 | 44 | 45 | 46 | 55)
}

/// After the host barriers `l` just recorded for list `list`: each texture one moved out of a write state, whole
/// or its first subresource, copied at this point.
///
/// A texture's state after them all is its last transition's after state; one the steps also copy (a depth target and
/// its shadow), one a split barrier moves, or one whose transitions name other subresources, is left alone.
pub fn after_barriers(
    device: &ID3D12Device,
    l: &ID3D12GraphicsCommandList,
    list: usize,
    barriers: &[&D3D12_RESOURCE_BARRIER],
    copied: &[usize],
) {
    struct Moved<'a> {
        r: &'a ID3D12Resource,
        wrote: Option<i32>,
        after: i32,
        plain: bool,
    }
    let mut moved: Vec<Moved> = Vec::new();
    for &b in barriers {
        if b.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION {
            continue;
        }
        // SAFETY: a transition barrier's union member.
        let t = unsafe { &b.Anonymous.Transition };
        let Some(r) = t.pResource.as_ref() else { continue };
        let id = windows::core::Interface::as_raw(r) as usize;
        let plain = b.Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE
            && (t.Subresource == 0 || t.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
            && !copied.contains(&id);
        let (before, after) = (t.StateBefore.0, t.StateAfter.0);
        let wrote = (before & WRITES != 0).then_some(before);
        match moved.iter_mut().find(|m| windows::core::Interface::as_raw(m.r) as usize == id) {
            Some(m) => {
                m.wrote = m.wrote.or(wrote);
                m.after = after;
                m.plain &= plain;
            }
            None => moved.push(Moved { r, wrote, after, plain }),
        }
    }
    with_capture(|c| {
        for m in &moved {
            let key = (list, windows::core::Interface::as_raw(m.r) as usize);
            if m.plain {
                c.states.insert(key, m.after);
            } else {
                c.states.remove(&key);
            }
        }
    });
    for m in moved {
        if let (Some(before), true) = (m.wrote, m.plain) {
            snap(device, l, list, m.r, before, m.after);
        }
    }
}

/// Copies each texture starting at one of `addresses`, which the call `l` just recorded for list `list` reads, from the
/// state it is in there, whatever its size.
pub fn inputs(device: &ID3D12Device, l: &ID3D12GraphicsCommandList, list: usize, mut addresses: Vec<u64>) {
    let _scope = owner_scope(Owner::Telemetry);
    addresses.sort_unstable();
    addresses.dedup();
    let mut s = lock();
    let Some(d) = s.as_mut() else { return };
    let Some(c) = d.capture.as_mut() else { return };
    for address in addresses {
        let Some(r) = super::resource::texture_at(address) else {
            push(c, Event::Input { list, address, resource: None, copy: Err("no live texture starts there".into()) });
            continue;
        };
        let id = windows::core::Interface::as_raw(r.inner.host()) as usize;
        let copy = input(device, l, list, c, r);
        if copy.as_ref().is_err_and(|why| why.starts_with(UNKNOWN_STATE)) {
            d.wanted.insert(id, address);
        }
        push(c, Event::Input { list, address, resource: Some(id), copy });
    }
}

const UNKNOWN_STATE: &str = "its state here isn't known";

fn input(
    device: &ID3D12Device,
    l: &ID3D12GraphicsCommandList,
    list: usize,
    c: &mut Capture,
    r: super::com::ComPtr<super::resource::Resource>,
) -> Result<usize, String> {
    let host = r.inner.host().clone();
    let id = windows::core::Interface::as_raw(&host) as usize;
    let state = c
        .states
        .get(&(list, id))
        .copied()
        .or_else(|| r.inner.fill.as_ref().and_then(|f| f.submitted(0)).map(|s| s.0))
        .ok_or_else(|| format!("{UNKNOWN_STATE}: no transition of the whole texture in this list, and not filled from title memory"))?;
    if c.inputs >= MOST_INPUTS {
        return Err(format!("past the {MOST_INPUTS} input copies a frame takes"));
    }
    let (buffer, footprint, bytes, desc) = readback(device, &host)?;
    if c.copy_bytes + bytes > MOST_BYTES {
        return Err(format!("past the {} MiB of copies", MOST_BYTES >> 20));
    }
    let moves = state & COPY_SOURCE == 0;
    // SAFETY: a recording list; the texture's first subresource is in `state` here, and is put back in it.
    unsafe {
        if moves {
            l.ResourceBarrier(&[transition(&host, state, COPY_SOURCE)]);
        }
        copy_into(l, &host, &buffer, footprint);
        if moves {
            l.ResourceBarrier(&[transition(&host, COPY_SOURCE, state)]);
        }
    }
    c.copy_bytes += bytes;
    c.inputs += 1;
    c.copies.push(Copy {
        resource: id,
        buffer,
        _charge: charge(Owner::Telemetry, Domain::Ram, bytes),
        footprint,
        bytes,
        format: desc.Format.0 as u32,
        width: desc.Width as u32,
        height: desc.Height,
        depth: is_depth(desc.Format),
        before: state,
        after: state,
        alias_9e5: false,
        input: true,
    });
    c.held.push(host);
    c.kept.0.push(r);
    Ok(c.copies.len() - 1)
}

fn snap(device: &ID3D12Device, l: &ID3D12GraphicsCommandList, list: usize, r: &ID3D12Resource, before: i32, after: i32) {
    let _scope = owner_scope(Owner::Telemetry);
    let mut s = lock();
    let Some(d) = s.as_mut() else { return };
    let min_size = d.min_size;
    let id = windows::core::Interface::as_raw(r) as usize;
    let wanted = d.wanted.get(&id).is_some_and(|&address| {
        super::resource::texture_at(address).is_some_and(|t| windows::core::Interface::as_raw(t.inner.host()) as usize == id)
    });
    let Some(c) = d.capture.as_mut() else { return };
    // SAFETY: a plain query of a live resource.
    let desc = unsafe { r.GetDesc() };
    let alias_9e5 = R32.contains(&(desc.Format.0 as u32)) && c.alias_hosts.contains(&id);
    if too_small(desc.Width, desc.Height, min_size) && !alias_9e5 && !wanted {
        return;
    }
    if wanted && c.inputs >= MOST_INPUTS {
        return;
    }
    if !wanted && c.copies.len() - c.inputs >= MOST_SNAPS {
        if !c.snaps_full {
            c.snaps_full = true;
            c.refused.push(format!("snapshots past the {MOST_SNAPS} a frame takes, from {id:#x} on"));
        }
        return;
    }
    if c.copies.iter().filter(|k| k.resource == id && !k.input).count() >= MOST_PER_TEXTURE {
        if c.refused.len() < 64 {
            c.refused.push(format!("{id:#x}: past the {MOST_PER_TEXTURE} snapshots of one texture a frame takes"));
        }
        return;
    }
    match readback(device, r) {
        Ok((buffer, footprint, bytes, desc)) if c.copy_bytes + bytes <= MOST_BYTES => {
            let moves = after & COPY_SOURCE == 0;
            // SAFETY: a recording list; the texture's first subresource is in `after` here, and is put back in it.
            unsafe {
                if moves {
                    l.ResourceBarrier(&[transition(r, after, COPY_SOURCE)]);
                }
                copy_into(l, r, &buffer, footprint);
                if moves {
                    l.ResourceBarrier(&[transition(r, COPY_SOURCE, after)]);
                }
            }
            c.copy_bytes += bytes;
            c.inputs += usize::from(wanted);
            let index = c.copies.len();
            c.copies.push(Copy {
                resource: id,
                buffer,
                _charge: charge(Owner::Telemetry, Domain::Ram, bytes),
                footprint,
                bytes,
                format: desc.Format.0 as u32,
                width: desc.Width as u32,
                height: desc.Height,
                depth: is_depth(desc.Format),
                before,
                after,
                alias_9e5,
                input: false,
            });
            push(c, Event::Snap { list, index });
        }
        Ok(_) => c.refused.push(format!("{id:#x}: past the {} MiB of copies", MOST_BYTES >> 20)),
        Err(why) => {
            if c.refused.len() < 64 {
                c.refused.push(format!("{id:#x}: {why}"));
            }
        }
    }
}

/// `PresentX` on queue `queue` of `planes`, the queue's work before it done once `fence` reaches `value`: opens a
/// frame when one is due, or closes the open one, copies its planes and hands it to the drain thread.
///
/// Called after the present is queued; once it closes a frame it returns only when its planes are copied (or after
/// 10 s), so the title can't render into them again before.
pub fn present(device: &ID3D12Device, queue: usize, planes: &[ID3D12Resource], fence: &ID3D12Fence, value: u64) {
    if !armed() {
        return;
    }
    let _scope = owner_scope(Owner::Telemetry);
    let Some((done, n)) = open_or_close(device, queue, planes, fence, value) else { return };
    let deadline = Instant::now() + Duration::from_secs(10);
    // SAFETY: a live fence.
    while unsafe { done.GetCompletedValue() } < n && Instant::now() < deadline {
        std::thread::sleep(Duration::from_millis(1));
    }
}

fn open_or_close(
    device: &ID3D12Device,
    queue: usize,
    planes: &[ID3D12Resource],
    fence: &ID3D12Fence,
    value: u64,
) -> Option<(ID3D12Fence, u64)> {
    let mut s = lock();
    let d = s.as_mut()?;
    match d.capture.take() {
        None => {
            let at = d.start.elapsed();
            if d.left == 0 || at < d.next {
                return None;
            }
            d.taken += 1;
            d.capture = Some(Capture {
                number: d.taken,
                at,
                queue,
                events: Vec::new(),
                copies: Vec::new(),
                planes: Vec::new(),
                copy_bytes: 0,
                pools: Vec::new(),
                pool_used: 0,
                buffers: Vec::new(),
                held: Vec::new(),
                chunks: Vec::new(),
                aliases: Vec::new(),
                alias_hosts: alias_hosts(),
                kept: Kept::default(),
                states: std::collections::HashMap::new(),
                inputs: 0,
                snaps_full: false,
                refused: Vec::new(),
                lost_events: 0,
                presents: 0,
            });
            RECORDING.store(true, Ordering::Release);
            eprintln!("xsemu-core: gpu.frame_diag: frame {} opened at {:.1} s", d.taken, at.as_secs_f64());
            None
        }
        Some(c) if c.queue != queue => {
            d.capture = Some(c);
            None
        }
        Some(mut c) if c.presents == 0 => {
            c.presents = 1;
            push(&mut c, Event::Started);
            d.capture = Some(c);
            None
        }
        Some(mut c) => {
            RECORDING.store(false, Ordering::Release);
            d.left -= 1;
            d.next = d.start.elapsed() + d.every.max(Duration::from_secs(1));
            if d.left == 0 {
                ARMED.store(false, Ordering::Release);
            }
            let done = copy_planes(device, d, &mut c, planes, fence, value);
            let folder = d.folder.join(format!("frame-{}", c.number));
            let name = format!("gpu.frame-diag-{}", c.number);
            let drained = done.clone();
            let buffers = readbacks(&c);
            let sources = (c.held.clone(), c.chunks.clone(), Kept(c.kept.0.clone()));
            if let Err(e) = spawn(&name, Role::Telemetry, move || drain(c, folder, drained)) {
                eprintln!("xsemu-core: gpu.frame_diag: no drain thread: {e}");
                keep(buffers);
                std::mem::forget(sources);
            }
            done
        }
    }
}

/// The host textures other than the R9G9B9E5 ones at the addresses of live R9G9B9E5 textures.
fn alias_hosts() -> Vec<usize> {
    super::resource::sharing_address(RGB9E5, MOST_ALIAS_GROUPS)
        .into_iter()
        .flat_map(|(_, group)| group)
        .filter(|r| r.inner.desc.Format.0 as u32 != RGB9E5)
        .map(|r| windows::core::Interface::as_raw(r.inner.host()) as usize)
        .collect()
}

/// Every readback buffer of the capture with its bytes.
fn readbacks(c: &Capture) -> Vec<(ID3D12Resource, u64)> {
    let copies = c.copies.iter().chain(&c.planes).chain(c.aliases.iter().map(|(_, k)| k)).map(|k| (k.buffer.clone(), k.bytes));
    copies.chain(c.pools.iter().map(|(b, _)| (b.clone(), POOL_BYTES))).collect()
}

/// Copies the planes, and each live R9G9B9E5 texture with the textures at its address, on the diagnosis's own queue
/// once the title's queue reaches `value`; the fence and value the copy signals when done.
fn copy_planes(
    device: &ID3D12Device,
    d: &mut Diag,
    c: &mut Capture,
    planes: &[ID3D12Resource],
    fence: &ID3D12Fence,
    value: u64,
) -> Option<(ID3D12Fence, u64)> {
    if d.queue.is_none() {
        let desc = D3D12_COMMAND_QUEUE_DESC { Type: D3D12_COMMAND_LIST_TYPE_DIRECT, ..Default::default() };
        // SAFETY: a valid description.
        let q: windows::core::Result<ID3D12CommandQueue> = unsafe { device.CreateCommandQueue(&desc) };
        // SAFETY: as above.
        let f: windows::core::Result<ID3D12Fence> = unsafe { device.CreateFence(0, D3D12_FENCE_FLAG_NONE) };
        match (q, f) {
            (Ok(q), Ok(f)) => d.queue = Some((q, f, 0)),
            (Err(e), _) | (_, Err(e)) => {
                c.refused.push(format!("planes: no queue of its own ({e})"));
                return None;
            }
        }
    }
    let (q, f, n) = d.queue.as_mut()?;
    // SAFETY: valid arguments; the allocator and list live until the drain has waited for the copy.
    let made = unsafe {
        device.CreateCommandAllocator::<ID3D12CommandAllocator>(D3D12_COMMAND_LIST_TYPE_DIRECT).and_then(|a| {
            device.CreateCommandList::<_, _, ID3D12GraphicsCommandList>(0, D3D12_COMMAND_LIST_TYPE_DIRECT, &a, None).map(|l| (a, l))
        })
    };
    let (allocator, l) = match made {
        Ok(v) => v,
        Err(e) => {
            c.refused.push(format!("planes: no list ({e})"));
            return None;
        }
    };
    for r in planes {
        match readback(device, r) {
            Ok((buffer, footprint, bytes, desc)) => {
                copy_into(&l, r, &buffer, footprint);
                c.planes.push(Copy {
                    resource: windows::core::Interface::as_raw(r) as usize,
                    buffer,
                    _charge: charge(Owner::Telemetry, Domain::Ram, bytes),
                    footprint,
                    bytes,
                    format: desc.Format.0 as u32,
                    width: desc.Width as u32,
                    height: desc.Height,
                    depth: false,
                    before: 0,
                    after: 0,
                    alias_9e5: false,
                    input: false,
                });
            }
            Err(why) => c.refused.push(format!("plane: {why}")),
        }
    }
    for (address, group) in super::resource::sharing_address(RGB9E5, MOST_ALIAS_GROUPS) {
        for r in group {
            let host = r.inner.host().clone();
            let Some(before) = r.inner.fill.as_ref().and_then(|f| f.submitted(0)).map(|s| s.0) else {
                c.refused.push(format!(
                    "{address:#x} (format {}): not filled from title memory, so its state at the close isn't known; copied when it leaves a write state",
                    r.inner.desc.Format.0
                ));
                continue;
            };
            match readback(device, &host) {
                Ok((buffer, footprint, bytes, desc)) => {
                    let moves = before != 0 && before & COPY_SOURCE == 0;
                    // SAFETY: a recording list; the texture's first subresource is in `before` as the title's submitted
                    // transitions left it (or common, which a copy promotes from), and is put back in it; it and its
                    // backing are held until the drain.
                    unsafe {
                        if moves {
                            l.ResourceBarrier(&[transition(&host, before, COPY_SOURCE)]);
                        }
                        copy_into(&l, &host, &buffer, footprint);
                        if moves {
                            l.ResourceBarrier(&[transition(&host, COPY_SOURCE, before)]);
                        }
                    }
                    c.aliases.push((
                        address,
                        Copy {
                            resource: windows::core::Interface::as_raw(&host) as usize,
                            buffer,
                            _charge: charge(Owner::Telemetry, Domain::Ram, bytes),
                            footprint,
                            bytes,
                            format: r.inner.desc.Format.0 as u32,
                            width: desc.Width as u32,
                            height: desc.Height,
                            depth: false,
                            before,
                            after: before,
                            alias_9e5: false,
                            input: false,
                        },
                    ));
                    c.held.push(host);
                    c.kept.0.push(r);
                }
                Err(why) => c.refused.push(format!("{address:#x} (format {}): {why}", r.inner.desc.Format.0)),
            }
        }
    }
    *n += 1;
    // SAFETY: a recorded list, executed after the title's queue reaches `value`; the planes are in the common state
    // they were presented in, which a copy promotes from.
    unsafe {
        let _ = l.Close();
        let _ = q.Wait(fence, value);
        q.ExecuteCommandLists(&[Some(windows::core::Interface::cast::<ID3D12CommandList>(&l).ok()?)]);
        let _ = q.Signal(&*f, *n);
    }
    std::mem::forget((allocator, l));
    Some((f.clone(), *n))
}

/// Keeps readback buffers, and their charges, for the rest of the process: their lists may still run and write them.
fn keep(buffers: Vec<(ID3D12Resource, u64)>) {
    for (buffer, bytes) in buffers {
        std::mem::forget((buffer, charge(Owner::Telemetry, Domain::Ram, bytes)));
    }
}

/// The copy's bytes, or why there are none. A copy whose list hasn't run is waited for until `deadline`, shared by the
/// whole drain; one that still hasn't is kept alive, and charged, for the rest of the process, since its list may run
/// later and write it.
fn read(c: &Copy, deadline: Instant) -> Result<Vec<u8>, &'static str> {
    loop {
        match read_once(c) {
            Err(NOT_RUN) if Instant::now() < deadline => std::thread::sleep(Duration::from_millis(250)),
            Err(NOT_RUN) => {
                keep(vec![(c.buffer.clone(), c.bytes)]);
                return Err(NOT_RUN);
            }
            r => return r,
        }
    }
}

const NOT_RUN: &str = "not run (its list hadn't executed by the drain's deadline; its buffer is kept)";

/// The copy's bytes once both its first and last words have been written over.
fn read_once(c: &Copy) -> Result<Vec<u8>, &'static str> {
    let mut p = std::ptr::null_mut();
    let n = c.bytes as usize;
    // SAFETY: a readback buffer of `c.bytes` (8 or more) bytes, mapped for reading and unmapped; the GPU is done with
    // it once neither end holds the sentinel.
    unsafe {
        c.buffer.Map(0, Some(&D3D12_RANGE { Begin: 0, End: n }), Some(&mut p)).map_err(|_| "map failed")?;
        let base = p.cast::<u8>();
        let first = base.cast::<u32>().read_unaligned();
        let last = base.add(n / 4 * 4 - 4).cast::<u32>().read_unaligned();
        let bytes = (first != SENTINEL && last != SENTINEL).then(|| std::slice::from_raw_parts(base, n).to_vec());
        c.buffer.Unmap(0, Some(&D3D12_RANGE { Begin: 0, End: 0 }));
        bytes.ok_or(NOT_RUN)
    }
}

/// One copy as a line, its thumbnail written as `name`.png.
fn describe(c: &Copy, folder: &std::path::Path, name: &str, deadline: Instant) -> String {
    describe_as(c, folder, name, deadline, None)
}

/// [`describe`], its texels read as the DXGI format `as_format` when given.
fn describe_as(c: &Copy, folder: &std::path::Path, name: &str, deadline: Instant, as_format: Option<u32>) -> String {
    let fmt = as_format.unwrap_or(c.footprint.Footprint.Format.0 as u32);
    let mut line = format!("{name}: {:#x} {}x{} format {} (footprint {fmt})", c.resource, c.width, c.height, c.format);
    let bytes = match read(c, deadline) {
        Ok(b) => b,
        Err(why) => return line + &format!(": {why}"),
    };
    let Some(layout) = Layout::of(fmt).or_else(|| Layout::of(c.format)) else { return line + ": format not read" };
    let picture = Picture {
        layout,
        bytes: &bytes[c.footprint.Offset as usize..],
        pitch: c.footprint.Footprint.RowPitch as usize,
        width: c.footprint.Footprint.Width.min(c.width),
        height: c.footprint.Footprint.Height.min(c.height),
        depth: c.depth,
    };
    let Some(summary) = picture.summary() else { return line + ": short read" };
    let (w, h, rgba) = picture.thumbnail(&summary, 320);
    if let Some(data) = png(w, h, &rgba) {
        let _ = std::fs::write(folder.join(format!("{name}.png")), data);
    }
    let _ = write!(line, ": {}{}", if summary.black() { "BLACK " } else { "" }, summary.line());
    line
}

fn outcome_label(o: &Outcome) -> String {
    match o {
        Outcome::Ran => "ran".to_string(),
        Outcome::Compiling(why) => format!("skipped ({why})"),
        Outcome::RaysOff => "skipped (rays off)".to_string(),
        Outcome::Dropped(why) => why.clone(),
    }
}

/// Waits for the copies, then writes the frame.
fn drain(c: Capture, folder: PathBuf, planes_done: Option<(ID3D12Fence, u64)>) {
    let _scope = owner_scope(Owner::Telemetry);
    let mut planes_ran = true;
    if let Some((fence, value)) = &planes_done {
        let deadline = Instant::now() + Duration::from_secs(20);
        // SAFETY: a live fence.
        while unsafe { fence.GetCompletedValue() } < *value && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(50));
        }
        // SAFETY: as above.
        planes_ran = unsafe { fence.GetCompletedValue() } >= *value;
    }
    let deadline = Instant::now() + Duration::from_secs(15);
    if let Err(e) = std::fs::create_dir_all(&folder) {
        eprintln!("xsemu-core: gpu.frame_diag: {}: {e}", folder.display());
        keep(readbacks(&c));
        std::mem::forget((c.held, c.chunks, c.kept));
        return;
    }
    let mut out = String::new();
    let _ = writeln!(
        out,
        "frame {} opened at {:.1} s on queue {:#x}; {} events ({} lost), {} copies ({} MiB)",
        c.number,
        c.at.as_secs_f64(),
        c.queue,
        c.events.len(),
        c.lost_events,
        c.copies.len(),
        c.copy_bytes >> 20
    );
    let _ = writeln!(out, "\n== presented planes");
    let mut black_planes = 0;
    let mut not_run = 0;
    for (k, p) in c.planes.iter().enumerate() {
        let line = describe(p, &folder, &format!("plane-{k}"), deadline);
        black_planes += usize::from(line.contains("BLACK"));
        not_run += usize::from(line.contains(NOT_RUN));
        let _ = writeln!(out, "{line}");
    }
    let lines: Vec<String> = c
        .copies
        .iter()
        .enumerate()
        .map(|(k, cp)| {
            let line = describe(cp, &folder, &format!("copy-{k:03}"), deadline);
            if !cp.alias_9e5 {
                return line;
            }
            let as_9e5 = describe_as(cp, &folder, &format!("copy-{k:03}-as-9e5"), deadline, Some(RGB9E5));
            format!("{line}; placed where an R9G9B9E5 texture is, read as one: {as_9e5}")
        })
        .collect();
    not_run += lines.iter().filter(|l| l.contains(NOT_RUN)).count();
    let (buffers, buffers_run) = read_buffers(&c, deadline);
    let mut totals = std::collections::BTreeMap::<String, u64>::new();

    let _ = writeln!(out, "\n== submits, in order");
    let mut executed = Vec::new();
    let mut started = false;
    for e in &c.events {
        match e {
            Event::Started => {
                started = true;
                let _ = writeln!(out, "-- the frame diagnosed starts here: the submits below are its own --");
            }
            Event::Execute { queue, kind, lists, watched } => {
                let names = lists.iter().map(|l| format!("{l:#x}")).collect::<Vec<_>>().join(" ");
                let _ = writeln!(out, "queue {queue:#x} ({kind}): lists {names}");
                match watched {
                    Some(Ok(words)) => {
                        let _ = writeln!(out, "  watched, as the GPU's work done by then left it: {}", hex(words));
                    }
                    Some(Err(why)) => {
                        let _ = writeln!(out, "  watched: {why}");
                    }
                    None => {}
                }
                if started {
                    executed.extend(lists.iter().copied());
                }
            }
            _ => {}
        }
    }
    for e in &c.events {
        if let Event::Call { list, kind, outcome, .. } = e
            && executed.contains(list)
        {
            *totals.entry(format!("{kind} {}", outcome_label(outcome))).or_default() += 1;
        }
    }
    let _ = writeln!(out, "\n== calls the frame's lists recorded in the window");
    for (k, n) in &totals {
        let _ = writeln!(out, "{n:>8} {k}");
    }
    let mut lists: Vec<usize> = executed.clone();
    for e in &c.events {
        let l = match e {
            Event::Call { list, .. }
            | Event::Clear { list, .. }
            | Event::Pix { list, .. }
            | Event::Snap { list, .. }
            | Event::Buffer { list, .. }
            | Event::Input { list, .. }
            | Event::Reset { list } => *list,
            Event::Execute { .. } | Event::Started => continue,
        };
        if !lists.contains(&l) {
            lists.push(l);
        }
    }
    for l in lists {
        let note = if executed.contains(&l) { "executed in the frame" } else { "recorded in the frame, not executed in it" };
        let _ = writeln!(out, "\n== list {l:#x} ({note})");
        walk(&mut out, &c, l, &lines, &buffers);
    }
    if !c.aliases.is_empty() {
        let _ = writeln!(out, "\n== R9G9B9E5 textures and the textures placed at their addresses, at the frame's close");
        for (k, (address, cp)) in c.aliases.iter().enumerate() {
            let name = format!("alias-{k:02}");
            let line = describe(cp, &folder, &name, deadline);
            not_run += usize::from(line.contains(NOT_RUN));
            let _ = writeln!(out, "{address:#x} {line}");
            if R32.contains(&cp.format) {
                let _ = writeln!(out, "{address:#x} {}", describe_as(cp, &folder, &format!("{name}-as-9e5"), deadline, Some(RGB9E5)));
            }
        }
    }
    if !c.refused.is_empty() {
        let _ = writeln!(out, "\n== not copied");
        for r in &c.refused {
            let _ = writeln!(out, "{r}");
        }
    }
    let _ = std::fs::write(folder.join("frame.txt"), &out);
    if buffers_run && planes_ran && not_run == 0 {
        drop((c.held, c.chunks, c.kept));
    } else {
        std::mem::forget((c.held, c.chunks, c.kept));
    }
    if !buffers_run {
        keep(c.pools.iter().map(|(b, _)| (b.clone(), POOL_BYTES)).collect());
    }
    let black = c.copies.len() - lines.iter().filter(|l| !l.contains("BLACK")).count();
    eprintln!(
        "xsemu-core: gpu.frame_diag: frame {} written: {} planes ({} black), {} copies ({} black), {} calls",
        c.number,
        c.planes.len(),
        black_planes,
        c.copies.len(),
        black,
        totals.values().sum::<u64>()
    );
}

/// Each buffer copy's dwords, or why there are none, and whether every one ran: the GPU is then done with what they
/// read.
fn read_buffers(c: &Capture, deadline: Instant) -> (Vec<Result<Vec<u32>, &'static str>>, bool) {
    let mut pools: Vec<Option<Vec<u8>>> = vec![None; c.pools.len()];
    let mut all = true;
    let words = c
        .buffers
        .iter()
        .map(|b| {
            let read = |bytes: &[u8]| {
                let s = &bytes[b.offset as usize..(b.offset + b.len) as usize];
                let w: Vec<u32> = s.as_chunks::<4>().0.iter().map(|d| u32::from_le_bytes(*d)).collect();
                (w.first() != Some(&SENTINEL) && w.last() != Some(&SENTINEL)).then_some(w)
            };
            loop {
                if pools[b.pool].is_none() {
                    let Some(bytes) = mapped(&c.pools[b.pool].0) else {
                        all = false;
                        return Err("map failed");
                    };
                    pools[b.pool] = Some(bytes);
                }
                if let Some(w) = pools[b.pool].as_deref().and_then(read) {
                    return Ok(w);
                }
                if Instant::now() >= deadline {
                    all = false;
                    return Err(NOT_RUN);
                }
                std::thread::sleep(Duration::from_millis(250));
                pools[b.pool] = None;
            }
        })
        .collect();
    (words, all)
}

/// A readback buffer's bytes as they are now, or none when it can't be mapped.
fn mapped(buffer: &ID3D12Resource) -> Option<Vec<u8>> {
    let mut p = std::ptr::null_mut();
    // SAFETY: a readback buffer of POOL_BYTES, mapped for reading and unmapped.
    unsafe {
        if buffer.Map(0, Some(&D3D12_RANGE { Begin: 0, End: POOL_BYTES as usize }), Some(&mut p)).is_err() || p.is_null() {
            return None;
        }
        let bytes = std::slice::from_raw_parts(p.cast::<u8>(), POOL_BYTES as usize).to_vec();
        buffer.Unmap(0, Some(&D3D12_RANGE { Begin: 0, End: 0 }));
        Some(bytes)
    }
}

/// Dwords as hex, eight to a group.
fn hex(words: &[u32]) -> String {
    words.chunks(8).map(|g| g.iter().map(|w| format!("{w:08x}")).collect::<Vec<_>>().join(" ")).collect::<Vec<_>>().join(" | ")
}

/// The last copy of host texture `resource` at a transition out of a write state before event `upto`, as its line.
fn last_snap(c: &Capture, upto: usize, resource: usize, lines: &[String]) -> String {
    c.events[..upto]
        .iter()
        .rev()
        .find_map(|e| match e {
            Event::Snap { list, index } if c.copies[*index].resource == resource => {
                Some(format!("its last copy before this, in list {list:#x}: {}", lines.get(*index).map_or("", String::as_str)))
            }
            _ => None,
        })
        .unwrap_or_else(|| "no copy of it before this in the frame (the frames after this one copy it as it leaves a write state)".into())
}

/// The last draw before event `upto` that wrote host texture `resource` as a target or depth target, with its outcome.
fn last_draw(c: &Capture, upto: usize, resource: usize) -> String {
    c.events[..upto]
        .iter()
        .rev()
        .find_map(|e| match e {
            Event::Call { list, kind, outcome, programs, targets, depth } if targets.contains(&resource) || *depth == Some(resource) => {
                let progs = programs.iter().map(|p| format!("{p:016x}")).collect::<Vec<_>>().join("+");
                Some(format!("a {kind} [{progs}] in list {list:#x}, {}", outcome_label(outcome)))
            }
            _ => None,
        })
        .unwrap_or_else(|| "no draw in the frame (a dispatch, a copy or an earlier frame wrote it)".into())
}

/// One list's events in order, runs of the same call folded, with what was drawn into each copied texture since its
/// last copy.
fn walk(out: &mut String, c: &Capture, list: usize, lines: &[String], buffers: &[Result<Vec<u32>, &'static str>]) {
    #[derive(Default, Clone, Copy)]
    struct Tally {
        ran: u32,
        compiling: u32,
        rays: u32,
        dropped: u32,
    }
    let mut written = std::collections::HashMap::<usize, Tally>::new();
    let mut dispatches = Tally::default();
    let mut run: Option<(String, u32)> = None;
    let mut copied: Vec<String> = Vec::new();
    let flush_run = |out: &mut String, run: &mut Option<(String, u32)>| {
        if let Some((line, n)) = run.take() {
            let _ = writeln!(out, "  {n:>5} x {line}");
        }
    };
    let flush = |out: &mut String, run: &mut Option<(String, u32)>, copied: &mut Vec<String>| {
        flush_run(out, run);
        for line in copied.drain(..) {
            let _ = writeln!(out, "{line}");
        }
    };
    for (at, e) in c.events.iter().enumerate() {
        match e {
            Event::Call { list: l, kind, outcome, programs, targets, depth } if *l == list => {
                let tally = |t: &mut Tally| match outcome {
                    Outcome::Ran => t.ran += 1,
                    Outcome::Compiling(_) => t.compiling += 1,
                    Outcome::RaysOff => t.rays += 1,
                    Outcome::Dropped(_) => t.dropped += 1,
                };
                if kind.contains("dispatch") {
                    tally(&mut dispatches);
                }
                for r in targets.iter().chain(depth.iter()) {
                    tally(written.entry(*r).or_default());
                }
                let progs = programs.iter().map(|p| format!("{p:016x}")).collect::<Vec<_>>().join("+");
                let tg = targets.iter().map(|t| format!("{t:#x}")).collect::<Vec<_>>().join(",");
                let line = format!(
                    "{kind} {} [{progs}] rt [{tg}] ds {}",
                    outcome_label(outcome),
                    depth.map_or("-".to_string(), |d| format!("{d:#x}"))
                );
                match &mut run {
                    Some((prev, n)) if *prev == line && copied.is_empty() => *n += 1,
                    _ => {
                        flush_run(out, &mut run);
                        run = Some((line, 1));
                    }
                }
                if !copied.is_empty() {
                    flush(out, &mut run, &mut copied);
                }
            }
            Event::Clear { list: l, what, resource, value } if *l == list => {
                flush(out, &mut run, &mut copied);
                let _ = writeln!(out, "  clear {what} {resource:#x} to {value:?}");
            }
            Event::Pix { list: l, begin, text } if *l == list => {
                flush(out, &mut run, &mut copied);
                let tag = match begin {
                    Some(true) => "begin",
                    Some(false) => "end",
                    None => "marker",
                };
                let _ = writeln!(out, "  pix {tag} {text}");
            }
            Event::Buffer { list: l, address, bytes, copy } if *l == list => {
                let read = match copy {
                    Ok(k) => match &buffers[*k] {
                        Ok(w) => {
                            let floats = w.iter().take(8).map(|&d| format!("{}", f32::from_bits(d))).collect::<Vec<_>>().join(" ");
                            format!("{} (as f32: {floats})", hex(w))
                        }
                        Err(why) => why.to_string(),
                    },
                    Err(why) => why.clone(),
                };
                copied.push(format!("        buffer {address:#x} ({bytes} bytes) after it: {read}"));
            }
            Event::Input { list: l, address, resource, copy } if *l == list => {
                let read = match copy {
                    Ok(k) => {
                        let cp = &c.copies[*k];
                        format!(
                            "{} (state {:#x}); last drawn into by {}",
                            lines.get(*k).map_or("", String::as_str),
                            cp.before,
                            last_draw(c, at, cp.resource)
                        )
                    }
                    Err(why) => match resource {
                        Some(id) => format!("{why}; {}; last drawn into by {}", last_snap(c, at, *id, lines), last_draw(c, at, *id)),
                        None => why.clone(),
                    },
                };
                copied.push(format!("        texture {address:#x} it reads: {read}"));
            }
            Event::Reset { list: l } if *l == list => {
                flush(out, &mut run, &mut copied);
                let _ = writeln!(out, "  -- reset: a new recording of this list (each submit of it above ran the recording before it) --");
            }
            Event::Snap { list: l, index } if *l == list => {
                flush(out, &mut run, &mut copied);
                let cp = &c.copies[*index];
                let t = written.remove(&cp.resource).unwrap_or_default();
                let _ = writeln!(
                    out,
                    "  >> {} (state {:#x} -> {:#x}); drawn into since: {} ran, {} compiling, {} rays off, {} dropped; dispatches in the list since: {} ran, {} compiling, {} rays off, {} dropped",
                    lines.get(*index).map_or("", String::as_str),
                    cp.before,
                    cp.after,
                    t.ran,
                    t.compiling,
                    t.rays,
                    t.dropped,
                    dispatches.ran,
                    dispatches.compiling,
                    dispatches.rays,
                    dispatches.dropped
                );
                dispatches = Tally::default();
            }
            _ => {}
        }
    }
    flush(out, &mut run, &mut copied);
}
