//! The host side of the dynamic table (`xsemu_shader::binding::dynamic`): the buffer shaders look descriptors up in by
//! their words and write their requests into, CPU-visible so the binder reads the requests and writes the entries in
//! place. Each looked-up descriptor takes a remap entry of a range kept for them, mirrored from its words as a heap
//! slot is (a T# noted against the memory it names under an address of no title memory, [`ADDRESSES`], so it is
//! mirrored again when that memory's resource changes), and a bucket naming that entry. Requests are taken from the
//! ring as far as the first one still being written, so work still running when a sync comes loses none. Entries stay
//! for the device's life; once a range is used up, further words are named once and read the null descriptor.

use std::collections::HashMap;
use std::sync::Mutex;

use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_R32_TYPELESS;
use xsemu_shader::binding::dynamic::{
    BYTES, HEADER, MAX_REQUESTS, PROBES, RECORD, REQUESTED, REQUESTED_BITS, REQUESTS, RESOURCE_BUCKET, RESOURCE_BUCKETS, RESOURCES,
    SAMPLER_BUCKET, SAMPLER_BUCKETS, SAMPLERS, hash, report,
};
use xsemu_telemetry::Owner;
use xsemu_telemetry::ranges::{Span, span_of};

use super::{Bindless, buffer_desc};

/// Remap entries kept for looked-up T#s and S#s: a quarter of their buckets, so even a full range leaves each probe
/// run of [`PROBES`] mostly empty.
pub const RESOURCE_SLOTS: u32 = RESOURCE_BUCKETS / 4;
pub const SAMPLER_SLOTS: u32 = SAMPLER_BUCKETS / 4;
/// What [`Held::slots`] holds for words none of whose buckets was empty: no slot, so they are named once and read null.
const UNPLACED: u32 = u32::MAX;
/// The addresses looked-up T# slot `n` is noted under, `ADDRESSES + 32 * n`: past the 57-bit address space, so no
/// title memory or heap holds them.
const ADDRESSES: u64 = 0xFFFF_0000_0000_0000;

/// A bank and its words, zero past their number, as a request names them.
type Key = (u32, u32, [u32; 8]);

pub(super) struct Dynamic {
    buffer: ID3D12Resource,
    at: *mut u8,
    _span: Span,
    /// The first resource remap entry and the first sampler remap entry of the ranges kept for looked-up descriptors.
    resources: u32,
    samplers: u32,
    held: Mutex<Held>,
}

#[derive(Default)]
struct Held {
    slots: HashMap<Key, u32>,
    /// Each T# slot's words, by slot.
    words: HashMap<u32, [u32; 8]>,
    used: [u32; 2],
    named: [bool; 2],
    /// The count of the next request to take.
    taken: u32,
}

impl Dynamic {
    /// The buffer, in CPU-visible memory a shader can write, zeroed.
    pub(super) fn new(device: &ID3D12Device, resources: u32, samplers: u32) -> windows::core::Result<Dynamic> {
        let heap = D3D12_HEAP_PROPERTIES {
            Type: D3D12_HEAP_TYPE_CUSTOM,
            CPUPageProperty: D3D12_CPU_PAGE_PROPERTY_WRITE_BACK,
            MemoryPoolPreference: D3D12_MEMORY_POOL_L0,
            ..Default::default()
        };
        let desc = buffer_desc(BYTES.into(), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        let mut r: Option<ID3D12Resource> = None;
        // SAFETY: valid descriptions and out pointer.
        unsafe { device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, None, &mut r)? };
        let buffer = r.ok_or_else(|| windows::core::Error::from(windows::Win32::Foundation::E_OUTOFMEMORY))?;
        let mut at = std::ptr::null_mut();
        // SAFETY: a CPU-visible buffer, mapped whole for its lifetime.
        unsafe { buffer.Map(0, None, Some(&mut at))? };
        let at = at.cast::<u8>();
        // SAFETY: the mapping holds BYTES bytes.
        unsafe { std::ptr::write_bytes(at, 0, BYTES as usize) };
        Ok(Dynamic {
            buffer,
            _span: span_of(at as u64, BYTES.into(), Owner::GpuDescriptors),
            at,
            resources,
            samplers,
            held: Mutex::new(Held::default()),
        })
    }

    pub(super) fn view_desc() -> D3D12_UNORDERED_ACCESS_VIEW_DESC {
        D3D12_UNORDERED_ACCESS_VIEW_DESC {
            Format: DXGI_FORMAT_R32_TYPELESS,
            ViewDimension: D3D12_UAV_DIMENSION_BUFFER,
            Anonymous: D3D12_UNORDERED_ACCESS_VIEW_DESC_0 {
                Buffer: D3D12_BUFFER_UAV {
                    FirstElement: 0,
                    NumElements: BYTES / 4,
                    StructureByteStride: 0,
                    CounterOffsetInBytes: 0,
                    Flags: D3D12_BUFFER_UAV_FLAG_RAW,
                },
            },
        }
    }

    pub(super) fn buffer(&self) -> &ID3D12Resource {
        &self.buffer
    }

    fn dword(&self, byte: u32) -> u32 {
        // SAFETY: inside the mapping; the GPU may write it meanwhile, so it's read once, as it is.
        unsafe { self.at.add(byte as usize).cast::<u32>().read_volatile() }
    }

    fn set(&self, byte: u32, value: u32) {
        // SAFETY: inside the mapping.
        unsafe { self.at.add(byte as usize).cast::<u32>().write_volatile(value) }
    }

    /// The requests shaders finished writing since the last take, each bank and its words, the malformed left out:
    /// from the ring up to the first record not yet holding its request's tag. The tag and the count are read again
    /// after the words: a record rewritten meanwhile, or claimed again (its words maybe half written), ends the take. With more requests written than the ring holds, the untaken ones were
    /// overwritten or are being, so they're skipped. Every hash bit is cleared, so words a wave still misses (those
    /// skipped among them) are asked for again.
    fn take(&self, taken: &mut u32) -> Vec<Key> {
        let count = self.dword(HEADER);
        if count.wrapping_sub(*taken) > MAX_REQUESTS {
            *taken = count;
        }
        let mut keys = Vec::new();
        while *taken != count {
            let at = REQUESTS + (*taken & (MAX_REQUESTS - 1)) * RECORD;
            let tag = taken.wrapping_add(1);
            if self.dword(at) != tag {
                break;
            }
            let shape = self.dword(at + 4);
            let (bank, len) = (shape & 0xFF, shape >> 8);
            let well_formed = matches!((bank, len), (0, 4 | 8) | (1, 4));
            let words: [u32; 8] =
                std::array::from_fn(|k| if well_formed && (k as u32) < len { self.dword(at + 8 + 4 * k as u32) } else { 0 });
            if self.dword(at) != tag || self.dword(HEADER).wrapping_sub(*taken) > MAX_REQUESTS {
                break;
            }
            if well_formed {
                keys.push((bank, len, words));
            }
            *taken = tag;
        }
        for w in 0..REQUESTED_BITS / 32 {
            self.set(REQUESTED + 4 * w, 0);
        }
        keys
    }

    /// The byte of `key`'s first empty bucket among the [`PROBES`] a lookup tries, if any.
    fn bucket(&self, key: &Key) -> Option<u32> {
        let (bank, len, words) = key;
        let (table, buckets, size, keys) = match bank {
            0 => (RESOURCES, RESOURCE_BUCKETS, RESOURCE_BUCKET, 8),
            _ => (SAMPLERS, SAMPLER_BUCKETS, SAMPLER_BUCKET, 4),
        };
        let h = hash(&words[..*len as usize]);
        (0..PROBES).map(|p| table + (h.wrapping_add(p) & (buckets - 1)) * size).find(|&at| self.dword(at + 4 * keys) == 0)
    }

    /// Fills the bucket at byte `at` with `key`, naming remap entry `position`: the words first, the entry last.
    fn fill(&self, at: u32, key: &Key, position: u32) {
        let keys = if key.0 == 0 { 8 } else { 4 };
        for (k, &w) in key.2[..keys].iter().enumerate() {
            self.set(at + 4 * k as u32, w);
        }
        self.set(at + 4 * keys as u32, position + 1);
    }
}

impl Bindless {
    /// Mirrors the descriptors shaders asked for since the last sync and enters them in the table, so the draws and
    /// dispatches recorded from now on find them.
    pub fn take_dynamic(&self) {
        let d = &self.dynamic;
        let mut held = d.held.lock().unwrap_or_else(|e| e.into_inner());
        let mut taken = held.taken;
        let keys = d.take(&mut taken);
        held.taken = taken;
        for key in keys {
            if held.slots.contains_key(&key) {
                continue;
            }
            let bank = key.0 as usize;
            let most = [RESOURCE_SLOTS, SAMPLER_SLOTS][bank];
            if held.used[bank] >= most {
                if !std::mem::replace(&mut held.named[bank], true) {
                    super::super::failures::failed(
                        super::super::com::E_OUTOFMEMORY,
                        "a shader's descriptor looked up by its words",
                        || format!("all {most} entries for {} looked up by their words are in use", ["T#s", "S#s"][bank]),
                    );
                }
                continue;
            }
            let Some(at) = d.bucket(&key) else {
                held.slots.insert(key, UNPLACED);
                super::super::failures::failed(super::super::com::E_OUTOFMEMORY, "a shader's descriptor looked up by its words", || {
                    format!("the buckets of {:08x?} are full", key.2)
                });
                continue;
            };
            let slot = held.used[bank];
            held.used[bank] += 1;
            held.slots.insert(key, slot);
            let position = match key.0 {
                0 => {
                    held.words.insert(slot, key.2);
                    let index = d.resources + slot;
                    self.mirror_slot(index, ADDRESSES + 32 * u64::from(slot), &key.2, true);
                    index
                }
                _ => {
                    let index = d.samplers + slot;
                    self.mirror_sampler_slot(index, &[key.2[0], key.2[1], key.2[2], key.2[3]]);
                    index
                }
            };
            d.fill(at, &key, position);
        }
    }

    /// Whether the program tagged `tag` (`xsemu_shader::translate::report_tag`) reported an image access outside the
    /// common case, so its builds from now on are for every case (no `Known::images_common`).
    pub fn reported(&self, tag: u64) -> bool {
        self.dynamic.dword(report(tag)) != 0
    }

    /// Mirrors again the looked-up T# slots among `addresses` (stale or starved slots), from their words.
    pub fn sync_dynamic(&self, addresses: &[u64]) {
        let d = &self.dynamic;
        let again: Vec<(u32, [u32; 8])> = {
            let held = d.held.lock().unwrap_or_else(|e| e.into_inner());
            addresses
                .iter()
                .filter(|&&a| a >= ADDRESSES)
                .filter_map(|&a| {
                    let slot = ((a - ADDRESSES) / 32) as u32;
                    held.words.get(&slot).map(|w| (slot, *w))
                })
                .collect()
        };
        for (slot, words) in again {
            self.mirror_slot(d.resources + slot, ADDRESSES + 32 * u64::from(slot), &words, true);
        }
    }
}
