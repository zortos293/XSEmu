//! Ray tracing: `image_bvh_intersect_ray` and `image_bvh64_intersect_ray`, the console's one ray instruction, which
//! tests a ray against one node of a bounding volume hierarchy and leaves the traversal to the program's own loop.
//! The Core builds no acceleration structures yet, so a ray misses every node ([`intersect`]); a real BVH path,
//! taken with `gpu.raytracing` on, replaces it here.

use super::{Ctx, Result};
use crate::dxil::{BinOp, Pred};
use crate::isa::Mimg;

/// What a node the ray misses gives, by its type (the low 3 bits of its node pointer): a box node (4 and 5, and the
/// types the instruction doesn't test) its four children's pointers left invalid, all ones; a triangle node (0 to 3)
/// a hit distance of +inf, as its numerator +inf over a denominator of 1.0, then 0s, as RADV's software path gives it.
/// A NaN distance (all ones read as floats) would pass a range test written as a rejection, such as
/// `!(t < 0 || t >= t_max)`, and count every triangle as hit; +inf fails every range a ray can have.
const MISS: [[u32; 4]; 2] = [[0x7F80_0000, 0x3F80_0000, 0, 0], [u32::MAX; 4]];

/// A ray that misses the node: each lane EXEC enables gets [`MISS`] by the type of its node pointer (the first address
/// VGPR, the pointer's low dword for the 64-bit form). A box node's misses push nothing, so the traversal's loop ends;
/// a triangle's is a hit no range takes. The program runs on with no hit and keeps every other effect, its stores
/// and atomics included.
pub(super) fn intersect(cx: &mut Ctx<'_, '_>, m: &Mimg) -> Result<()> {
    let node = cx.get(cx.vgpr(m.vaddr[0]));
    let seven = cx.i32(7);
    let kind = cx.b.bin(BinOp::And, node, seven);
    let four = cx.i32(4);
    let tri = cx.b.cmp(Pred::IUlt, kind, four);
    for k in 0..4 {
        let [hit, other] = MISS.map(|miss| cx.i32(i64::from(miss[usize::from(k)] as i32)));
        let miss = if hit == other { hit } else { cx.b.select(tri, hit, other) };
        cx.vdst(m.vdata + k, miss);
    }
    Ok(())
}
