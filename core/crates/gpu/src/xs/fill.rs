//! Placed textures on title memory filled from the title's tiled bytes. A texture the title
//! samples lives in VRAM, laid out the host's way; the title wrote it into its own memory in the
//! console's layout. At the title's next submit after a texture is placed, and after any submit
//! that follows a write to its pages (`xsemu_memory::watch`), its bytes are untiled on the CPU into
//! an upload buffer and copied into the host texture on the Core's own queue, which every queue's
//! submits wait for until it's done. The copy starts from the state the title's submitted
//! transitions left each subresource in ([`Tracked`]) and puts it back. A volume's subresources are its mips, each
//! untiled slice by slice. Render targets, depth and UAV textures are GPU-only: their pages are never read. Under
//! `gpu.untile_on_gpu`, a 2D texture whose bytes one host heap over title memory holds is untiled on the GPU instead,
//! read in place ([`untile_gpu`](super::untile_gpu)); the CPU untile stays for the rest.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::ffi::c_void;
use std::ops::Range;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, OnceLock, Weak};
use std::time::Instant;

use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::System::Diagnostics::Debug::ReadProcessMemory;
use windows::Win32::System::Memory::{MEM_COMMIT, MEMORY_BASIC_INFORMATION, PAGE_GUARD, PAGE_NOACCESS, VirtualQuery};
use windows::Win32::System::ProcessStatus::{K32QueryWorkingSetEx, PSAPI_WORKING_SET_EX_INFORMATION};
use windows::Win32::System::Threading::GetCurrentProcess;
use windows::core::Interface;
use xsemu_telemetry::alloc::owner_scope;
use xsemu_telemetry::{Charge, Domain, Owner, charge};

use super::com::{ComPtr, E_INVALIDARG, E_NOTIMPL};
use super::device::Device;
use super::failures;
use super::resource::{Chunk, Resource, console_desc};
use super::states;
use super::tiles::{Cover, Tiles};
use super::untile::{self, Rows};
use super::untile_gpu::{self, Mapped, PAGE as POOL_PAGE, Paged, PoolSpan, Program, SLOTS, Tables, pool_pages, slots, span};
use crate::d3d;
use crate::formats::xg_layout::Surface;

/// The host's page, the unit the write tracking reports.
const PAGE: u64 = 0x1000;

const SITE: &str = "a placed texture's fill from title memory";

/// The flags of a texture only the GPU writes: render target, depth, unordered access.
const GPU_ONLY: u32 = 0x1 | 0x2 | 0x4;

/// Whether a texture placed with this console description is filled from its title memory and the Core can untile
/// it, so its host texture can take memory a subresource at a time as its pages are mapped.
pub fn fillable(desc: &D3D12_RESOURCE_DESC) -> bool {
    filled(desc) && states::texture_surface(console_desc(desc)).is_ok_and(|s| s.size() != 0 && untile::supported(&s))
}

/// A texture's layout as a number: equal for the same description.
fn layout(d: &D3D12_RESOURCE_DESC) -> u64 {
    fields(d).iter().fold(0xcbf2_9ce4_8422_2325, |h, &f| (h ^ f).wrapping_mul(0x0100_0000_01b3))
}

/// The fields of a description that make its layout.
fn fields(d: &D3D12_RESOURCE_DESC) -> [u64; 11] {
    [
        d.Dimension.0 as u64,
        d.Alignment,
        d.Width,
        u64::from(d.Height),
        u64::from(d.DepthOrArraySize),
        u64::from(d.MipLevels),
        d.Format.0 as u64,
        u64::from(d.SampleDesc.Count),
        u64::from(d.SampleDesc.Quality),
        d.Layout.0 as u64,
        d.Flags.0 as u64,
    ]
}

/// Whether a texture placed with this console description is filled from its title memory.
pub fn filled(desc: &D3D12_RESOURCE_DESC) -> bool {
    desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER && desc.Flags.0 as u32 & GPU_ONLY == 0 && desc.SampleDesc.Count <= 1
}

#[derive(Clone, Copy)]
struct Pending {
    raw: u64,
    serial: u64,
    /// Its watched bytes, `[address, address + bytes)`.
    address: u64,
    bytes: u64,
}

/// A filled texture's watched bytes, and each subresource's host state after the work submitted
/// so far.
pub struct Tracked {
    pub bytes: u64,
    /// Whether the Core can untile it: the layout library lays it out and the untiler reads that layout. A texture
    /// it can't is still tracked, its fill refused by name at the submit.
    pub fillable: bool,
    states: Mutex<Vec<D3D12_RESOURCE_STATES>>,
    /// The GPU untile's terms for its description, once a fill has asked; none where the program can't untile it.
    tables: OnceLock<Option<Arc<Tables>>>,
    /// Its description's fill layout, once a fill has asked while `gpu.fill_plans` is on; none where the Core can't
    /// untile it.
    layout: OnceLock<Option<Arc<Layout>>>,
    /// The host heap over its title memory the GPU untile last read it through, kept open while it lives so its next
    /// fill finds it open.
    chunk: Mutex<Option<Arc<Chunk>>>,
    /// The GPU untile's source for it, or why there is none, while `gpu.fill_plans` is on, and what it was found
    /// under: its range's view changes, the title's address space releases, page pool changes and
    /// `gpu.untile_pool_windows`.
    source: Mutex<Option<FoundSource>>,
    /// Its memory is no section's and the host couldn't open it as a heap: it stays on the CPU untile.
    no_heap: AtomicBool,
}

impl Tracked {
    /// For a texture placed with console description `desc` on title memory, made in `state`
    /// with `subresources` subresources; its pages are watched for writes until it's dropped.
    pub fn new(desc: &D3D12_RESOURCE_DESC, address: u64, subresources: u32, state: D3D12_RESOURCE_STATES) -> Option<Tracked> {
        if !filled(desc) {
            if desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER && desc.Flags.0 as u32 & GPU_ONLY == 0 {
                failures::failed(E_NOTIMPL, SITE, || {
                    format!("texture at {address:#x}: {} samples, which the host can't copy texels into", desc.SampleDesc.Count)
                });
            }
            return None;
        }
        let _scope = owner_scope(Owner::GpuObjects);
        let surface = states::texture_surface(console_desc(desc)).ok();
        let bytes = surface.as_ref().map_or(0, |s| s.size());
        if bytes != 0 {
            xsemu_memory::watch::arm(address, bytes);
        }
        let fillable = bytes != 0 && surface.as_ref().is_some_and(super::untile::supported);
        Some(Tracked {
            bytes,
            fillable,
            states: Mutex::new(vec![state; subresources as usize]),
            tables: OnceLock::new(),
            layout: OnceLock::new(),
            source: Mutex::default(),
            chunk: Mutex::default(),
            no_heap: AtomicBool::new(false),
        })
    }

    /// A transition submitted: `subresource`, or every one, is now in `after`.
    pub fn set(&self, subresource: u32, after: D3D12_RESOURCE_STATES) {
        let mut states = self.states.lock().unwrap_or_else(|e| e.into_inner());
        if subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES {
            states.fill(after);
        } else if let Some(s) = states.get_mut(subresource as usize) {
            *s = after;
        }
    }

    /// `subresource`'s host state after the work submitted so far.
    pub fn submitted(&self, subresource: u32) -> Option<D3D12_RESOURCE_STATES> {
        self.states.lock().unwrap_or_else(|e| e.into_inner()).get(subresource as usize).copied()
    }

    fn states(&self) -> Vec<D3D12_RESOURCE_STATES> {
        self.states.lock().unwrap_or_else(|e| e.into_inner()).clone()
    }
}

/// A GPU untile source found, or why there is none, and the counts it was found under ([`cached_source`]).
type FoundSource = ([u64; 4], Result<Source, Fallback>);

/// A transition of a filled texture recorded in a list, applied to its [`Tracked`] when the list is
/// submitted.
pub struct Transition {
    pub raw: u64,
    pub serial: u64,
    pub subresource: u32,
    pub after: D3D12_RESOURCE_STATES,
}

impl Transition {
    pub fn apply(&self) {
        if let Some(r) = Resource::live(self.raw, self.serial)
            && let Some(t) = &r.inner.fill
        {
            t.set(self.subresource, self.after);
        }
    }
}

/// One submitted fill, held until the GPU is past it.
struct Flight {
    value: u64,
    _allocator: ID3D12CommandAllocator,
    _list: ID3D12GraphicsCommandList,
    _upload: Option<(ID3D12Resource, Charge)>,
    /// The rows the GPU untiled into, given back to the queue for the next fill once this one is done.
    scratch: Option<Scratch>,
    /// The textures it writes, alive until it's done even if the title releases them.
    _textures: Vec<ID3D12Resource>,
    /// The heaps the GPU untile reads and the terms it reads them by.
    _chunks: Vec<Arc<Chunk>>,
    _tables: Vec<Arc<Tables>>,
    /// When it was submitted, and while `gpu.activity` counts, its GPU timestamps: start, after the untile, end.
    submitted: Instant,
    stamps: Option<Stamps>,
    /// The page tables its paged untiles read.
    _page_tables: Option<(ID3D12Resource, Charge)>,
    /// Under `gpu.untile_verify`, the GPU untiles read back to compare with the CPU's.
    verify: Vec<Verify>,
}

/// A texture the GPU untiled, read back from the scratch buffer, and what the CPU untile made of the same bytes
/// (`gpu.untile_verify`).
struct Verify {
    back: ID3D12Resource,
    _charge: Charge,
    /// The scratch buffer's bytes read back: where they start, and how many.
    base: u64,
    len: u64,
    want: Vec<u8>,
    /// The title's bytes the CPU untiled `want` from.
    tiled: Vec<u8>,
    /// Each subresource: its index and rows, offsets from `base`.
    subresources: Vec<(u32, Rows)>,
    /// The texture, for the log: its address, description and whether it was read through a page table.
    address: u64,
    desc: D3D12_RESOURCE_DESC,
    paged: bool,
}

/// What [`Verify::changed`] found of a texture's title bytes read again.
#[derive(Clone, Copy, Default)]
struct Changed {
    bytes: usize,
    pages: usize,
    unreadable: usize,
}

/// Tests: subresources `gpu.untile_verify` found matching and differing.
#[cfg(test)]
pub(super) static VERIFIED: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
#[cfg(test)]
pub(super) static MISMATCHED: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

/// Mismatches logged so far, of [`LOGGED_MISMATCHES`] at most.
static MISMATCHES_LOGGED: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
const LOGGED_MISMATCHES: u32 = 8;

/// GPU untiles counted for `gpu.untile_verify`'s one in N.
static UNTILES_SEEN: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

impl Verify {
    /// For `gpu.untile_verify`, one in every `every` textures the GPU untiles, across fills: each one's readback buffer
    /// for its rows in the scratch buffer and the CPU untile of its bytes as they are now.
    fn pick(device: &ID3D12Device, plans: &[Planned], every: u32) -> Vec<Verify> {
        plans
            .iter()
            .filter(|(.., source)| source.is_some() && UNTILES_SEEN.fetch_add(1, Ordering::Relaxed).is_multiple_of(u64::from(every)))
            .filter_map(|plan| Verify::new(device, plan))
            .collect()
    }

    /// A readback buffer for the rows the GPU untiles of `plan`'s texture, and the CPU untile of its bytes.
    fn new(device: &ID3D12Device, plan: &Planned) -> Option<Verify> {
        let (r, _, surface, footprints, source) = plan;
        let base = footprints.iter().map(|(_, f, _)| f.Offset).min()?;
        let end = footprints
            .iter()
            .map(|(_, f, rows)| f.Offset + u64::from(f.Footprint.RowPitch) * u64::from(rows.rows.saturating_sub(1)) + rows.row_bytes as u64)
            .max()?;
        let len = end - base;
        let tiled = readable_spans(r.inner.address, surface.size(), std::iter::once(0..surface.size()).collect());
        let mut want = vec![0u8; len as usize];
        let mut subresources = Vec::new();
        for (i, f, rows) in footprints {
            let rows = Rows { offset: (f.Offset - base) as usize, ..*rows };
            if !untile::untile(surface, &tiled, &rows, &mut want) {
                return None;
            }
            subresources.push((*i, rows));
        }
        let back = d3d::buffer(device, D3D12_HEAP_TYPE_READBACK, len, D3D12_RESOURCE_STATE_COPY_DEST).ok()?;
        Some(Verify {
            back,
            _charge: charge(Owner::GpuStaging, Domain::Ram, 2 * len + tiled.len() as u64),
            base,
            len,
            want,
            tiled,
            subresources,
            address: r.inner.address,
            desc: r.inner.desc,
            paged: source.as_ref().is_some_and(|s| s.paged.is_some()),
        })
    }

    /// The title's bytes under the texture read again, 4 KiB at a time: how many differ from those the CPU untiled and
    /// in how many pages, and the pages that can't be read any more.
    fn changed(&self) -> Changed {
        let mut changed = Changed::default();
        let mut now = [0u8; 0x1000];
        for (i, was) in self.tiled.chunks(0x1000).enumerate() {
            let now = &mut now[..was.len()];
            let at = self.address + i as u64 * 0x1000;
            // SAFETY: copies `now.len()` bytes of this process into `now`; the call fails instead of faulting where a
            // page can't be read.
            if unsafe { ReadProcessMemory(GetCurrentProcess(), at as *const c_void, now.as_mut_ptr().cast(), now.len(), None) }.is_err() {
                changed.unreadable += 1;
                continue;
            }
            let n = now.iter().zip(was).filter(|(a, b)| a != b).count();
            changed.bytes += n;
            changed.pages += usize::from(n != 0);
        }
        changed
    }

    /// Compares the rows read back with the CPU's once the fill is done: the subresources that match and those that
    /// don't, the first few of those logged.
    fn check(&self) {
        use super::activity::{Count, add};
        let mut at: *mut c_void = std::ptr::null_mut();
        let range = D3D12_RANGE { Begin: 0, End: self.len as usize };
        // SAFETY: a readback buffer of `len` bytes the GPU is done with.
        if unsafe { self.back.Map(0, Some(&range), Some(&mut at)) }.is_err() {
            return;
        }
        // SAFETY: mapped above, `len` bytes.
        let got = unsafe { std::slice::from_raw_parts(at.cast::<u8>(), self.len as usize) };
        let mut changed = None;
        for (i, rows) in &self.subresources {
            let differs = (0..rows.rows as usize).find_map(|y| {
                let row = rows.offset + y * rows.pitch..rows.offset + y * rows.pitch + rows.row_bytes;
                let x = got.get(row.clone())?.iter().zip(&self.want[row]).position(|(a, b)| a != b)?;
                Some((y, x))
            });
            #[cfg(test)]
            if differs.is_none() { &VERIFIED } else { &MISMATCHED }.fetch_add(1, Ordering::Relaxed);
            match differs {
                None => add(Count::FillVerified, 1),
                Some((y, x)) => {
                    add(Count::FillVerifyMismatches, 1);
                    let Changed { bytes, pages, unreadable } = *changed.get_or_insert_with(|| self.changed());
                    if bytes == 0 && unreadable == 0 {
                        add(Count::FillVerifyUnchanged, 1);
                    }
                    if MISMATCHES_LOGGED.fetch_add(1, Ordering::Relaxed) < LOGGED_MISMATCHES {
                        let d = &self.desc;
                        eprintln!(
                            "xsemu-core: d3d12_xs: texture fills: the GPU untile differs from the CPU's: texture at {:#x}, format {}, {}x{}, {} slices, {} mips, {}, subresource {i} (mip {}, slice {}), first at row {y}, byte {x}; {}",
                            self.address,
                            d.Format.0,
                            d.Width,
                            d.Height,
                            d.DepthOrArraySize,
                            d.MipLevels,
                            if self.paged { "through its pool's windows" } else { "read in place" },
                            rows.mip,
                            rows.slice,
                            match (bytes, unreadable) {
                                (0, 0) => "its title bytes, read again after the fill, hadn't changed since the CPU's read".to_string(),
                                (0, _) => format!(
                                    "its title bytes, read again after the fill, hadn't changed where they could be, but {unreadable} of its pages couldn't be read"
                                ),
                                _ => format!(
                                    "{bytes} of its title bytes, in {pages} pages, changed after the CPU's read ({unreadable} pages couldn't be read again)"
                                ),
                            },
                        );
                    }
                }
            }
        }
        // SAFETY: mapped above.
        unsafe { self.back.Unmap(0, Some(&D3D12_RANGE::default())) };
    }
}

/// A fill's three GPU timestamps, resolved into a readback buffer.
struct Stamps {
    _heap: ID3D12QueryHeap,
    back: ID3D12Resource,
    _charge: Charge,
}

impl Stamps {
    fn new(device: &ID3D12Device) -> windows::core::Result<Stamps> {
        let desc = D3D12_QUERY_HEAP_DESC { Type: D3D12_QUERY_HEAP_TYPE_TIMESTAMP, Count: 3, NodeMask: 0 };
        let mut heap: Option<ID3D12QueryHeap> = None;
        // SAFETY: a valid description and out pointer.
        unsafe { device.CreateQueryHeap(&desc, &mut heap)? };
        let heap = heap.ok_or_else(|| windows::core::Error::from(windows::Win32::Foundation::E_FAIL))?;
        let back = d3d::buffer(device, D3D12_HEAP_TYPE_READBACK, 24, D3D12_RESOURCE_STATE_COPY_DEST)?;
        Ok(Stamps { _heap: heap, back, _charge: charge(Owner::GpuStaging, Domain::Ram, 24) })
    }

    /// Records timestamp `i`.
    ///
    /// # Safety
    ///
    /// `list` is recording.
    unsafe fn stamp(&self, list: &ID3D12GraphicsCommandList, i: u32) {
        // SAFETY: the caller's; the heap holds three.
        unsafe { list.EndQuery(&self._heap, D3D12_QUERY_TYPE_TIMESTAMP, i) };
        if i == 2 {
            // SAFETY: as above; the readback buffer holds three.
            unsafe { list.ResolveQueryData(&self._heap, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3, &self.back, 0) };
        }
    }

    /// The GPU microseconds untiling and copying, once the fill is done.
    fn read(&self, frequency: u64) -> Option<(u64, u64)> {
        let mut at: *mut c_void = std::ptr::null_mut();
        let range = D3D12_RANGE { Begin: 0, End: 24 };
        // SAFETY: a readback buffer of three timestamps the GPU is done with.
        unsafe { self.back.Map(0, Some(&range), Some(&mut at)).ok()? };
        // SAFETY: as above, mapped.
        let t: [u64; 3] = unsafe { std::ptr::read_unaligned(at.cast()) };
        // SAFETY: mapped above.
        unsafe { self.back.Unmap(0, Some(&D3D12_RANGE::default())) };
        let us = |a: u64, b: u64| b.saturating_sub(a).saturating_mul(1_000_000) / frequency.max(1);
        Some((us(t[0], t[1]), us(t[1], t[2])))
    }
}

/// A buffer in VRAM the GPU untile writes rows into, copied from into the textures.
struct Scratch {
    buffer: ID3D12Resource,
    bytes: u64,
    _charge: Charge,
}

/// Where the GPU untile reads a texture: the heaps over its title memory and where the bytes it reads start in each,
/// and its terms.
#[derive(Clone)]
struct Source {
    /// One heap and where the texture starts in it; or, paged, the windows of its page pool, in slot order, and
    /// where each window's first page is.
    windows: Vec<Window>,
    /// The bytes of the texture it reads, from its first.
    read: Range<u64>,
    tables: Arc<Tables>,
    /// Through a page table: where the texture starts in its first page, and the table ([`untile_gpu::slots`]).
    paged: Option<(u32, Vec<u32>)>,
}

struct Host {
    queue: ID3D12CommandQueue,
    fence: ID3D12Fence,
    value: u64,
    flights: Vec<Flight>,
    tiles: Arc<Tiles>,
    /// The untile program, made at the first fill that asks for it; none when the host refused it.
    program: Option<Option<Program>>,
    /// The largest scratch buffer no fill in flight uses.
    spare: Option<Scratch>,
    /// Timestamp heaps no fill in flight uses.
    spare_stamps: Vec<Stamps>,
}

/// Which subresources of a texture a fill writes.
enum Want {
    /// Every one: a texture just placed.
    All,
    /// Those these written pages hold.
    Written(Vec<u64>),
    /// Those these pages hold that have no tiles: a texture newer ones were over till now.
    Bare(Vec<u64>),
    /// Those these pages hold that have no tiles, whatever was placed over them since: a texture a view or a copy
    /// recorded before the submit uses.
    Used(Vec<u64>),
}

/// Each device's pages written since its last submit. The write watch is the process's, and a submit on any device
/// drains it, so what one device takes is kept here for every other one.
static WRITTEN: Mutex<Vec<Weak<Mutex<BTreeSet<u64>>>>> = Mutex::new(Vec::new());

/// The device's textures waiting for their fill, and the queue that fills them.
pub struct Fills {
    pending: Mutex<Vec<Pending>>,
    /// Filled textures, whose pages are watched, and those waiting for their first fill, in the order of their last use.
    watched: Mutex<Cover<Pending>>,
    /// Textures with the bytes of theirs no newer texture is over any more, filled where they have no tiles, and
    /// whether a view or a copy uses them.
    bare: Mutex<Vec<(Pending, Range<u64>, bool)>>,
    host: Mutex<Option<Host>>,
    /// The tile heaps of placed textures made reserved ([`tiles`](super::tiles)), mapped on the fill queue.
    pub tiles: Arc<Tiles>,
    /// Pages written since this device's last submit that another device's submit took from the write watch.
    written: Arc<Mutex<BTreeSet<u64>>>,
    /// The GPU untile's terms by texture description, shared by the textures alive with it.
    tables: Mutex<HashMap<[u64; 11], Weak<Tables>>>,
    /// Fill layouts by texture description, shared by the textures alive with it (`gpu.fill_plans`).
    layouts: Mutex<HashMap<[u64; 11], Weak<Layout>>>,
    /// The title's page pools the GPU untile has read through, by base (`gpu.untile_pool_windows`).
    pools: Mutex<BTreeMap<u64, Pool>>,
    /// Tests: this device untiles on the GPU whatever `gpu.untile_on_gpu` says, and counts the subresources it did.
    #[cfg(test)]
    pub(super) force_gpu: AtomicBool,
    #[cfg(test)]
    pub(super) gpu_untiled: std::sync::atomic::AtomicU64,
}

impl Default for Fills {
    fn default() -> Fills {
        let written = Arc::default();
        WRITTEN.lock().unwrap_or_else(|e| e.into_inner()).push(Arc::downgrade(&written));
        Fills {
            pending: Mutex::default(),
            watched: Mutex::default(),
            bare: Mutex::default(),
            host: Mutex::default(),
            tiles: Arc::default(),
            written,
            tables: Mutex::default(),
            layouts: Mutex::default(),
            pools: Mutex::default(),
            #[cfg(test)]
            force_gpu: AtomicBool::new(false),
            #[cfg(test)]
            gpu_untiled: std::sync::atomic::AtomicU64::new(0),
        }
    }
}

impl Fills {
    /// The fill layout of `r`'s description: the one a texture alive with the same description has, else a new one.
    pub(super) fn layout(&self, device: &ID3D12Device, r: &Resource) -> Option<Arc<Layout>> {
        let key = fields(&r.desc);
        let mut shared = self.layouts.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(l) = shared.get(&key).and_then(Weak::upgrade) {
            return Some(l);
        }
        let l = Arc::new(Layout::new(device, r)?);
        if shared.len() >= 64 && shared.len().is_power_of_two() {
            shared.retain(|_, w| w.strong_count() > 0);
        }
        shared.insert(key, Arc::downgrade(&l));
        Some(l)
    }

    /// `RegisterPagePoolX` and `UnregisterPagePoolX`: the windows the GPU untile kept over the pool at `base` close,
    /// once the fills in flight that read through them are done.
    pub fn forget_pool(&self, base: u64) {
        self.pools.lock().unwrap_or_else(|e| e.into_inner()).remove(&base);
    }

    /// Tests: keeps the pool of `pages` at `base` as a fill reading through it would.
    #[cfg(test)]
    pub(super) fn keep_pool(&self, base: u64, pages: u64) {
        self.pools.lock().unwrap_or_else(|e| e.into_inner()).insert(base, Pool::new(base, pages));
    }

    /// Tests: the pools kept, by base.
    #[cfg(test)]
    pub(super) fn pools_kept(&self) -> Vec<u64> {
        self.pools.lock().unwrap_or_else(|e| e.into_inner()).keys().copied().collect()
    }

    /// Every page written since this device's last submit: those still in the write watch, taken for every device in
    /// the same step, and those another device took meanwhile.
    fn take_written(&self) -> BTreeSet<u64> {
        let mut all = WRITTEN.lock().unwrap_or_else(|e| e.into_inner());
        let taken = super::descriptors::take_all_written();
        all.retain(|w| {
            let Some(other) = w.upgrade() else { return false };
            if !Arc::ptr_eq(&other, &self.written) && !taken.is_empty() {
                other.lock().unwrap_or_else(|e| e.into_inner()).extend(&taken);
            }
            true
        });
        let mut pages = std::mem::take(&mut *self.written.lock().unwrap_or_else(|e| e.into_inner()));
        pages.extend(taken);
        pages
    }

    /// Fills `r` at the next submit, and again after each write to its pages.
    pub fn add(&self, r: &ComPtr<Resource>) {
        let _scope = owner_scope(Owner::GpuObjects);
        let bytes = r.inner.fill.as_ref().map_or(0, |t| t.bytes);
        let p = Pending { raw: r.as_raw() as u64, serial: r.inner.serial, address: r.inner.address, bytes };
        self.watched.lock().unwrap_or_else(|e| e.into_inner()).insert(p.address, p.bytes, p.serial, layout(&r.inner.desc), p);
        self.pending.lock().unwrap_or_else(|e| e.into_inner()).push(p);
    }

    /// Gives subresources `subresources` (all of them when none) of `r`, a reserved texture, their tiles before a
    /// copy recorded now writes them: on the fill queue, which the copy's submit waits for.
    pub fn map_for_copy(&self, device: &ID3D12Device, r: &Resource, subresources: Option<&[u32]>) {
        let Some(reserved) = r.reserved() else { return };
        let _scope = owner_scope(Owner::GpuObjects);
        self.touch(r);
        let mut host = self.host.lock().unwrap_or_else(|e| e.into_inner());
        if host.is_none() {
            *host = Host::new(device, &self.tiles).inspect_err(|e| eprintln!("xsemu-core: d3d12_xs: the texture fill queue: {e}")).ok();
        }
        let Some(host) = host.as_mut() else { return };
        let all: Vec<u32> = (0..reserved.subresources()).collect();
        let mut took = false;
        for &i in subresources.unwrap_or(&all) {
            match reserved.map(device, &host.queue, r.host(), i) {
                Ok(t) => took |= t,
                Err(e) => {
                    _ = failures::failed_each(e.code().0, SITE, "a reserved texture's tiles", || {
                        format!("texture at {:#x}: {e}", r.address)
                    });
                }
            }
        }
        if took || self.tiles.pending() {
            host.value += 1;
            // SAFETY: a valid queue and fence.
            if unsafe { host.queue.Signal(&host.fence, host.value) }.is_ok() {
                self.tiles.signalled(host.value);
            }
        }
    }

    /// A filled texture over `[address, address + bytes)` is gone: the older textures it was over take tiles again
    /// where their pages are mapped, at the next submit.
    pub fn forget(&self, address: u64, bytes: u64, serial: u64) {
        let _scope = owner_scope(Owner::GpuObjects);
        self.pending.lock().unwrap_or_else(|e| e.into_inner()).retain(|p| p.serial != serial);
        let under = self.watched.lock().unwrap_or_else(|e| e.into_inner()).remove(address, bytes, serial);
        if !under.is_empty() {
            self.bare.lock().unwrap_or_else(|e| e.into_inner()).extend(under.into_iter().map(|(p, bytes)| (p, bytes, false)));
        }
    }

    /// A view or a copy uses `r` again: it's used after every other texture, and where newer ones were over it, it
    /// takes tiles again at the next submit, filled from its pages.
    pub fn touch(&self, r: &Resource) {
        let _scope = owner_scope(Owner::GpuObjects);
        let Some(t) = &r.fill else { return };
        let Some(p) = self.watched.lock().unwrap_or_else(|e| e.into_inner()).touch(r.address, t.bytes, r.serial) else { return };
        if r.reserved().is_none() {
            return;
        }
        self.bare.lock().unwrap_or_else(|e| e.into_inner()).push((p, r.address..r.address + t.bytes, true));
    }

    /// Fills every texture placed since the last submit and every one whose pages were written
    /// since, and retires the fills the GPU is past. Every submit, on any queue, waits for the fills still running: the
    /// fence and value to wait for, or none. The textures are taken under the queue's lock, so a
    /// submit on another queue meanwhile waits for this fill too.
    pub fn run(&self, d: &Device) -> Option<(ID3D12Fence, u64)> {
        let _scope = owner_scope(Owner::GpuObjects);
        let device = &d.gpu.device;
        let mut host = self.host.lock().unwrap_or_else(|e| e.into_inner());
        let started = std::time::Instant::now();
        let fresh = std::mem::take(&mut *self.pending.lock().unwrap_or_else(|e| e.into_inner()));
        // Every page written under any watched texture, taken once for all of them: textures can
        // share pages. A fresh texture's fill reads every page, so writes until now are in it.
        let pages = self.take_written();
        let taken = started.elapsed();
        let under = |p: &Pending| pages.range(p.address.saturating_sub(PAGE - 1)..p.address + p.bytes);
        let mut due: Vec<(ComPtr<Resource>, Want)> =
            fresh.iter().filter_map(|p| Resource::live(p.raw, p.serial)).map(|r| (r, Want::All)).collect();
        if !pages.is_empty() {
            // Picked out first: a texture the title releases meanwhile drops here, and its drop takes the lock.
            let written: Vec<Pending> = self
                .watched
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .each()
                .map(|(_, p)| p)
                .filter(|p| under(p).next().is_some())
                .collect();
            let mut serials: std::collections::HashSet<u64> = due.iter().map(|(r, _)| r.inner.serial).collect();
            for p in &written {
                if !serials.insert(p.serial) {
                    continue;
                }
                let Some(r) = Resource::live(p.raw, p.serial) else { continue };
                let pages: Vec<u64> = under(p).copied().collect();
                if super::fill_plans()
                    && let Some(tracked) = &r.inner.fill
                    && let Some(layout) = tracked.layout.get_or_init(|| self.layout(device, &r.inner)).as_ref()
                    && !layout.holds_written(&pages, r.inner.address)
                {
                    super::activity::add(super::activity::Count::FillRefillsEmpty, 1);
                    continue;
                }
                due.push((r, Want::Written(pages)));
            }
        }
        let bare = std::mem::take(&mut *self.bare.lock().unwrap_or_else(|e| e.into_inner()));
        for (p, bytes, used) in bare {
            let Some(r) = Resource::live(p.raw, p.serial) else { continue };
            let Some(reserved) = r.inner.reserved() else { continue };
            if (0..reserved.subresources()).all(|i| reserved.packed(i) || reserved.mapped(i)) {
                continue;
            }
            let pages = (bytes.start & !(PAGE - 1)..bytes.end).step_by(PAGE as usize).collect();
            due.push((r, if used { Want::Used(pages) } else { Want::Bare(pages) }));
        }
        super::activity::add(super::activity::Count::FillFindUs, (started.elapsed() - taken).as_micros() as u64);
        let mut counted = Counted { started, taking: taken, textures: 0, pages: pages.len() as u64 };
        if host.is_none() && !due.is_empty() {
            *host = Host::new(device, &self.tiles).inspect_err(|e| eprintln!("xsemu-core: d3d12_xs: the texture fill queue: {e}")).ok();
        }
        let host = host.as_mut()?;
        host.retire();
        // SAFETY: a valid fence.
        self.tiles.sweep(unsafe { host.fence.GetCompletedValue() });
        if !due.is_empty() {
            match host.fill(d, &due, self) {
                Ok(()) => counted.textures = due.len() as u64,
                Err(e) => eprintln!("xsemu-core: d3d12_xs: filling placed textures: {e}"),
            }
        }
        drop(counted);
        // SAFETY: a valid fence.
        (unsafe { host.fence.GetCompletedValue() } < host.value).then(|| (host.fence.clone(), host.value))
    }
}

/// A submit's fill work, added to `gpu.activity` when it ends, however it ends.
struct Counted {
    started: std::time::Instant,
    taking: std::time::Duration,
    textures: u64,
    pages: u64,
}

impl Drop for Counted {
    fn drop(&mut self) {
        use super::activity::{Count, add};
        add(Count::Filled, self.textures);
        add(Count::FillPages, self.pages);
        add(Count::FillTakeUs, self.taking.as_micros() as u64);
        add(Count::FillUs, self.started.elapsed().as_micros() as u64);
    }
}

impl Host {
    fn new(device: &ID3D12Device, tiles: &Arc<Tiles>) -> windows::core::Result<Host> {
        let desc = D3D12_COMMAND_QUEUE_DESC { Type: D3D12_COMMAND_LIST_TYPE_DIRECT, ..Default::default() };
        // SAFETY: a valid device and descriptions.
        unsafe {
            Ok(Host {
                queue: device.CreateCommandQueue(&desc)?,
                fence: device.CreateFence(0, D3D12_FENCE_FLAG_NONE)?,
                value: 0,
                flights: Vec::new(),
                tiles: tiles.clone(),
                program: None,
                spare: None,
                spare_stamps: Vec::new(),
            })
        }
    }

    fn retire(&mut self) {
        use super::activity::{Count, add};
        // SAFETY: a valid fence.
        let done = unsafe { self.fence.GetCompletedValue() };
        let (done, flying): (Vec<Flight>, Vec<Flight>) = std::mem::take(&mut self.flights).into_iter().partition(|f| f.value <= done);
        self.flights = flying;
        for f in done {
            add(Count::FillFlights, 1);
            add(Count::FillFlightUs, f.submitted.elapsed().as_micros() as u64);
            for v in &f.verify {
                v.check();
            }
            if let Some(stamps) = f.stamps {
                // SAFETY: a valid queue.
                if let Some((untile, copy)) = stamps.read(unsafe { self.queue.GetTimestampFrequency() }.unwrap_or(0)) {
                    add(Count::FillGpuUntileUs, untile);
                    add(Count::FillGpuCopyUs, copy);
                }
                self.spare_stamps.push(stamps);
            }
            if let Some(s) = f.scratch
                && self.spare.as_ref().is_none_or(|k| k.bytes < s.bytes)
            {
                self.spare = Some(s);
            }
        }
    }

    /// The untile program, made the first time; none when the host refused it (logged once).
    fn program(&mut self, device: &ID3D12Device) -> Option<Program> {
        self.program
            .get_or_insert_with(|| Program::new(device).inspect_err(|e| eprintln!("xsemu-core: d3d12_xs: texture fills: {e}")).ok())
            .clone()
    }

    /// A scratch buffer of at least `bytes`: the spare one if it is large enough, else a new one.
    fn scratch(&mut self, device: &ID3D12Device, bytes: u64) -> windows::core::Result<Scratch> {
        if let Some(s) = self.spare.take_if(|s| s.bytes >= bytes) {
            return Ok(s);
        }
        let bytes = bytes.next_multiple_of(1 << 20);
        let desc = D3D12_RESOURCE_DESC { Flags: D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, ..d3d::buffer_desc(bytes) };
        let mut buffer: Option<ID3D12Resource> = None;
        // SAFETY: valid descriptions and out pointer.
        unsafe {
            device.CreateCommittedResource(
                &d3d::heap(D3D12_HEAP_TYPE_DEFAULT),
                D3D12_HEAP_FLAG_NONE,
                &desc,
                D3D12_RESOURCE_STATE_COMMON,
                None,
                &mut buffer,
            )?
        };
        let buffer = buffer.ok_or_else(|| windows::core::Error::from(windows::Win32::Foundation::E_FAIL))?;
        Ok(Scratch { buffer, bytes, _charge: charge(Owner::GpuStaging, Domain::Vram, bytes) })
    }

    /// Untiles `textures` and copies them into their host textures, the subresources each one wants: on the GPU those
    /// [`gpu_source`] finds a heap and terms for, while `gpu.untile_on_gpu` is on, the rest on the CPU through one upload
    /// buffer; `fills` says which bytes of theirs newer textures are over.
    fn fill(&mut self, d: &Device, textures: &[(ComPtr<Resource>, Want)], fills: &Fills) -> windows::core::Result<()> {
        use super::activity::{Count, add};
        let device = &d.gpu.device;
        let planning = Instant::now();
        #[cfg(test)]
        let on = untile_gpu::on() || fills.force_gpu.load(Ordering::Relaxed);
        #[cfg(not(test))]
        let on = untile_gpu::on();
        let program = if on { self.program(device) } else { None };
        #[cfg(test)]
        if on && program.is_none() {
            CPU_WHY.lock().unwrap_or_else(|e| e.into_inner()).push("no untile program".into());
        }
        let mut plans = Vec::new();
        let (mut cpu_total, mut gpu_total) = (0u64, 0u64);
        for (r, want) in textures {
            let Some(tracked) = &r.inner.fill else { continue };
            let res = &r.inner;
            let covered = |bytes: Range<u64>| {
                fills.watched.lock().unwrap_or_else(|e| e.into_inner()).covered(res.address, tracked.bytes, res.serial, bytes)
            };
            add(
                match want {
                    Want::All => Count::FillFresh,
                    Want::Written(_) => Count::FillRefills,
                    Want::Bare(_) | Want::Used(_) => Count::FillBare,
                },
                1,
            );
            let layout = if super::fill_plans() {
                tracked.layout.get_or_init(|| fills.layout(device, res)).clone()
            } else {
                Layout::new(device, res).map(Arc::new)
            };
            let Some(layout) = layout else { continue };
            let wanted = plan(device, &self.queue, res, &layout, want, &covered);
            add(Count::FillSubresources, wanted.len() as u64);
            add(Count::FillSubresourcesSkipped, (layout.subresources() - wanted.len()) as u64);
            if wanted.is_empty() {
                if matches!(want, Want::Written(_)) {
                    add(Count::FillRefillsEmpty, 1);
                }
                continue;
            }
            let (mut footprints, end) = super::activity::timed(Count::FillPackNs, || layout.pack(&wanted));
            let surface = *layout.surface();
            let source = match &program {
                None => None,
                Some(_) if gpu_total + end > u64::from(u32::MAX) => {
                    add(Count::FillCpuOther, footprints.len() as u64);
                    None
                }
                Some(_) => super::activity::timed(Count::FillSourceNs, || cached_source(d, res, tracked, &surface, fills))
                    .inspect_err(|why| {
                        add(why.count(), footprints.len() as u64);
                        #[cfg(test)]
                        CPU_WHY.lock().unwrap_or_else(|e| e.into_inner()).push(format!("texture at {:#x}: {why:?}", res.address));
                    })
                    .ok(),
            };
            let total = if source.is_some() { &mut gpu_total } else { &mut cpu_total };
            for (_, f, rows) in &mut footprints {
                f.Offset += *total;
                rows.offset += *total as usize;
            }
            *total += end;
            plans.push((r, super::activity::timed(Count::FillPackNs, || tracked.states()), surface, footprints, source));
        }
        add(Count::FillPlanUs, planning.elapsed().as_micros() as u64);
        if plans.is_empty() {
            if self.tiles.pending() {
                self.value += 1;
                // SAFETY: a valid queue and fence.
                unsafe { self.queue.Signal(&self.fence, self.value)? };
                self.tiles.signalled(self.value);
            }
            return Ok(());
        }
        let upload = if cpu_total == 0 { None } else { Some(self.untile_on_cpu(device, &plans, cpu_total)?) };
        let recording = Instant::now();
        let scratch = if gpu_total == 0 { None } else { Some(self.scratch(device, gpu_total)?) };
        let stamps = if super::activity::on() { self.spare_stamps.pop().or_else(|| Stamps::new(device).ok()) } else { None };
        let mut words = Vec::new();
        let tables_at: Vec<u32> = plans
            .iter()
            .map(|(.., source)| match source.as_ref().and_then(|s| s.paged.as_ref()) {
                Some((_, entries)) => {
                    let at = (words.len() * 4) as u32;
                    words.extend_from_slice(entries);
                    at
                }
                None => 0,
            })
            .collect();
        let page_tables = if words.is_empty() { None } else { Some(upload_words(device, &words)?) };
        let every = untile_gpu::verify_every();
        let verify = if every != 0 && scratch.is_some() { Verify::pick(device, &plans, every) } else { Vec::new() };
        // SAFETY: a valid device; the list records only resources alive until its flight retires.
        let (allocator, list) = unsafe {
            let allocator: ID3D12CommandAllocator = device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT)?;
            let list: ID3D12GraphicsCommandList = device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, &allocator, None)?;
            if let Some(s) = &stamps {
                s.stamp(&list, 0);
            }
            if let (Some(program), Some(scratch)) = (&program, &scratch) {
                let dispatches =
                    untile_on_gpu(&list, program, &scratch.buffer, &plans, page_tables.as_ref().map(|(b, _)| (b, &tables_at[..])));
                add(Count::FillGpuUntiles, dispatches);
                #[cfg(test)]
                fills.gpu_untiled.fetch_add(dispatches, Ordering::Relaxed);
                for v in &verify {
                    list.CopyBufferRegion(&v.back, 0, &scratch.buffer, v.base, v.len);
                }
            }
            if let Some(s) = &stamps {
                s.stamp(&list, 1);
            }
            for (r, states, _, footprints, source) in &plans {
                let host = r.inner.host();
                let subresources: Vec<u32> = footprints.iter().map(|(i, ..)| *i).collect();
                let to = transitions(host, states, &subresources, true);
                if !to.is_empty() {
                    list.ResourceBarrier(&to);
                }
                let from = match (source, &scratch, &upload) {
                    (Some(_), Some(s), _) => &s.buffer,
                    (None, _, Some((u, _))) => u,
                    _ => continue,
                };
                for (i, footprint, _) in footprints {
                    let dst =
                        location(host, D3D12_TEXTURE_COPY_LOCATION_0 { SubresourceIndex: *i }, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX);
                    let src = location(
                        from,
                        D3D12_TEXTURE_COPY_LOCATION_0 { PlacedFootprint: *footprint },
                        D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                    );
                    list.CopyTextureRegion(&dst, 0, 0, 0, &src, None);
                }
                let back = transitions(host, states, &subresources, false);
                if !back.is_empty() {
                    list.ResourceBarrier(&back);
                }
            }
            if let Some(s) = &stamps {
                s.stamp(&list, 2);
            }
            list.Close()?;
            self.queue.ExecuteCommandLists(&[Some(list.cast()?)]);
            self.value += 1;
            self.queue.Signal(&self.fence, self.value)?;
            self.tiles.signalled(self.value);
            (allocator, list)
        };
        add(Count::FillRecordUs, recording.elapsed().as_micros() as u64);
        let textures = plans.iter().map(|(r, ..)| r.inner.host().clone()).collect();
        let sources = plans.iter().filter_map(|(.., s)| s.as_ref());
        self.flights.push(Flight {
            value: self.value,
            _allocator: allocator,
            _list: list,
            _upload: upload,
            scratch,
            _textures: textures,
            _chunks: sources.clone().flat_map(|s| s.windows.iter().map(|(c, _)| c.clone())).collect(),
            _tables: sources.map(|s| s.tables.clone()).collect(),
            submitted: Instant::now(),
            stamps,
            _page_tables: page_tables,
            verify,
        });
        Ok(())
    }

    /// Untiles the planned textures with no GPU source on the CPU into a new upload buffer of `total` bytes.
    fn untile_on_cpu(&self, device: &ID3D12Device, plans: &[Planned], total: u64) -> windows::core::Result<(ID3D12Resource, Charge)> {
        let upload = d3d::buffer(device, D3D12_HEAP_TYPE_UPLOAD, total, D3D12_RESOURCE_STATE_GENERIC_READ)?;
        let ram = charge(Owner::GpuStaging, Domain::Ram, total);
        let mut at: *mut c_void = std::ptr::null_mut();
        // SAFETY: a new upload buffer, mapped whole.
        unsafe { upload.Map(0, None, Some(&mut at))? };
        // SAFETY: the mapping is `total` bytes and nothing else uses it until the copy is recorded.
        let out = unsafe { std::slice::from_raw_parts_mut(at.cast::<u8>(), total as usize) };
        let on_cpu = || plans.iter().filter(|(.., source)| source.is_none());
        #[cfg(test)]
        between_plan_and_untile(on_cpu().map(|(r, ..)| r.inner.address));
        let untiling = Instant::now();
        let mut subresources = 0;
        for (r, _, surface, footprints, _) in on_cpu() {
            let whole = 0..surface.size();
            let volume = r.inner.desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
            let spans: Vec<Range<u64>> = footprints
                .iter()
                .map(|(_, _, rows)| if volume { None } else { span(surface, rows.slice, rows.mip) }.unwrap_or(whole.clone()))
                .collect();
            let copy = readable_spans(r.inner.address, surface.size(), spans);
            for (_, _, rows) in footprints {
                if !untile::untile(surface, &copy, rows, out) {
                    failures::failed(E_INVALIDARG, SITE, || format!("texture at {:#x}, {rows:?}", r.inner.address));
                }
            }
            subresources += footprints.len() as u64;
        }
        super::activity::add(super::activity::Count::FillUntileUs, untiling.elapsed().as_micros() as u64);
        super::activity::add(super::activity::Count::FillCpuUntiles, subresources);
        // SAFETY: as above.
        unsafe { upload.Unmap(0, None) };
        Ok((upload, ram))
    }
}

/// A texture a fill copies: its subresources' states, its layout, the footprints of the subresources it copies, and
/// where the GPU untiles it from (none: on the CPU).
type Planned<'a> =
    (&'a ComPtr<Resource>, Vec<D3D12_RESOURCE_STATES>, Surface, Vec<(u32, D3D12_PLACED_SUBRESOURCE_FOOTPRINT, Rows)>, Option<Source>);

/// Records the GPU untile of every planned texture with a GPU source into `scratch`, at its footprints, leaving
/// `scratch` in `COPY_SOURCE`; the page tables, and where each planned texture's is in them; the dispatches recorded.
///
/// # Safety
///
/// `list` is recording, and every resource named lives until it has run.
unsafe fn untile_on_gpu(
    list: &ID3D12GraphicsCommandList,
    program: &Program,
    scratch: &ID3D12Resource,
    plans: &[Planned],
    page_tables: Option<(&ID3D12Resource, &[u32])>,
) -> u64 {
    // SAFETY: the caller's.
    unsafe {
        list.ResourceBarrier(&[d3d::transition(scratch, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)]);
        program.bind(list);
        let linear = scratch.GetGPUVirtualAddress();
        let mut dispatches = 0;
        for (k, (r, _, surface, footprints, source)) in plans.iter().enumerate() {
            let Some(s) = source else { continue };
            let mut windows = [0u64; SLOTS];
            for (slot, (chunk, into)) in s.windows.iter().enumerate().take(SLOTS) {
                let Some(raw) = chunk.raw() else { continue };
                windows[slot] = raw.GetGPUVirtualAddress() + into;
            }
            if windows[0] == 0 {
                continue;
            }
            let first = windows[0];
            for w in windows.iter_mut().filter(|w| **w == 0) {
                *w = first;
            }
            let terms = s.tables.buffer.GetGPUVirtualAddress();
            let (pages, paged) = match (&s.paged, page_tables) {
                (Some((phase, entries)), Some((buffer, at))) => (
                    buffer.GetGPUVirtualAddress(),
                    Some(Paged { phase: *phase, at: at.get(k).copied().unwrap_or(0), pages: entries.len() as u32 }),
                ),
                (Some(_), None) => continue,
                (None, _) => (terms, None),
            };
            let mips = surface.plane().mip_count();
            for (_, f, rows) in footprints {
                let i = (rows.mip + rows.slice * mips) as usize;
                let made = s.tables.mips.get(i).and_then(|m| {
                    untile_gpu::dispatch(
                        m,
                        s.read.clone(),
                        paged,
                        f.Offset,
                        u64::from(f.Footprint.RowPitch),
                        rows.row_bytes as u64,
                        rows.rows,
                    )
                });
                match made {
                    Some(d) => {
                        program.dispatch(list, &windows, terms, pages, linear, &d);
                        dispatches += 1;
                        if paged.is_some() {
                            super::activity::add(super::activity::Count::FillPooled, 1);
                        }
                    }
                    None => {
                        failures::failed(E_INVALIDARG, SITE, || format!("texture at {:#x}: the GPU untile of {rows:?}", r.inner.address));
                    }
                }
            }
        }
        list.ResourceBarrier(&[d3d::transition(scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE)]);
        dispatches
    }
}

/// `words` in a new upload buffer.
fn upload_words(device: &ID3D12Device, words: &[u32]) -> windows::core::Result<(ID3D12Resource, Charge)> {
    let bytes = words.len() as u64 * 4;
    let buffer = d3d::buffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ)?;
    let mut at: *mut c_void = std::ptr::null_mut();
    // SAFETY: a new upload buffer of `bytes` bytes, mapped whole and written before any list reads it.
    unsafe {
        buffer.Map(0, None, Some(&mut at))?;
        std::ptr::copy_nonoverlapping(words.as_ptr(), at.cast::<u32>(), words.len());
        buffer.Unmap(0, None);
    }
    Ok((buffer, charge(Owner::GpuStaging, Domain::Ram, bytes)))
}

/// A heap the GPU untile reads through, and where the bytes it reads start in it.
type Window = (Arc<Chunk>, u64);

/// A page pool's pages in a block window, 2 MiB.
const POOL_BLOCK: u32 = 32;

/// The memory a window over a whole pool may commit that the title hasn't: past it, the pool is read through block
/// windows opened as its pages are used.
const POOL_COMMIT_LIMIT: u64 = 16 << 20;

/// A page pool the GPU untile reads textures through ([`pooled`]).
struct Pool {
    pages: u64,
    /// Its bytes in its section, when they are one section's in order.
    span: Option<PoolSpan>,
    windows: PoolWindows,
}

/// The windows over a page pool: one over all of it, opened the first time a texture needs it; one over each block of
/// [`POOL_BLOCK`] pages a texture's pages are in, kept while the pool is registered; or none, when the pool can't be
/// read through windows.
enum PoolWindows {
    Whole(Option<Window>),
    Blocks(HashMap<u32, Window>),
    Refused,
}

impl Pool {
    /// The pool of `pages` at `base`: its bytes in its section and how it is read, logged once with what a window over
    /// all of it would commit.
    fn new(base: u64, pages: u64) -> Pool {
        let bytes = pages * POOL_PAGE;
        let span = xsemu_memory::sections::backing(base, bytes).map(|(s, offset)| PoolSpan { section: s.id, offset, pages });
        let committed = committed(base, bytes);
        let windows = match span {
            None => PoolWindows::Refused,
            Some(_) if bytes > 1 << 32 => PoolWindows::Refused,
            Some(_) if bytes - committed > POOL_COMMIT_LIMIT => PoolWindows::Blocks(HashMap::new()),
            Some(_) => PoolWindows::Whole(None),
        };
        let how = match (&windows, span) {
            (PoolWindows::Whole(_), _) => "read through one window over it",
            (PoolWindows::Blocks(_), _) => "read through 2 MiB windows as its pages are used",
            (_, None) => "not one section's bytes in order: its textures stay on the CPU",
            _ => "past 4 GiB: its textures stay on the CPU",
        };
        eprintln!(
            "xsemu-core: d3d12_xs: texture fills: page pool at {base:#x}, {} MiB: {} MiB committed, a window over all of it would commit {} MiB more; {how}",
            bytes >> 20,
            committed >> 20,
            (bytes - committed) >> 20,
        );
        Pool { pages, span, windows }
    }
}

/// The bytes of `[base, base + bytes)` that are committed.
fn committed(base: u64, bytes: u64) -> u64 {
    let end = base + bytes;
    let (mut at, mut committed) = (base, 0);
    while at < end {
        let mut info = MEMORY_BASIC_INFORMATION::default();
        // SAFETY: a query of our own address space.
        if unsafe { VirtualQuery(Some(at as *const c_void), &mut info, size_of::<MEMORY_BASIC_INFORMATION>()) } == 0 {
            break;
        }
        let next = (info.BaseAddress as u64 + info.RegionSize as u64).clamp(at + 1, end);
        if info.State == MEM_COMMIT {
            committed += next - at;
        }
        at = next;
    }
    committed
}

/// Where the GPU untile reads the `bytes` of a texture at `address` whose pages a registered page pool's are mapped at,
/// out of order or with gaps: the windows of the pool its pages are in, in slot order, and its page table. Why not, when
/// a page is another pool's or no pool's, it needs more windows than a dispatch takes, or a window can't be opened.
fn pooled(d: &Device, fills: &Fills, address: u64, bytes: u64) -> Result<(Vec<Window>, Vec<u32>), Fallback> {
    let views: Vec<Mapped> =
        xsemu_memory::sections::within(address, bytes).iter().map(|v| (v.address, v.len, v.section.id, v.offset)).collect();
    let &(_, _, section, offset) = views.first().ok_or(Fallback::Pools)?;
    // A page no view maps reads as zeros, as the CPU untile reads it, but only where there is no memory: memory of
    // another kind there stays on the CPU.
    let mut at = address;
    for &(start, len, ..) in views.iter().chain(std::iter::once(&(address + bytes, 0, 0, 0))) {
        let mut page = at;
        while page < start {
            if readable(page, 1) {
                return Err(Fallback::Unmapped);
            }
            page = (page & !(POOL_PAGE - 1)) + POOL_PAGE;
        }
        at = at.max(start + len);
    }
    let registered = d.page_pools.list();
    let mut pools = fills.pools.lock().unwrap_or_else(|e| e.into_inner());
    pools.retain(|base, p| registered.get(base) == Some(&p.pages));
    let holds = |s: &PoolSpan| s.section == section && offset >= s.offset && offset < s.offset + s.pages * POOL_PAGE;
    let base = match pools.iter().find(|(_, p)| p.span.as_ref().is_some_and(holds)) {
        Some((&base, _)) => base,
        None => {
            let fresh: Vec<(u64, u64)> = registered.iter().filter(|(b, _)| !pools.contains_key(b)).map(|(&b, &n)| (b, n)).collect();
            for (b, n) in fresh {
                pools.insert(b, Pool::new(b, n));
            }
            *pools.iter().find(|(_, p)| p.span.as_ref().is_some_and(holds)).ok_or(Fallback::Pools)?.0
        }
    };
    let pool = pools.get_mut(&base).expect("found above");
    let span = pool.span.ok_or(Fallback::Pools)?;
    let pages = pool_pages(address, bytes, &views, &span).ok_or(Fallback::Pools)?;
    let block = match &pool.windows {
        PoolWindows::Whole(_) => None,
        PoolWindows::Blocks(_) => Some(POOL_BLOCK),
        PoolWindows::Refused => return Err(Fallback::Pools),
    };
    let (entries, blocks) = slots(&pages, block).ok_or(Fallback::Windows)?;
    let open = |at: u64, len: u64| {
        let opening = Instant::now();
        let opened = d.chunks.open(&d.gpu.device, &d.bindless, at, len);
        super::activity::add(super::activity::Count::FillHeapUs, opening.elapsed().as_micros() as u64);
        super::activity::add(super::activity::Count::FillPoolWindows, 1);
        match opened {
            Ok((chunk, into)) if chunk.raw().is_some() => Ok((chunk, into)),
            _ => Err(Fallback::NoHeap),
        }
    };
    let total = pool.pages * POOL_PAGE;
    let windows = match &mut pool.windows {
        PoolWindows::Whole(Some(w)) => vec![w.clone()],
        PoolWindows::Whole(None) => match open(base, total) {
            Ok(w) => {
                pool.windows = PoolWindows::Whole(Some(w.clone()));
                vec![w]
            }
            Err(e) => {
                pool.windows = PoolWindows::Refused;
                return Err(e);
            }
        },
        PoolWindows::Blocks(open_blocks) => {
            let mut windows = Vec::with_capacity(blocks.len());
            for b in blocks {
                let w = match open_blocks.get(&b) {
                    Some(w) => w.clone(),
                    None => {
                        let at = u64::from(b) * u64::from(POOL_BLOCK) * POOL_PAGE;
                        let w = open(base + at, (u64::from(POOL_BLOCK) * POOL_PAGE).min(total - at))?;
                        open_blocks.insert(b, w.clone());
                        w
                    }
                };
                windows.push(w);
            }
            windows
        }
        PoolWindows::Refused => return Err(Fallback::Pools),
    };
    Ok((windows, entries))
}

/// Tests: why textures a forced GPU untile left on the CPU.
#[cfg(test)]
pub(super) static CPU_WHY: Mutex<Vec<String>> = Mutex::new(Vec::new());

/// Why a texture a fill copies stays on the CPU untile, counted by subresource.
#[derive(Clone, Copy, Debug)]
enum Fallback {
    /// A volume, which the program doesn't untile.
    Volume,
    /// A texture with a subresource the console layout's address terms don't describe, or past 32-bit offsets.
    NoTerms,
    /// The bytes it fills aren't all mapped from sections, or mapped from more than one.
    Unmapped,
    Sections,
    /// Mapped from one section, its pages not in the section's order.
    OutOfOrder,
    /// Its memory is no section's, and the host couldn't open it as a heap with a buffer over it.
    NoHeap,
    /// Read through pool windows (`gpu.untile_pool_windows`): pages of more than one page pool, or of none, and pages
    /// in more block windows than a dispatch takes.
    Pools,
    Windows,
}

impl Fallback {
    fn count(self) -> super::activity::Count {
        use super::activity::Count;
        match self {
            Fallback::Volume => Count::FillCpuVolume,
            Fallback::NoTerms => Count::FillCpuNoTerms,
            Fallback::Unmapped => Count::FillCpuUnmapped,
            Fallback::Sections => Count::FillCpuSections,
            Fallback::OutOfOrder => Count::FillCpuOutOfOrder,
            Fallback::NoHeap => Count::FillCpuNoHeap,
            Fallback::Pools => Count::FillCpuPools,
            Fallback::Windows => Count::FillCpuWindows,
        }
    }
}

/// [`gpu_source`], found again only once what it depends on may have changed while `gpu.fill_plans` is on: the views
/// under the texture, the title's address space releases (an allocation's heap), the page pools and
/// `gpu.untile_pool_windows`.
fn cached_source(d: &Device, r: &Resource, tracked: &Tracked, surface: &Surface, fills: &Fills) -> Result<Source, Fallback> {
    if !super::fill_plans() {
        return gpu_source(d, r, tracked, surface, fills);
    }
    let key = [
        xsemu_memory::sections::changes(r.address, surface.size()),
        xsemu_memory::releases(),
        d.page_pools.changes(),
        u64::from(untile_gpu::pool_windows()),
    ];
    if let Some((k, found)) = &*tracked.source.lock().unwrap_or_else(|e| e.into_inner())
        && *k == key
    {
        super::activity::add(super::activity::Count::FillSourcesReused, 1);
        return found.clone();
    }
    let found = gpu_source(d, r, tracked, surface, fills);
    *tracked.source.lock().unwrap_or_else(|e| e.into_inner()) = Some((key, found.clone()));
    found
}

/// Where the GPU untile reads `r`, a texture laid out as `surface`: the host heap over all its bytes, when one run of one
/// heap with a buffer over it holds them (a section's in order, or an allocation's), kept open while the texture lives so
/// its refills find it, and the terms of its description, made once and shared. Why not, when it stays on the CPU.
///
/// The heap covers the whole texture, not only the subresources a fill copies: a heap over each fill's bytes was a new
/// heap at most refills, opened and released again, and that churn stalled the fill queue (run 519).
fn gpu_source(d: &Device, r: &Resource, tracked: &Tracked, surface: &Surface, fills: &Fills) -> Result<Source, Fallback> {
    if r.desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D {
        return Err(Fallback::Volume);
    }
    let tables = tracked
        .tables
        .get_or_init(|| {
            let key = fields(&r.desc);
            let mut shared = fills.tables.lock().unwrap_or_else(|e| e.into_inner());
            if let Some(t) = shared.get(&key).and_then(Weak::upgrade) {
                return Some(t);
            }
            let t = Arc::new(Tables::new(&d.gpu.device, surface)?);
            if shared.len() >= 64 && shared.len().is_power_of_two() {
                shared.retain(|_, w| w.strong_count() > 0);
            }
            shared.insert(key, Arc::downgrade(&t));
            Some(t)
        })
        .clone()
        .ok_or(Fallback::NoTerms)?;
    let (address, bytes) = (r.address, surface.size());
    let in_sections = !xsemu_memory::sections::within(address, bytes).is_empty();
    if in_sections && xsemu_memory::sections::backing(address, bytes).is_none() {
        let why = match xsemu_memory::sections::views(address, bytes) {
            None => Fallback::Unmapped,
            Some(v) if v.iter().all(|w| w.section.id == v[0].section.id) => Fallback::OutOfOrder,
            Some(_) => Fallback::Sections,
        };
        if !untile_gpu::pool_windows() || matches!(why, Fallback::Sections) {
            return Err(why);
        }
        let (windows, entries) = pooled(d, fills, address, bytes)?;
        return Ok(Source { windows, read: 0..bytes, tables, paged: Some(((address % POOL_PAGE) as u32, entries)) });
    }
    if !in_sections && tracked.no_heap.load(Ordering::Relaxed) {
        return Err(Fallback::NoHeap);
    }
    let opening = Instant::now();
    let opened = d.chunks.open(&d.gpu.device, &d.bindless, address, bytes);
    super::activity::add(super::activity::Count::FillHeapUs, opening.elapsed().as_micros() as u64);
    match opened {
        Ok((chunk, into)) if chunk.raw().is_some() => {
            let mut held = tracked.chunk.lock().unwrap_or_else(|e| e.into_inner());
            if !held.as_ref().is_some_and(|h| Arc::ptr_eq(h, &chunk)) {
                super::activity::add(super::activity::Count::FillHeapChanges, 1);
                *held = Some(chunk.clone());
            }
            Ok(Source { windows: vec![(chunk, into)], read: 0..bytes, tables, paged: None })
        }
        _other => {
            #[cfg(test)]
            CPU_WHY.lock().unwrap_or_else(|e| e.into_inner()).push(match &_other {
                Err(e) => format!("texture at {address:#x}: no heap: {e}"),
                Ok(_) => format!("texture at {address:#x}: a heap with no buffer over it"),
            });
            if !in_sections {
                tracked.no_heap.store(true, Ordering::Relaxed);
            }
            Err(Fallback::NoHeap)
        }
    }
}

/// A texture description's fill layout, the same for every texture placed with it: its console surface and each
/// subresource's footprint at offset 0, rows, row bytes, bytes, and the span of title bytes it reads. Made once per
/// description while `gpu.fill_plans` is on, at every fill while it's off.
pub(super) struct Layout {
    surface: Surface,
    mips: u32,
    subresources: Vec<Sub>,
}

/// A subresource of a [`Layout`].
struct Sub {
    footprint: D3D12_SUBRESOURCE_FOOTPRINT,
    rows: u32,
    row_bytes: u64,
    bytes: u64,
    /// The bytes of the texture's title memory it reads, offsets from its address; none where the layout has no span.
    span: Option<Range<u64>>,
}

impl Layout {
    /// `r`'s layout. None, the reason logged, when the Core can't untile its description.
    pub(super) fn new(device: &ID3D12Device, r: &Resource) -> Option<Layout> {
        use super::activity::{Count, add, timed};
        add(Count::FillLayouts, 1);
        let surface = timed(Count::FillSurfaceNs, || states::texture_surface(console_desc(&r.desc)).map(|s| (untile::supported(&s), s)));
        let surface = match surface {
            Ok((true, s)) => s,
            Ok((false, _)) => {
                let d = &r.desc;
                failures::failed(E_NOTIMPL, SITE, || {
                    format!(
                        "texture at {:#x} (dimension {}, format {}, {} samples, flags {:#x}): untiling depth and multisampled textures",
                        r.address, d.Dimension.0, d.Format.0, d.SampleDesc.Count, d.Flags.0
                    )
                });
                return None;
            }
            Err(hr) => {
                failures::failed(hr, SITE, || format!("texture at {:#x}: {:?}", r.address, console_desc(&r.desc)));
                return None;
            }
        };
        let (mips, volume, mut subresources) = timed(Count::FillFootprintNs, || {
            // SAFETY: a valid resource.
            let desc = unsafe { r.host().GetDesc() };
            let mips = u32::from(desc.MipLevels);
            let volume = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D;
            let count = if volume { mips } else { mips * u32::from(desc.DepthOrArraySize) };
            let subresources: Vec<Sub> = (0..count)
                .map(|i| {
                    let mut f = D3D12_PLACED_SUBRESOURCE_FOOTPRINT::default();
                    let (mut rows, mut row_bytes, mut bytes) = (0u32, 0u64, 0u64);
                    // SAFETY: one entry each.
                    unsafe {
                        device.GetCopyableFootprints(&desc, i, 1, 0, Some(&mut f), Some(&mut rows), Some(&mut row_bytes), Some(&mut bytes))
                    };
                    Sub { footprint: f.Footprint, rows, row_bytes, bytes, span: None }
                })
                .collect();
            (mips, volume, subresources)
        });
        timed(Count::FillSurfaceNs, || {
            for (i, sub) in subresources.iter_mut().enumerate() {
                let (mip, slice) = (i as u32 % mips, i as u32 / mips);
                sub.span = if volume { Some(0..surface.size()) } else { span(&surface, slice, mip) };
            }
        });
        Some(Layout { surface, mips, subresources })
    }

    /// The footprints and rows of `wanted` subresources packed one after another in a buffer from offset 0, each at
    /// the host's placement alignment, as `GetCopyableFootprints` places them one at a time; and where the next
    /// texture's start.
    pub(super) fn pack(&self, wanted: &[u32]) -> (Vec<(u32, D3D12_PLACED_SUBRESOURCE_FOOTPRINT, Rows)>, u64) {
        let align = u64::from(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
        let mut end = 0u64;
        let each = wanted
            .iter()
            .map(|&i| {
                let sub = &self.subresources[i as usize];
                let offset = end.next_multiple_of(align);
                end = (offset + sub.bytes).next_multiple_of(align);
                let f = D3D12_PLACED_SUBRESOURCE_FOOTPRINT { Offset: offset, Footprint: sub.footprint };
                let rows = Rows {
                    mip: i % self.mips,
                    slice: i / self.mips,
                    offset: offset as usize,
                    pitch: sub.footprint.RowPitch as usize,
                    rows: sub.rows,
                    row_bytes: sub.row_bytes as usize,
                    depth: sub.footprint.Depth,
                };
                (i, f, rows)
            })
            .collect();
        (each, end)
    }

    /// Whether one of the sorted `pages` holds a byte a subresource of a texture at `address` with this layout reads.
    fn holds_written(&self, pages: &[u64], address: u64) -> bool {
        self.subresources.iter().any(|s| s.span.as_ref().is_none_or(|span| written_in(pages, address + span.start..address + span.end)))
    }

    /// The number of subresources.
    pub(super) fn subresources(&self) -> usize {
        self.subresources.len()
    }

    pub(super) fn surface(&self) -> &Surface {
        &self.surface
    }
}

/// Whether one of the sorted `pages` holds a byte of `bytes`.
fn written_in(pages: &[u64], bytes: Range<u64>) -> bool {
    let first = pages.partition_point(|&p| p + PAGE <= bytes.start);
    pages.get(first).is_some_and(|&p| p < bytes.end)
}

/// The subresources of `r`, laid out as `layout`, a fill writes: those it `want`s; of a reserved texture, only those
/// with a page mapped, and, unless it is `Used`, not those whose bytes are all `covered` by newer textures, which give
/// their tiles back.
fn plan(
    device: &ID3D12Device,
    queue: &ID3D12CommandQueue,
    r: &Resource,
    layout: &Layout,
    want: &Want,
    covered: &dyn Fn(Range<u64>) -> bool,
) -> Vec<u32> {
    use super::activity::{Count, timed};
    let (pages, bare, used) = match want {
        Want::All => (None, false, false),
        Want::Written(p) => (Some(&p[..]), false, false),
        Want::Bare(p) => (Some(&p[..]), true, false),
        Want::Used(p) => (Some(&p[..]), true, true),
    };
    timed(Count::FillCommitNs, || xsemu_memory::commit::range(r.address, layout.surface.size()));
    let mut wanted = Vec::new();
    for (i, sub) in layout.subresources.iter().enumerate() {
        let i = i as u32;
        if let Some(pages) = pages
            && let Some(span) = &sub.span
            && !timed(Count::FillWrittenNs, || written_in(pages, r.address + span.start..r.address + span.end))
        {
            continue;
        }
        if let Some(reserved) = r.reserved() {
            let keep = timed(Count::FillReservedNs, || {
                if bare && reserved.mapped(i) {
                    return false;
                }
                let over =
                    !used && !reserved.packed(i) && sub.span.as_ref().is_some_and(|s| covered(r.address + s.start..r.address + s.end));
                let mapped = !over && sub.span.as_ref().is_some_and(|s| any_mapped(r.address + s.start, s.end - s.start));
                if !mapped && !(reserved.packed(i) && reserved.mapped(i)) {
                    reserved.unmap(queue, r.host(), i);
                    return false;
                }
                if mapped && let Err(e) = reserved.map(device, queue, r.host(), i) {
                    failures::failed_each(e.code().0, SITE, "a reserved texture's tiles", || format!("texture at {:#x}: {e}", r.address));
                    return false;
                }
                true
            });
            if !keep {
                continue;
            }
        }
        wanted.push(i);
    }
    wanted
}

/// Whether a page of `[address, address + len)` has memory: a section's view, or committed memory of another kind.
fn any_mapped(address: u64, len: u64) -> bool {
    let end = address + len.max(1);
    let mut page = address & !(PAGE64K - 1);
    while page < end {
        let (from, to) = (page.max(address), (page + PAGE64K).min(end));
        if xsemu_memory::sections::views(from, to - from).is_some() {
            return true;
        }
        let mut info = MEMORY_BASIC_INFORMATION::default();
        // SAFETY: a query of our own address space.
        let n = unsafe { VirtualQuery(Some(from as *const c_void), &mut info, size_of::<MEMORY_BASIC_INFORMATION>()) };
        if n != 0 && info.State == MEM_COMMIT {
            return true;
        }
        page += PAGE64K;
    }
    false
}

const PAGE64K: u64 = 0x1_0000;

/// A test's step between a fill's plan and its untile, for the fill of the texture at its address.
#[cfg(test)]
#[allow(clippy::type_complexity)]
pub(super) static BETWEEN_PLAN_AND_UNTILE: std::sync::Mutex<Option<(u64, Box<dyn FnOnce() + Send>)>> = std::sync::Mutex::new(None);

#[cfg(test)]
fn between_plan_and_untile(mut addresses: impl Iterator<Item = u64>) {
    let mut step = BETWEEN_PLAN_AND_UNTILE.lock().unwrap_or_else(|e| e.into_inner());
    if let Some((at, _)) = &*step
        && addresses.any(|a| a == *at)
        && let Some((_, step)) = step.take()
    {
        step();
    }
}

/// The `len` bytes at `address`, read only in their `spans` (offsets from `address`; the subresources a fill untiles
/// read nothing outside their own bytes), with zeros elsewhere and for the pages the Core can't read (not committed, or
/// not readable to the host); once they are, write tracking sees them as written and the texture is filled again.
/// Copied by calls that fail instead of faulting, since the title's other threads can unmap a texture's pages while its
/// fill is planned and untiled: one call a span, else a call a page.
fn readable_spans(address: u64, len: u64, mut spans: Vec<Range<u64>>) -> Vec<u8> {
    let mut bytes = vec![0_u8; len as usize];
    spans.sort_unstable_by_key(|s| s.start);
    let mut merged: Vec<Range<u64>> = Vec::with_capacity(spans.len());
    for s in spans.into_iter().map(|s| s.start.min(len)..s.end.min(len)).filter(|s| !s.is_empty()) {
        match merged.last_mut() {
            Some(last) if s.start <= last.end => last.end = last.end.max(s.end),
            _ => merged.push(s),
        }
    }
    for span in merged {
        read_into(address + span.start, &mut bytes[span.start as usize..span.end as usize]);
    }
    bytes
}

/// Copies the bytes at `address` into `into`, leaving zeros where a page can't be read.
fn read_into(address: u64, into: &mut [u8]) {
    // SAFETY: copies `into.len()` bytes of this process into `into`; the call fails instead of faulting where a page
    // can't be read.
    if unsafe { ReadProcessMemory(GetCurrentProcess(), address as *const c_void, into.as_mut_ptr().cast(), into.len(), None) }.is_ok() {
        return;
    }
    into.fill(0);
    let end = address + into.len() as u64;
    let mut at = address;
    while at < end {
        let next = ((at & !(PAGE - 1)) + PAGE).min(end);
        let part = &mut into[(at - address) as usize..(next - address) as usize];
        // SAFETY: copies part of one page of this process into `part`, which holds that many bytes; the call fails
        // instead of faulting where the page can't be read.
        let _ = unsafe { ReadProcessMemory(GetCurrentProcess(), at as *const c_void, part.as_mut_ptr().cast(), part.len(), None) };
        at = next;
    }
}

/// The barriers that take `subresources` of a texture whose subresources are in `states` to
/// `COPY_DEST`, or with `to_copy` false back from it: one for the whole texture when that's all
/// of them and they agree.
fn transitions(
    host: &ID3D12Resource,
    states: &[D3D12_RESOURCE_STATES],
    subresources: &[u32],
    to_copy: bool,
) -> Vec<D3D12_RESOURCE_BARRIER> {
    let copy = D3D12_RESOURCE_STATE_COPY_DEST;
    let barrier = |s: D3D12_RESOURCE_STATES| if to_copy { d3d::transition(host, s, copy) } else { d3d::transition(host, copy, s) };
    if subresources.len() == states.len() && states.iter().all(|&s| s == states[0]) {
        return if states[0] == copy { Vec::new() } else { vec![barrier(states[0])] };
    }
    let each = subresources.iter().filter_map(|&i| Some((i, *states.get(i as usize)?))).filter(|&(_, s)| s != copy);
    each.map(|(i, s)| {
        let mut b = barrier(s);
        // SAFETY: a transition barrier, made just above.
        unsafe { (*b.Anonymous.Transition).Subresource = i };
        b
    })
    .collect()
}

/// Whether `[address, address + len)` is committed memory the Core can read. A resident page is answered from its
/// page-table entry (`K32QueryWorkingSetEx`, 64 at a time); one that isn't, from its region's `VirtualQuery`, which
/// costs milliseconds on the title's large regions and answers for the whole region.
pub(super) fn readable(address: u64, len: u64) -> bool {
    const VALID: usize = 1;
    let bad = |protect: u32| protect & (PAGE_NOACCESS.0 | PAGE_GUARD.0) != 0;
    if len == 0 {
        return true;
    }
    let Some(end) = address.checked_add(len) else { return false };
    let mut at = address & !(PAGE - 1);
    let mut batch = [PSAPI_WORKING_SET_EX_INFORMATION::default(); 64];
    while at < end {
        let n = ((end.div_ceil(PAGE) - at / PAGE) as usize).min(batch.len());
        for (i, e) in batch[..n].iter_mut().enumerate() {
            e.VirtualAddress = (at + i as u64 * PAGE) as *mut c_void;
        }
        let size = (n * size_of::<PSAPI_WORKING_SET_EX_INFORMATION>()) as u32;
        // SAFETY: `batch` holds `n` entries; the query reads this process's own page tables.
        let queried = unsafe { K32QueryWorkingSetEx(GetCurrentProcess(), batch.as_mut_ptr().cast(), size) }.as_bool();
        let mut next = at + n as u64 * PAGE;
        for (i, e) in batch[..n].iter().enumerate() {
            // SAFETY: every bit pattern is a valid `usize`.
            let flags = if queried { unsafe { e.VirtualAttributes.Flags } } else { 0 };
            if flags & VALID != 0 {
                if bad(((flags >> 4) & 0x7FF) as u32) {
                    return false;
                }
                continue;
            }
            let page = at + i as u64 * PAGE;
            let mut info = MEMORY_BASIC_INFORMATION::default();
            // SAFETY: a query on an address of this process.
            if unsafe { VirtualQuery(Some(page as *const c_void), &mut info, size_of::<MEMORY_BASIC_INFORMATION>()) } == 0
                || info.State != MEM_COMMIT
                || bad(info.Protect.0)
            {
                return false;
            }
            next = (info.BaseAddress as u64 + info.RegionSize as u64).max(page + PAGE);
            break;
        }
        at = next;
    }
    true
}

fn location(r: &ID3D12Resource, anon: D3D12_TEXTURE_COPY_LOCATION_0, kind: D3D12_TEXTURE_COPY_TYPE) -> D3D12_TEXTURE_COPY_LOCATION {
    // SAFETY: a bitwise copy of the interface pointer without AddRef, never dropped as an owner;
    // the location is used while `r` is alive.
    D3D12_TEXTURE_COPY_LOCATION {
        pResource: std::mem::ManuallyDrop::new(Some(unsafe { std::mem::transmute_copy(r) })),
        Type: kind,
        Anonymous: anon,
    }
}

#[cfg(test)]
mod tests {
    use windows::Win32::System::Memory::{
        MEM_COMMIT, MEM_RELEASE, MEM_RESERVE, PAGE_EXECUTE_READ, PAGE_PROTECTION_FLAGS, PAGE_READONLY, PAGE_READWRITE, VirtualAlloc,
        VirtualFree, VirtualProtect,
    };

    use super::*;

    /// `pages` pages reserved, the first `committed` of them committed read-write and untouched; freed on drop.
    struct Pages(u64);

    impl Pages {
        fn new(pages: u64, committed: u64) -> Pages {
            // SAFETY: a fresh reservation of our own.
            let base = unsafe { VirtualAlloc(None, (pages * PAGE) as usize, MEM_RESERVE, PAGE_NOACCESS) } as u64;
            assert_ne!(base, 0);
            // SAFETY: inside the reservation above.
            let made = unsafe { VirtualAlloc(Some(base as *const c_void), (committed * PAGE) as usize, MEM_COMMIT, PAGE_READWRITE) };
            assert!(!made.is_null());
            Pages(base)
        }

        fn at(&self, page: u64) -> u64 {
            self.0 + page * PAGE
        }

        fn touch(&self, pages: Range<u64>) {
            for p in pages {
                // SAFETY: a committed read-write page of ours.
                unsafe { std::ptr::write_volatile(self.at(p) as *mut u8, 1) };
            }
        }

        fn protect(&self, page: u64, p: PAGE_PROTECTION_FLAGS) {
            let mut old = PAGE_PROTECTION_FLAGS::default();
            // SAFETY: a committed page of ours.
            unsafe { VirtualProtect(self.at(page) as *const c_void, PAGE as usize, p, &mut old) }.unwrap();
        }
    }

    impl Drop for Pages {
        fn drop(&mut self) {
            // SAFETY: the reservation `new` made.
            unsafe { VirtualFree(self.0 as *mut c_void, 0, MEM_RELEASE) }.unwrap();
        }
    }

    #[test]
    fn resident_and_untouched_pages_are_readable_across_batches() {
        let m = Pages::new(200, 200);
        m.touch(0..70);
        m.touch(130..200);
        // Untouched pages of a protection of their own: a region that ends, so the walk goes on to resident pages.
        for p in 70..130 {
            m.protect(p, PAGE_READONLY);
        }
        assert!(readable(m.at(0) + 0x123, 199 * PAGE), "resident pages over several batches, untouched ones between");
        assert!(readable(m.at(100), PAGE), "an untouched page alone");
        assert!(readable(m.at(5), 0), "an empty range");
    }

    #[test]
    fn resident_read_only_pages_are_readable() {
        let m = Pages::new(4, 4);
        m.touch(0..4);
        m.protect(1, PAGE_READONLY);
        m.protect(2, PAGE_EXECUTE_READ);
        // SAFETY: committed pages of ours, read so they stay in the working set.
        unsafe { (1..3).for_each(|p| _ = std::ptr::read_volatile(m.at(p) as *const u8)) };
        assert!(readable(m.at(0), 4 * PAGE), "the working set's protection bits are the PAGE_* constants");
    }

    #[test]
    fn no_access_guard_and_reserved_pages_are_not_readable_by_either_path() {
        let m = Pages::new(10, 8);
        m.touch(0..8);
        m.protect(2, PAGE_NOACCESS);
        assert!(!readable(m.at(0), 3 * PAGE), "a no-access page");
        assert!(readable(m.at(0), 2 * PAGE));
        m.protect(4, PAGE_READWRITE | PAGE_GUARD);
        assert!(!readable(m.at(3), 2 * PAGE), "a guard page");
        assert!(readable(m.at(7), PAGE));
        assert!(!readable(m.at(7), 2 * PAGE), "a page reserved, not committed");
        assert!(!readable(m.at(9), PAGE));
        assert!(!readable(u64::MAX - PAGE, 2 * PAGE), "a range past the address space");
    }

    #[test]
    fn a_copy_of_title_memory_has_zeros_where_pages_cant_be_read() {
        let m = Pages::new(4, 3);
        for p in 0..3 {
            // SAFETY: committed read-write pages of ours.
            unsafe { std::ptr::write_bytes(m.at(p) as *mut u8, p as u8 + 1, PAGE as usize) };
        }
        m.protect(1, PAGE_NOACCESS);
        let len = 4 * PAGE - 0x1000;
        let copy = readable_spans(m.at(0) + 0x800, len, std::iter::once(0..len).collect());
        assert_eq!(copy.len(), 4 * PAGE as usize - 0x1000);
        let page = |p: u64| &copy[(p * PAGE).saturating_sub(0x800) as usize..((p + 1) * PAGE - 0x800).min(copy.len() as u64) as usize];
        assert!(page(0).iter().all(|&b| b == 1), "the readable bytes as they are");
        assert!(page(1).iter().all(|&b| b == 0), "a no-access page as zeros");
        assert!(page(2).iter().all(|&b| b == 3));
        assert!(page(3).iter().all(|&b| b == 0), "and a page only reserved");
    }

    #[test]
    fn a_copy_of_some_spans_of_title_memory_reads_only_those() {
        let m = Pages::new(3, 3);
        // SAFETY: committed read-write pages of ours.
        unsafe { std::ptr::write_bytes(m.at(0) as *mut u8, 7, 3 * PAGE as usize) };
        let copy = readable_spans(m.at(0), 3 * PAGE, vec![0x180..0x300, 0x100..0x200, 2 * PAGE..2 * PAGE + 16, 3 * PAGE..4 * PAGE]);
        assert_eq!(copy.len(), 3 * PAGE as usize);
        let read: Vec<usize> = (0..copy.len()).filter(|&i| copy[i] == 7).collect();
        let want: Vec<usize> = (0x100..0x300).chain(2 * PAGE as usize..2 * PAGE as usize + 16).collect();
        assert_eq!(read, want, "the spans, merged where they overlap, and nothing past the end");
    }
}
