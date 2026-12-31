//! Descriptors that reach a program in SGPRs from somewhere no table or heap load can be traced to (loaded from an
//! address the program works out, built or changed by scalar ALU, chosen between definitions): the console reads
//! whatever words the SGPRs hold, so the shader looks those words up in the dynamic table
//! ([`crate::binding::dynamic`]) as it runs, and takes the remap position the host mirrored them into. Words the table
//! doesn't hold read remap position 0, null in both remaps, and the wave's first lane asks the host for them, once per
//! hash until the host's next take. No step branches: a lane that doesn't ask writes through the null view.

use super::descriptors::Bank;
use super::{Ctx, NU, Slot, Value};
use crate::binding::{Bindings, dynamic};
use crate::dxil::entry::shape;
use crate::dxil::{Attr, BinOp, Pred};

/// The remap position of the `count`-dword descriptor of `bank` in SGPRs from `first`, as the dynamic table holds it.
pub(super) fn position(cx: &mut Ctx<'_, '_>, first: u8, count: u8, bank: Bank) -> Value {
    let words: Vec<Value> = (0..count).map(|i| cx.get(Slot::from(first) + u16::from(i))).collect();
    let (table, buckets, bucket, keys, kind) = match bank {
        Bank::Resource => (dynamic::RESOURCES, dynamic::RESOURCE_BUCKETS, dynamic::RESOURCE_BUCKET, 8, 0),
        Bank::Sampler => (dynamic::SAMPLERS, dynamic::SAMPLER_BUCKETS, dynamic::SAMPLER_BUCKET, 4, 1),
    };
    let index = cx.bindings_dword(Bindings::DYNAMIC_DWORD);
    let view = cx.heap_view(index, shape::RAW_BUFFER, true, 0, false);
    let hash = hash(cx, &words);
    let zero = cx.i32(0);
    let mut found = zero;
    for probe in 0..dynamic::PROBES {
        let k = cx.i32(probe.into());
        let at = cx.b.bin(BinOp::Add, hash, k);
        let mask = cx.i32((buckets - 1).into());
        let at = cx.b.bin(BinOp::And, at, mask);
        let size = cx.i32(bucket.into());
        let at = cx.b.bin(BinOp::Mul, at, size);
        let base = cx.i32(table.into());
        let at = cx.b.bin(BinOp::Add, at, base);
        let mut held = cx.b.module.i1(true);
        let mut entry = zero;
        for row in 0..=keys / 4 {
            let offset = cx.i32((16 * row).into());
            let row_at = cx.b.bin(BinOp::Add, at, offset);
            let loaded = cx.raw_load(view, row_at, None, if row == keys / 4 { 0x1 } else { 0xF });
            if row == keys / 4 {
                entry = cx.b.extract_value(loaded, 0);
                continue;
            }
            for c in 0..4 {
                let w = words.get((4 * row + c) as usize).copied().unwrap_or(zero);
                let got = cx.b.extract_value(loaded, c);
                let same = cx.b.cmp(Pred::IEq, got, w);
                held = cx.b.bin(BinOp::And, held, same);
            }
        }
        let filled = cx.b.cmp(Pred::INe, entry, zero);
        let hit = cx.b.bin(BinOp::And, held, filled);
        found = cx.b.select(hit, entry, found);
    }
    let missed = cx.b.cmp(Pred::IEq, found, zero);
    let one = cx.i32(1);
    let entry = cx.b.bin(BinOp::Sub, found, one);
    let position = cx.b.select(missed, zero, entry);
    request(cx, index, hash, missed, kind, &words);
    position
}

/// Reports that an image access found, as it runs, what the program wasn't built for (`hit`, uniform): 1 into the
/// program's word of [`dynamic::REPORTS`], through the null view where it didn't.
pub(super) fn report(cx: &mut Ctx<'_, '_>, hit: Value) {
    let index = cx.bindings_dword(Bindings::DYNAMIC_DWORD);
    let null = cx.null_write_index();
    let i = cx.b.select(hit, index, null);
    let view = cx.heap_view(i, shape::RAW_BUFFER, true, 0, true);
    let at = cx.i32(dynamic::report(cx.tag).into());
    let (one, undef) = (cx.i32(1), cx.b.module.undef(cx.t.i32));
    let mask = cx.b.module.i8(0x1);
    let params = [&[cx.t.handle][..], &[cx.t.i32; 6], &[cx.t.i8]].concat();
    cx.op_call("dx.op.bufferStore.i32", 69, cx.t.void, &params, NU, &[view, at, undef, one, undef, undef, undef, mask]);
}

/// [`dynamic::hash`] of `words`.
fn hash(cx: &mut Ctx<'_, '_>, words: &[Value]) -> Value {
    let prime = cx.i32(0x0100_0193);
    let mut h = cx.i32(0x811C_9DC5);
    for &w in words {
        h = cx.b.bin(BinOp::Xor, h, w);
        h = cx.b.bin(BinOp::Mul, h, prime);
    }
    let k = cx.i32(15);
    let high = cx.b.bin(BinOp::LShr, h, k);
    cx.b.bin(BinOp::Xor, h, high)
}

/// Writes a request for `words` (bank `kind`) where `missed` and the lane is its wave's first and its hash's bit isn't
/// set yet, in the ring record its count names: the rest first, then a fence over device memory, then dword 0, so the
/// host never sees dword 0 before the words. Every other lane's atomics and stores go through the null write view.
fn request(cx: &mut Ctx<'_, '_>, index: Value, hash: Value, missed: Value, kind: u32, words: &[Value]) {
    let null = cx.null_write_index();
    let first = cx.op_call("dx.op.waveIsFirstLane", 110, cx.t.i1, &[], NU, &[]);
    let asks = cx.b.bin(BinOp::And, missed, first);
    let through = |cx: &mut Ctx<'_, '_>, on: Value| {
        let i = cx.b.select(on, index, null);
        cx.heap_view(i, shape::RAW_BUFFER, true, 0, true)
    };
    let undef = cx.b.module.undef(cx.t.i32);
    let params = [&[cx.t.handle][..], &[cx.t.i32; 5]].concat();
    let k = cx.i32(5);
    let word = cx.b.bin(BinOp::LShr, hash, k);
    let mask = cx.i32((dynamic::REQUESTED_BITS / 32 - 1).into());
    let word = cx.b.bin(BinOp::And, word, mask);
    let four = cx.i32(4);
    let word = cx.b.bin(BinOp::Mul, word, four);
    let base = cx.i32(dynamic::REQUESTED.into());
    let word = cx.b.bin(BinOp::Add, word, base);
    let k = cx.i32(31);
    let shift = cx.b.bin(BinOp::And, hash, k);
    let one = cx.i32(1);
    let bit = cx.b.bin(BinOp::Shl, one, shift);
    let view = through(cx, asks);
    let or = cx.i32(2);
    let before = cx.op_call("dx.op.atomicBinOp.i32", 78, cx.t.i32, &params, NU, &[view, or, word, undef, undef, bit]);
    let set = cx.b.bin(BinOp::And, before, bit);
    let zero = cx.i32(0);
    let unset = cx.b.cmp(Pred::IEq, set, zero);
    let fresh = cx.b.bin(BinOp::And, asks, unset);
    let view = through(cx, fresh);
    let (add, count) = (cx.i32(0), cx.i32(dynamic::HEADER.into()));
    let n = cx.op_call("dx.op.atomicBinOp.i32", 78, cx.t.i32, &params, NU, &[view, add, count, undef, undef, one]);
    let ring = cx.i32((dynamic::MAX_REQUESTS - 1).into());
    let slot = cx.b.bin(BinOp::And, n, ring);
    let size = cx.i32(dynamic::RECORD.into());
    let at = cx.b.bin(BinOp::Mul, slot, size);
    let base = cx.i32(dynamic::REQUESTS.into());
    let at = cx.b.bin(BinOp::Add, at, base);
    let shape = cx.i32((kind | (words.len() as u32) << 8).into());
    let record: Vec<Value> = std::iter::once(shape).chain(words.iter().copied()).collect();
    let params = [&[cx.t.handle][..], &[cx.t.i32; 6], &[cx.t.i8]].concat();
    let store = |cx: &mut Ctx<'_, '_>, byte: usize, v: &[Value]| {
        let offset = cx.i32(byte as i64);
        let byte_at = cx.b.bin(BinOp::Add, at, offset);
        let m = cx.b.module.i8((1i64 << v.len()) - 1);
        let v: Vec<Value> = (0..4).map(|c| v.get(c).copied().unwrap_or(undef)).collect();
        cx.op_call("dx.op.bufferStore.i32", 69, cx.t.void, &params, NU, &[view, byte_at, undef, v[0], v[1], v[2], v[3], m]);
    };
    for (row, chunk) in record.chunks(4).enumerate() {
        store(cx, 4 + 16 * row, chunk);
    }
    let fence = cx.i32(2);
    cx.op_call("dx.op.barrier", 80, cx.t.void, &[cx.t.i32], &[Attr::NoDuplicate, Attr::NoUnwind], &[fence]);
    let tag = cx.b.bin(BinOp::Add, n, one);
    store(cx, 0, &[tag]);
}
