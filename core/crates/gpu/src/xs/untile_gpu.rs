//! Placed textures untiled on the GPU: the title's tiled bytes, read in place through the host's view of its memory as a
//! heap (`resource::Chunk`), are rearranged by the Core's own compute program into the rows the host copies into its
//! texture, so no CPU untile and no staging copy of the bytes. The program applies the same address terms the CPU
//! untile reads (`MipAddresses::terms`): an element's offset is `base + (hi(column) + hi(row)) + (lo(column) ^
//! lo(row))` with a column term per run and a row term per row, packed once per texture description ([`pack`]).
//! A 2D colour texture whose every subresource has terms takes this path; the rest stay on the CPU (`fill.rs`).
//! Plain Rust but the program and its tables on the host (Windows).

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};

use crate::formats::xg_layout::Surface;

static ON: AtomicBool = AtomicBool::new(false);

/// Sets `gpu.untile_on_gpu`: whether fills from now on untile the textures the program covers on the GPU.
pub fn set_on(on: bool) {
    ON.store(on, Ordering::Relaxed);
}

/// Whether fills untile on the GPU (`gpu.untile_on_gpu`).
pub fn on() -> bool {
    ON.load(Ordering::Relaxed)
}

static VERIFY: AtomicU32 = AtomicU32::new(0);

/// Sets `gpu.untile_verify`: one in every `every` textures the GPU untiles is read back and compared with the CPU
/// untile of the same bytes; 0, none.
pub fn set_verify(every: u32) {
    VERIFY.store(every, Ordering::Relaxed);
}

/// `gpu.untile_verify`.
pub fn verify_every() -> u32 {
    VERIFY.load(Ordering::Relaxed)
}

static POOL_WINDOWS: AtomicBool = AtomicBool::new(false);

/// Sets `gpu.untile_pool_windows`: whether a texture whose pages a page pool's are mapped at out of order is untiled
/// on the GPU through a page table over windows of the pool.
pub fn set_pool_windows(on: bool) {
    POOL_WINDOWS.store(on, Ordering::Relaxed);
}

/// Whether fills read textures through windows of their page pool (`gpu.untile_pool_windows`).
pub fn pool_windows() -> bool {
    POOL_WINDOWS.load(Ordering::Relaxed)
}

/// One subresource's address terms in the packed words, and its mip's facts.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Mip {
    /// The mip's offset in the texture's bytes, added to every element.
    pub base: u32,
    /// The bits of an offset inside one tile.
    pub low: u32,
    /// Bytes per element.
    pub element: u32,
    /// Elements per contiguous run.
    pub run: u32,
    /// Byte offsets in the packed words of the column terms (one per run) and the row terms (one per row).
    pub columns_at: u32,
    pub rows_at: u32,
    /// The elements the terms cover.
    pub width: u32,
    pub height: u32,
}

/// The address terms of every subresource of a texture, in subresource order (`mip + slice * mips`).
#[derive(Debug)]
pub struct Packed {
    pub words: Vec<u32>,
    pub mips: Vec<Mip>,
}

/// The terms of every subresource of `surface`, or none when the program can't untile all of it: a volume, depth or
/// multisampled texture, one larger than 32-bit offsets reach, or a subresource without address terms.
pub fn pack(surface: &Surface) -> Option<Packed> {
    if surface.dimension() == VOLUME || surface.depth_stencil().is_some() || u32::try_from(surface.size()).is_err() {
        return None;
    }
    let plane = surface.plane();
    let element = plane.element_bytes();
    if element == 0 {
        return None;
    }
    let (mut words, mut mips) = (Vec::new(), Vec::new());
    for slice in 0..plane.array_size() {
        for mip in 0..plane.mip_count() {
            let (width, height, _, _) = plane.mip_extent(mip)?;
            let table = surface.mip_addresses(slice, mip, width, height)?;
            let terms = table.terms();
            let at = |words: &Vec<u32>| u32::try_from(words.len() * 4).ok();
            let columns_at = at(&words)?;
            for &c in terms.columns {
                words.push(u32::try_from(c).ok()?);
            }
            let rows_at = at(&words)?;
            for &r in terms.rows {
                words.push(u32::try_from(r).ok()?);
            }
            mips.push(Mip {
                base: u32::try_from(terms.base).ok()?,
                low: u32::try_from(terms.low).ok()?,
                element: terms.element,
                run: table.run(),
                columns_at,
                rows_at,
                width: terms.width,
                height: terms.rows.len() as u32,
            });
        }
    }
    Some(Packed { words, mips })
}

/// The bytes of the resource mip `mip` of `slice` sits in: its own, or for a mip in the packed tail
/// the whole tail's, which its elements can sit anywhere in.
pub fn span(surface: &Surface, slice: u32, mip: u32) -> Option<std::ops::Range<u64>> {
    let plane = surface.plane();
    let tail = plane.unpacked_mip_count()..plane.mip_count();
    if !tail.contains(&mip) {
        return plane.mip_range_in_slice(slice, mip);
    }
    let ranges: Vec<_> = tail.filter_map(|m| plane.mip_range_in_slice(slice, m)).collect();
    Some(ranges.iter().map(|r| r.start).min()?..ranges.iter().map(|r| r.end).max()?)
}

/// XG's dimension of a volume.
const VOLUME: u32 = 4;

/// The program's constants, in `PROGRAM`'s `cbuffer` order.
pub const CONSTANTS: usize = 15;

/// The title's page, the unit a page table maps.
pub const PAGE: u64 = 0x1_0000;

/// A page table's entry for a page no view maps: it reads as zeros.
pub const UNMAPPED: u32 = u32::MAX;

/// The windows one dispatch reads a paged texture through, `t0` and `t3`..`t9`.
pub const SLOTS: usize = 8;

/// A texture read through a page table ([`pool_pages`], [`slots`]): where the texture's first byte sits in its first
/// page, the table's byte offset in its buffer, and its entries.
#[derive(Clone, Copy, Debug)]
pub struct Paged {
    pub phase: u32,
    pub at: u32,
    pub pages: u32,
}

/// A view of a section at a title address: its address, length, section and the section offset of its first byte.
pub type Mapped = (u64, u64, u64, u64);

/// A page pool's bytes in its section: the section and the offset of its first page, and its pages.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PoolSpan {
    pub section: u64,
    pub offset: u64,
    pub pages: u64,
}

/// For each page of `[address, address + bytes)`, from the one holding `address`, the page of `pool` that `views`
/// (in address order, gaps unmapped) map there, or [`UNMAPPED`]; none when a page mapped there isn't one of the pool's,
/// or isn't on its page grid.
pub fn pool_pages(address: u64, bytes: u64, views: &[Mapped], pool: &PoolSpan) -> Option<Vec<u32>> {
    let first = address & !(PAGE - 1);
    let count = (address.checked_add(bytes)? - first).div_ceil(PAGE);
    let mut out = vec![UNMAPPED; usize::try_from(count).ok()?];
    let pool_end = pool.offset.checked_add(pool.pages.checked_mul(PAGE)?)?;
    for &(at, len, section, offset) in views {
        if section != pool.section || !(at.wrapping_sub(offset)).is_multiple_of(PAGE) || at < address || len == 0 {
            return None;
        }
        let mut page = at & !(PAGE - 1);
        while page < at + len {
            let from = offset.checked_sub(at - page)?;
            if from < pool.offset || from >= pool_end {
                return None;
            }
            *out.get_mut(usize::try_from((page - first) / PAGE).ok()?)? = u32::try_from((from - pool.offset) / PAGE).ok()?;
            page += PAGE;
        }
    }
    Some(out)
}

/// A paged texture's table for the windows it is read through: a window over the whole pool (`block` none), or a window
/// over each block of `block` pages the texture's pages are in, at most [`SLOTS`]. The entries (the window's slot in
/// the top byte, the page in the window below it) and the blocks in slot order; none past [`SLOTS`] blocks or 2^16
/// pages a window.
pub fn slots(pages: &[u32], block: Option<u32>) -> Option<(Vec<u32>, Vec<u32>)> {
    let mut blocks = Vec::new();
    let mut entries = Vec::with_capacity(pages.len());
    for &p in pages {
        if p == UNMAPPED {
            entries.push(UNMAPPED);
            continue;
        }
        let (b, inside) = match block {
            None => (0, p),
            Some(n) => (p / n, p % n),
        };
        let slot = match blocks.iter().position(|&x| x == b) {
            Some(i) => i,
            None => {
                blocks.push(b);
                blocks.len() - 1
            }
        };
        if slot >= SLOTS || inside >= 1 << 16 {
            return None;
        }
        entries.push((slot as u32) << 24 | inside);
    }
    Some((entries, blocks))
}

/// The program's threads in a group along a row, as `PROGRAM` declares; each writes one dword.
pub const GROUP: u32 = 64;

/// One subresource's dispatch: `mip`'s terms, untiled into rows from byte `out` of the linear buffer, `pitch` bytes
/// apart, the first `row_bytes` of `rows` rows; `read` is the bytes of the texture the program is given, from its
/// first, outside which nothing is read; `paged`, its page table when it's read through one. Its constants and its
/// groups, or none when a value doesn't fit or there is nothing to write.
pub fn dispatch(
    mip: &Mip,
    read: std::ops::Range<u64>,
    paged: Option<Paged>,
    out: u64,
    pitch: u64,
    row_bytes: u64,
    rows: u32,
) -> Option<([u32; CONSTANTS], [u32; 2])> {
    let width = mip.width.min(u32::try_from(row_bytes / u64::from(mip.element)).ok()?);
    let height = mip.height.min(rows);
    let row_bytes = width.checked_mul(mip.element)?;
    if width == 0 || height == 0 || pitch < u64::from(row_bytes) || read.end < read.start.checked_add(4)? || !read.start.is_multiple_of(4) {
        return None;
    }
    let end = out.checked_add(pitch.checked_mul(u64::from(height - 1))?)?.checked_add(u64::from(row_bytes.next_multiple_of(4)))?;
    u32::try_from(end).ok()?;
    let constants = [
        mip.base,
        mip.low,
        mip.element,
        mip.run,
        mip.columns_at,
        mip.rows_at,
        row_bytes,
        height,
        u32::try_from(out).ok()?,
        u32::try_from(pitch).ok()?,
        u32::try_from(read.start).ok()?,
        u32::try_from(read.end).ok()?,
        paged.map_or(0, |p| p.phase),
        paged.map_or(0, |p| p.at),
        paged.map_or(0, |p| p.pages),
    ];
    if paged.is_some_and(|p| p.pages == 0 || p.phase >= PAGE as u32) {
        return None;
    }
    Some((constants, [row_bytes.div_ceil(4).div_ceil(GROUP), height]))
}

/// The untile program: thread `(x, y)` writes dword `x` of row `y`. The tiled bytes at `t0`, the packed terms at
/// `t1`, the linear rows at `u0`, the constants of [`dispatch`] at `b0`. Unpaged, `t0` starts at byte `from` of the
/// texture and holds its bytes up to `end`: a read outside them reads zero, and every load is clamped inside them (both
/// sides of HLSL's `?:` run), so a bad term can't reach memory outside them. Paged, the table at `t2` maps each page of
/// the texture to a page of one of the windows at `t0` and `t3`..`t9`; an unmapped page or a read outside `from..end`
/// reads zero, and only an entry's own window is read, at an offset the table's builder checked.
pub const PROGRAM: &str = r"
ByteAddressBuffer tiled : register(t0);
ByteAddressBuffer terms : register(t1);
ByteAddressBuffer pages : register(t2);
ByteAddressBuffer w1 : register(t3);
ByteAddressBuffer w2 : register(t4);
ByteAddressBuffer w3 : register(t5);
ByteAddressBuffer w4 : register(t6);
ByteAddressBuffer w5 : register(t7);
ByteAddressBuffer w6 : register(t8);
ByteAddressBuffer w7 : register(t9);
RWByteAddressBuffer untiled : register(u0);
cbuffer Mip : register(b0) {
    uint base; uint low; uint element; uint run; uint columns_at; uint rows_at;
    uint row_bytes; uint height; uint out_at; uint pitch; uint from; uint end;
    uint phase; uint pages_at; uint page_count;
};
uint place(uint x, uint row) {
    uint q = x / run;
    uint column = terms.Load(columns_at + q * 4);
    return base + ((column & ~low) + (row & ~low)) + ((column ^ row) & low) + (x - q * run) * element;
}
uint window_load(uint slot, uint at) {
    [forcecase] switch (slot) {
    case 1: return w1.Load(at);
    case 2: return w2.Load(at);
    case 3: return w3.Load(at);
    case 4: return w4.Load(at);
    case 5: return w5.Load(at);
    case 6: return w6.Load(at);
    case 7: return w7.Load(at);
    default: return tiled.Load(at);
    }
}
uint word_at(uint a) {
    bool inside = a >= from && a + 4 <= end;
    if (page_count == 0) {
        uint word = tiled.Load(clamp(a, from, end - 4) - from);
        return inside ? word : 0;
    }
    uint t = a + phase;
    uint e = pages.Load(pages_at + min(t >> 16, page_count - 1) * 4);
    bool mapped = inside && e != 0xffffffff;
    uint word = 0;
    [branch] if (mapped) {
        word = window_load(e >> 24, ((e & 0xffff) << 16) | (t & 0xffff));
    }
    return word;
}
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint at = id.x * 4;
    if (at >= row_bytes || id.y >= height) return;
    uint row = terms.Load(rows_at + id.y * 4);
    uint word = 0;
    if (element >= 4) {
        uint x = at / element;
        word = word_at(place(x, row) + (at - x * element));
    } else {
        [unroll] for (uint k = 0; k < 4; k++) {
            uint b = at + k;
            if (b < row_bytes) {
                uint x = b / element;
                uint a = place(x, row) + (b - x * element);
                word |= ((word_at(a & ~3u) >> ((a & 3) * 8)) & 0xff) << (k * 8);
            }
        }
    }
    untiled.Store(out_at + id.y * pitch + at, word);
}
";

#[cfg(windows)]
pub use host::{Program, Tables};

#[cfg(windows)]
mod host {
    use windows::Win32::Graphics::Direct3D12::*;
    use xsemu_telemetry::alloc::owner_scope;
    use xsemu_telemetry::{Charge, Domain, Owner, charge};

    use super::{CONSTANTS, Mip, PROGRAM, SLOTS, pack};
    use crate::formats::xg_layout::Surface;

    /// A texture description's packed terms in an upload buffer the program reads in place, made once per description.
    pub struct Tables {
        pub buffer: ID3D12Resource,
        pub mips: Vec<Mip>,
        _charge: Charge,
    }

    impl Tables {
        /// The terms of `surface`; none when [`pack`] can't, or the host can't make the buffer (logged).
        pub fn new(device: &ID3D12Device, surface: &Surface) -> Option<Tables> {
            let _scope = owner_scope(Owner::GpuObjects);
            let packed = pack(surface)?;
            let bytes = (packed.words.len() as u64 * 4).max(4);
            let made = (|| {
                let buffer = crate::d3d::buffer(device, D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_STATE_GENERIC_READ)?;
                let mut at: *mut std::ffi::c_void = std::ptr::null_mut();
                // SAFETY: a new upload buffer of `bytes` bytes, mapped whole and written once before any list reads it.
                unsafe {
                    buffer.Map(0, None, Some(&mut at))?;
                    std::ptr::copy_nonoverlapping(packed.words.as_ptr(), at.cast::<u32>(), packed.words.len());
                    buffer.Unmap(0, None);
                }
                windows::core::Result::Ok(buffer)
            })();
            match made {
                Ok(buffer) => Some(Tables { buffer, mips: packed.mips, _charge: charge(Owner::GpuStaging, Domain::Ram, bytes) }),
                Err(e) => {
                    eprintln!("xsemu-core: d3d12_xs: a texture's untile terms: {e}");
                    None
                }
            }
        }
    }

    /// The untile program and its root signature: root SRVs at `t0` and `t1`, a root UAV at `u0`, the constants at
    /// `b0`, then root SRVs at `t2` (a page table) and `t3`..`t9` (more windows).
    #[derive(Clone)]
    pub struct Program {
        root: ID3D12RootSignature,
        pipeline: ID3D12PipelineState,
    }

    impl Program {
        pub fn new(device: &ID3D12Device) -> Result<Program, String> {
            let _scope = owner_scope(Owner::GpuObjects);
            let cs = crate::shader::compile(PROGRAM, "main", "cs_5_1").map_err(|e| format!("the untile program: {e}"))?;
            let view = |kind: D3D12_ROOT_PARAMETER_TYPE, register: u32| D3D12_ROOT_PARAMETER {
                ParameterType: kind,
                Anonymous: D3D12_ROOT_PARAMETER_0 { Descriptor: D3D12_ROOT_DESCRIPTOR { ShaderRegister: register, RegisterSpace: 0 } },
                ShaderVisibility: D3D12_SHADER_VISIBILITY_ALL,
            };
            let params = [
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 0),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 1),
                view(D3D12_ROOT_PARAMETER_TYPE_UAV, 0),
                D3D12_ROOT_PARAMETER {
                    ParameterType: D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                    Anonymous: D3D12_ROOT_PARAMETER_0 {
                        Constants: D3D12_ROOT_CONSTANTS { ShaderRegister: 0, RegisterSpace: 0, Num32BitValues: CONSTANTS as u32 },
                    },
                    ShaderVisibility: D3D12_SHADER_VISIBILITY_ALL,
                },
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 2),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 3),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 4),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 5),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 6),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 7),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 8),
                view(D3D12_ROOT_PARAMETER_TYPE_SRV, 9),
            ];
            let desc = D3D12_ROOT_SIGNATURE_DESC { NumParameters: params.len() as u32, pParameters: params.as_ptr(), ..Default::default() };
            let root = crate::d3d::root_signature(device, &desc).map_err(|e| format!("the untile root signature: {e}"))?;
            let desc = D3D12_COMPUTE_PIPELINE_STATE_DESC {
                // SAFETY: a bitwise copy of the root signature without AddRef, alive for this call.
                pRootSignature: unsafe { std::mem::transmute_copy(&root) },
                CS: D3D12_SHADER_BYTECODE { pShaderBytecode: cs.as_ptr().cast(), BytecodeLength: cs.len() },
                ..Default::default()
            };
            // SAFETY: every pointer in the description is alive for the call.
            let pipeline = unsafe { device.CreateComputePipelineState(&desc) }.map_err(|e| format!("the untile pipeline: {e}"))?;
            Ok(Program { root, pipeline })
        }

        /// Sets the program on `list`, before its dispatches.
        pub fn bind(&self, list: &ID3D12GraphicsCommandList) {
            // SAFETY: a recording list; the program lives with the fill queue, past every list it records into.
            unsafe {
                list.SetComputeRootSignature(&self.root);
                list.SetPipelineState(&self.pipeline);
            }
        }

        /// Records one subresource's dispatch: the texture's tiled bytes from GPU address `windows[0]` (and, paged,
        /// the other windows from the rest, with the page table at `pages`), the terms from `terms`, the rows into
        /// `linear` (in `UNORDERED_ACCESS`), with [`super::dispatch`]'s constants and groups. A slot no window takes
        /// names `windows[0]`, and `pages` is any buffer when the dispatch isn't paged: the program reads neither then.
        pub fn dispatch(
            &self,
            list: &ID3D12GraphicsCommandList,
            windows: &[u64; SLOTS],
            terms: u64,
            pages: u64,
            linear: u64,
            (constants, [x, y]): &([u32; CONSTANTS], [u32; 2]),
        ) {
            // SAFETY: a recording list with the program bound; the addresses are of buffers alive until it has run,
            // and the program reads no further than the constants and the page table say.
            unsafe {
                list.SetComputeRootShaderResourceView(0, windows[0]);
                list.SetComputeRootShaderResourceView(1, terms);
                list.SetComputeRootUnorderedAccessView(2, linear);
                list.SetComputeRoot32BitConstants(3, CONSTANTS as u32, constants.as_ptr().cast(), 0);
                list.SetComputeRootShaderResourceView(4, pages);
                for (i, &w) in windows.iter().enumerate().skip(1) {
                    list.SetComputeRootShaderResourceView(4 + i as u32, w);
                }
                list.Dispatch(*x, *y, 1);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::formats::xg_layout::Desc;
    use crate::xs::states::texture_surface;
    use crate::xs::untile::{self, Rows};

    fn surface(dimension: u32, width: u64, height: u32, slices: u16, mips: u16, format: u32) -> Surface {
        texture_surface(Desc { dimension, alignment: 0, width, height, slices, mips, format, samples: 1, quality: 0, layout: 0, flags: 0 })
            .unwrap()
    }

    /// What `PROGRAM` writes for one dispatch, thread by thread, as its HLSL reads.
    fn run(constants: &[u32; CONSTANTS], groups: [u32; 2], terms: &[u32], tiled: &[u8], linear: &mut [u8]) {
        run_paged(constants, groups, terms, &[tiled], &[], linear);
    }

    /// [`run`] through a page table: `windows` are `t0` and `t3`.., `pages` the table's buffer.
    fn run_paged(constants: &[u32; CONSTANTS], [gx, gy]: [u32; 2], terms: &[u32], windows: &[&[u8]], pages: &[u32], linear: &mut [u8]) {
        let [base, low, element, run, columns_at, rows_at, row_bytes, height, out_at, pitch, from, end, phase, pages_at, page_count] =
            *constants;
        let tiled = windows[0];
        let load = |words: &[u8], a: u32| u32::from_le_bytes(words[a as usize..a as usize + 4].try_into().unwrap());
        let term = |a: u32| terms[a as usize / 4];
        let place = |x: u32, row: u32| {
            let q = x / run;
            let column = term(columns_at + q * 4);
            base.wrapping_add((column & !low).wrapping_add(row & !low))
                .wrapping_add((column ^ row) & low)
                .wrapping_add((x - q * run) * element)
        };
        let word_at = |a: u32| {
            let inside = a >= from && a.checked_add(4).is_some_and(|e| e <= end);
            if page_count == 0 {
                let word = load(tiled, a.clamp(from, end - 4) - from);
                return if inside { word } else { 0 };
            }
            let t = a + phase;
            let e = pages[(pages_at / 4 + (t >> 16).min(page_count - 1)) as usize];
            if !inside || e == UNMAPPED {
                return 0;
            }
            load(windows[(e >> 24) as usize], ((e & 0xffff) << 16) | (t & 0xffff))
        };
        for y in 0..gy {
            for tx in 0..gx * GROUP {
                let at = tx * 4;
                if at >= row_bytes || y >= height {
                    continue;
                }
                let row = term(rows_at + y * 4);
                let mut word = 0;
                if element >= 4 {
                    let x = at / element;
                    word = word_at(place(x, row) + (at - x * element));
                } else {
                    for k in 0..4 {
                        let b = at + k;
                        if b < row_bytes {
                            let x = b / element;
                            let a = place(x, row) + (b - x * element);
                            word |= ((word_at(a & !3) >> ((a & 3) * 8)) & 0xff) << (k * 8);
                        }
                    }
                }
                let o = (out_at + y * pitch + at) as usize;
                linear[o..o + 4].copy_from_slice(&word.to_le_bytes());
            }
        }
    }

    /// Every subresource the program untiles from the packed terms comes out as the CPU untile puts it, from bytes
    /// that differ everywhere.
    fn matches_the_cpu_untile(s: &Surface) {
        let packed = pack(s).expect("a texture the program covers");
        let plane = s.plane();
        let element = plane.element_bytes() as u64;
        let tiled: Vec<u8> = (0..s.size()).map(|i| (i ^ (i >> 8) ^ (i >> 16)).wrapping_mul(31) as u8).collect();
        let mut offset = 0u64;
        let mut subresources = Vec::new();
        for slice in 0..plane.array_size() {
            for mip in 0..plane.mip_count() {
                let (w, h, _, _) = plane.mip_extent(mip).unwrap();
                let row_bytes = u64::from(w) * element;
                let pitch = row_bytes.next_multiple_of(256);
                subresources.push((mip, slice, offset, pitch, row_bytes, h));
                offset = (offset + pitch * u64::from(h)).next_multiple_of(512);
            }
        }
        assert_eq!(packed.mips.len(), subresources.len());
        let (mut cpu, mut gpu) = (vec![0u8; offset as usize], vec![0u8; offset as usize]);
        for (i, &(mip, slice, out, pitch, row_bytes, rows)) in subresources.iter().enumerate() {
            let r = Rows { mip, slice, offset: out as usize, pitch: pitch as usize, rows, row_bytes: row_bytes as usize, depth: 1 };
            assert!(untile::untile(s, &tiled, &r, &mut cpu), "{r:?}");
            let d = dispatch(&packed.mips[i], 0..s.size(), None, out, pitch, row_bytes, rows).expect("a dispatch");
            run(&d.0, d.1, &packed.words, &tiled, &mut gpu);
            let own = span(s, slice, mip).unwrap();
            let mut alone = vec![0u8; offset as usize];
            let d = dispatch(&packed.mips[i], own.clone(), None, out, pitch, row_bytes, rows).expect("a dispatch of its own bytes");
            run(&d.0, d.1, &packed.words, &tiled[own.start as usize..own.end as usize], &mut alone);
            for y in 0..rows as usize {
                let at = out as usize + y * pitch as usize;
                let row = at..at + row_bytes as usize;
                assert_eq!(gpu[row.clone()], cpu[row.clone()], "mip {mip}, slice {slice}, row {y}");
                assert_eq!(alone[row.clone()], cpu[row], "mip {mip}, slice {slice}, row {y}, given only its own bytes");
            }
        }
    }

    #[test]
    fn the_program_untiles_as_the_cpu_does() {
        matches_the_cpu_untile(&surface(3, 64, 64, 1, 1, 28));
        matches_the_cpu_untile(&surface(3, 200, 120, 3, 0, 28));
        matches_the_cpu_untile(&surface(3, 256, 256, 2, 0, 71));
        matches_the_cpu_untile(&surface(3, 512, 64, 1, 4, 61));
        matches_the_cpu_untile(&surface(3, 1024, 1024, 1, 0, 2));
        matches_the_cpu_untile(&surface(3, 130, 70, 1, 0, 49));
        matches_the_cpu_untile(&surface(3, 2048, 2048, 1, 0, 98));
    }

    /// A texture whose pages a pool's pages are mapped at out of order, one page unmapped, untiles through its page
    /// table as the CPU untile does from its bytes (the unmapped page's as zeros): through one window over the pool,
    /// and through a window over each block of the pool its pages are in.
    fn shuffled_through_a_pool(s: &Surface, phase: u64, block: bool) {
        let packed = pack(s).unwrap();
        let size = s.size();
        let tiled: Vec<u8> = (0..size).map(|i| (i ^ (i >> 8) ^ (i >> 16)).wrapping_mul(31) as u8).collect();
        let address = 0x7_0000_0000 + phase;
        let first = address & !(PAGE - 1);
        let count = (address + size - first).div_ceil(PAGE);
        let in_pool = 3 * count;
        let (section, pool_offset) = (7, 5 * PAGE);
        let unmapped = (count > 2).then_some(count / 2);
        let mut pool = vec![0u8; (in_pool * PAGE) as usize];
        let (mut views, mut want_tiled) = (Vec::new(), tiled.clone());
        for k in 0..count {
            let page = first + k * PAGE;
            let (lo, hi) = (page.max(address), (page + PAGE).min(address + size));
            let mine = (lo - address) as usize..(hi - address) as usize;
            if Some(k) == unmapped {
                want_tiled[mine].fill(0);
                continue;
            }
            let at = (count - 1 - k) * 3 * PAGE + PAGE + (lo - page);
            pool[at as usize..(at + hi - lo) as usize].copy_from_slice(&tiled[mine]);
            views.push((lo, hi - lo, section, pool_offset + at));
        }
        let span = PoolSpan { section, offset: pool_offset, pages: in_pool };
        let pages = pool_pages(address, size, &views, &span).expect("pages of the pool");
        assert_eq!(pages.len() as u64, count);
        let n = block.then(|| in_pool.div_ceil(SLOTS as u64) as u32);
        let (entries, blocks) = slots(&pages, n).expect("windows enough");
        let windows: Vec<&[u8]> = match n {
            None => vec![&pool],
            Some(n) => blocks
                .iter()
                .map(|&b| &pool[(u64::from(b * n) * PAGE) as usize..(u64::from((b + 1) * n) * PAGE).min(pool.len() as u64) as usize])
                .collect(),
        };
        let paged = Paged { phase: (address - first) as u32, at: 0, pages: entries.len() as u32 };
        let plane = s.plane();
        let element = u64::from(plane.element_bytes());
        let mut offset = 0u64;
        let mut subresources = Vec::new();
        for slice in 0..plane.array_size() {
            for mip in 0..plane.mip_count() {
                let (w, h, _, _) = plane.mip_extent(mip).unwrap();
                let row_bytes = u64::from(w) * element;
                let pitch = row_bytes.next_multiple_of(256);
                subresources.push((mip, slice, offset, pitch, row_bytes, h));
                offset = (offset + pitch * u64::from(h)).next_multiple_of(512);
            }
        }
        let (mut cpu, mut gpu) = (vec![0u8; offset as usize], vec![0u8; offset as usize]);
        for (i, &(mip, slice, out, pitch, row_bytes, rows)) in subresources.iter().enumerate() {
            let r = Rows { mip, slice, offset: out as usize, pitch: pitch as usize, rows, row_bytes: row_bytes as usize, depth: 1 };
            assert!(untile::untile(s, &want_tiled, &r, &mut cpu), "{r:?}");
            let d = dispatch(&packed.mips[i], 0..size, Some(paged), out, pitch, row_bytes, rows).expect("a paged dispatch");
            run_paged(&d.0, d.1, &packed.words, &windows, &entries, &mut gpu);
            for y in 0..rows as usize {
                let row = out as usize + y * pitch as usize..out as usize + y * pitch as usize + row_bytes as usize;
                assert_eq!(gpu[row.clone()], cpu[row], "phase {phase:#x}, blocks {block}, mip {mip}, slice {slice}, row {y}");
            }
        }
    }

    #[test]
    fn a_texture_shuffled_through_a_pool_untiles_as_the_cpu_does() {
        for block in [false, true] {
            shuffled_through_a_pool(&surface(3, 512, 512, 1, 0, 28), 0, block);
            shuffled_through_a_pool(&surface(3, 1024, 512, 2, 0, 71), 0, block);
            shuffled_through_a_pool(&surface(3, 300, 200, 1, 0, 61), 0x1000, block);
            shuffled_through_a_pool(&surface(3, 256, 256, 3, 3, 2), 0x3000, block);
        }
    }

    #[test]
    fn a_page_table_takes_only_one_pools_pages_on_its_grid() {
        let pool = PoolSpan { section: 3, offset: 0x10_0000, pages: 4 };
        let at = 0x5_0000_0000;
        let pages = pool_pages(at, 3 * PAGE, &[(at, PAGE, 3, 0x13_0000), (at + 2 * PAGE, PAGE, 3, 0x10_0000)], &pool);
        assert_eq!(pages, Some(vec![3, UNMAPPED, 0]), "in any order, gaps unmapped");
        assert_eq!(pool_pages(at, PAGE, &[(at, PAGE, 4, 0x10_0000)], &pool), None, "another section");
        assert_eq!(pool_pages(at, PAGE, &[(at, PAGE, 3, 0x14_0000)], &pool), None, "past the pool");
        assert_eq!(pool_pages(at, PAGE, &[(at, PAGE, 3, 0x0f_0000)], &pool), None, "before the pool");
        assert_eq!(pool_pages(at, PAGE, &[(at, PAGE, 3, 0x10_1000)], &pool), None, "off its page grid");
        assert_eq!(slots(&[0, 5, UNMAPPED, 9], None), Some((vec![0, 5, UNMAPPED, 9], vec![0])));
        assert_eq!(slots(&[9, 1, 2, 17], Some(8)), Some((vec![1, 1 << 24 | 1, 1 << 24 | 2, 2 << 24 | 1], vec![1, 0, 2])));
        let spread: Vec<u32> = (0..9).map(|b| b * 8).collect();
        assert_eq!(slots(&spread, Some(8)), None, "past the windows a dispatch takes");
        assert_eq!(slots(&[1 << 16], None), None, "past a window's 32-bit offsets");
    }

    #[test]
    fn volumes_stay_on_the_cpu() {
        let volume = texture_surface(Desc {
            dimension: 4,
            alignment: 0,
            width: 32,
            height: 32,
            slices: 32,
            mips: 1,
            format: 28,
            samples: 1,
            quality: 0,
            layout: 261,
            flags: 0,
        })
        .unwrap();
        assert!(untile::supported(&volume), "a volume the CPU untiles");
        assert!(pack(&volume).is_none());
    }

    #[test]
    fn a_dispatch_reads_and_writes_only_inside_its_bounds() {
        let mip = Mip { base: 0, low: 0xff, element: 4, run: 4, columns_at: 0, rows_at: 64, width: 16, height: 8 };
        let (c, groups) = dispatch(&mip, 0..4096, None, 512, 256, 64, 8).unwrap();
        assert_eq!(groups, [1, 8]);
        assert_eq!(c[6], 64, "row bytes");
        assert_eq!(c[10..], [0, 4096, 0, 0, 0], "the bytes it reads, not paged");
        let paged = Paged { phase: 0x1000, at: 64, pages: 2 };
        assert_eq!(dispatch(&mip, 0..4096, Some(paged), 512, 256, 64, 8).unwrap().0[12..], [0x1000, 64, 2], "paged");
        assert!(dispatch(&mip, 0..4096, Some(Paged { pages: 0, ..paged }), 512, 256, 64, 8).is_none(), "an empty table");
        assert!(dispatch(&mip, 0..4096, Some(Paged { phase: 0x1_0000, ..paged }), 512, 256, 64, 8).is_none(), "a phase past a page");
        assert_eq!(dispatch(&mip, 0..4096, None, 512, 256, 1024, 100).unwrap().0[6..8], [64, 8], "clamped to the terms");
        assert!(dispatch(&mip, 0..4096, None, 0, 32, 64, 8).is_none(), "a pitch shorter than a row");
        assert!(dispatch(&mip, 0..4096, None, u64::from(u32::MAX), 256, 64, 8).is_none(), "rows past 32-bit offsets");
        assert!(dispatch(&mip, 0..1 << 32, None, 0, 256, 64, 8).is_none(), "a texture past 32-bit offsets");
        assert!(dispatch(&mip, 0..4096, None, 0, 256, 2, 8).is_none(), "less than an element");
        assert!(dispatch(&mip, 256..258, None, 0, 256, 64, 8).is_none(), "less than a dword to read");
        assert!(dispatch(&mip, 258..4096, None, 0, 256, 64, 8).is_none(), "bytes from off a dword");
    }
}
