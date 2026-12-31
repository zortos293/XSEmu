//! The indirect guard: before each indirect dispatch, a compute pass of the Core's own checks every record the host
//! will read, in a copy of the title's arguments, and charges it against a budget of threads the title list may run
//! through indirect dispatches. A record of all ones, or of more groups than [`GROUPS`], runs empty; a dimension past the
//! host's [`DIMENSION`] is cut to it; a record past what is left of the list's budget runs empty. A work queue whose
//! drain or reset the Core dropped or ran wrongly then turns into empty records rather than a GPU that works for
//! seconds a frame, and every record it changed is logged with the program, the record and its group counts
//! ([`seen`]). Indirect draws are checked by the same pass: a record whose vertex (or index) count or instance count is
//! all ones, or that makes more than [`VERTICES`] vertices, runs empty (its count and instance count both become 0: a
//! host may still walk every instance of a draw of no vertices, so an empty record gets no instances either), and draws charge nothing to the budget. An
//! indirect mesh dispatch's records are capped by the pass that flattens them (one row of at most 65535 groups). It hides nothing: the line names what the title asked for. `gpu.indirect_budget` is the budget, 0 off.
//! The pass is recorded only for a dispatch that issues, so a dispatch the Core drops charges nothing. Plain Rust but
//! for the host's pass ([`Clamps`]).

use std::collections::BTreeMap;
use std::sync::Mutex;
use std::sync::atomic::{AtomicU64, Ordering};

use xsemu_telemetry::Owner;
use xsemu_telemetry::alloc::owner_scope;

use super::call_times::Call;

/// The most groups the host takes in one dimension of a dispatch.
pub const DIMENSION: u32 = 65535;
/// The most groups one record may run.
pub const GROUPS: u32 = 1 << 20;
/// `gpu.indirect_budget`'s default: the threads one title list may run through indirect dispatches.
pub const BUDGET: u64 = 1 << 27;
/// The most vertices (count times instances) one indirect draw record may make.
pub const VERTICES: u32 = 1 << 26;

/// What the records a pass checks hold: a dispatch's group counts, or a draw's (or indexed draw's) vertex or index
/// count and instance count, its first two dwords.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Shape {
    Dispatch = 0,
    Draw = 1,
}

static SETTING: AtomicU64 = AtomicU64::new(BUDGET);

/// Takes `gpu.indirect_budget`: threads a list, 0 off.
pub fn set(threads: u64) {
    SETTING.store(threads, Ordering::Relaxed);
}

/// The budget of threads a list, or `None` with the guard off.
pub fn budget() -> Option<u32> {
    budget_of(SETTING.load(Ordering::Relaxed))
}

fn budget_of(setting: u64) -> Option<u32> {
    (setting != 0).then(|| u32::try_from(setting).unwrap_or(u32::MAX))
}

/// Why the guard changed a record.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Reason {
    AllOnes = 1,
    Dimension = 2,
    Groups = 3,
    Budget = 4,
    Vertices = 5,
}

impl Reason {
    fn text(self) -> String {
        match self {
            Reason::AllOnes => "are all ones, so it ran empty".into(),
            Reason::Dimension => format!("pass the host's {DIMENSION} a dimension, so it ran cut to that"),
            Reason::Groups => format!("are more than {GROUPS} groups, so it ran empty"),
            Reason::Budget => "pass what was left of the list's budget, so it ran empty".into(),
            Reason::Vertices => format!("make more than {VERTICES} vertices, so it ran empty"),
        }
    }
}

/// What the pass does with one record of group counts `g` of a program of `threads` threads a group, with
/// `remaining` threads left of the list's budget: the counts the host runs and why they changed, if they did. Empty
/// records pass as they are and charge nothing. The pass's program (`PASS`) does the same on the GPU.
pub fn clamp(g: [u32; 3], threads: u32, remaining: &mut u32) -> ([u32; 3], Option<Reason>) {
    if g.contains(&0) {
        return (g, None);
    }
    if g == [u32::MAX; 3] {
        return ([0; 3], Some(Reason::AllOnes));
    }
    let mut reason = None;
    let mut o = g;
    if o.iter().any(|&n| n > DIMENSION) {
        reason = Some(Reason::Dimension);
        o = o.map(|n| n.min(DIMENSION));
    }
    let xy = o[0] * o[1];
    if xy > GROUPS || o[2] > GROUPS / xy {
        return ([0; 3], Some(Reason::Groups));
    }
    let t = xy * o[2] * threads.max(1);
    if t > *remaining {
        return ([0; 3], Some(Reason::Budget));
    }
    *remaining -= t;
    (o, reason)
}

/// What the pass does with one draw record of `count` vertices (or indices) and `instances` instances: the count the
/// host runs and why it changed, if it did. Empty records pass as they are. The pass's program does the same.
pub fn clamp_draw(count: u32, instances: u32) -> (u32, Option<Reason>) {
    if count == u32::MAX || instances == u32::MAX {
        return (0, Some(Reason::AllOnes));
    }
    if count == 0 || instances == 0 {
        return (0, None);
    }
    if count > VERTICES / instances {
        return (0, Some(Reason::Vertices));
    }
    (count, None)
}

/// One record the pass changed, as its log entry holds it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Clamped {
    pub record: u32,
    pub groups: [u32; 3],
    pub reason: Reason,
    pub remaining: u32,
}

/// The dispatch a pass checked: its call, the title GPU address of its arguments and its group's threads.
#[derive(Clone, Copy, Debug)]
pub struct Checked {
    pub call: Call,
    pub args: u64,
    pub threads: u32,
    pub shape: Shape,
}

/// How many records of each call and reason were changed in the run.
static SEEN: Mutex<Option<BTreeMap<(Call, Reason), u64>>> = Mutex::new(None);

/// Logs a record the guard changed in dispatch `c`: each call and reason's first, and then each time their count
/// doubles, with the count so far; the rest are counted.
pub fn seen(c: &Checked, k: &Clamped) {
    let _scope = owner_scope(Owner::GpuObjects);
    let n = {
        let mut s = SEEN.lock().unwrap_or_else(|e| e.into_inner());
        let n = s.get_or_insert_with(BTreeMap::new).entry((c.call, k.reason)).or_insert(0);
        *n += 1;
        *n
    };
    if n.is_power_of_two() {
        eprintln!("xsemu-core: gpu: indirect guard: {}", line(c, k, n));
    }
}

fn line(c: &Checked, k: &Clamped, n: u64) -> String {
    let [x, y, z] = k.groups;
    if c.shape == Shape::Draw {
        return format!(
            "{} with arguments at {:#x}, record {}: its {x} vertices (or indices) of {y} instances {} ({n} such records so far)",
            super::call_times::call_text(&c.call),
            c.args,
            k.record,
            k.reason.text(),
        );
    }
    format!(
        "{} with arguments at {:#x}, record {}: its groups ({x}, {y}, {z}) of {} threads {}; {} threads of the list's budget left ({n} such records so far)",
        super::call_times::call_text(&c.call),
        c.args,
        k.record,
        c.threads,
        k.reason.text(),
        k.remaining,
    )
}

/// How many records of each reason the guard changed in the run.
#[cfg(test)]
pub fn counts() -> [u64; 5] {
    let s = SEEN.lock().unwrap_or_else(|e| e.into_inner());
    let mut out = [0; 5];
    for ((_, r), n) in s.iter().flatten() {
        out[*r as usize - 1] += n;
    }
    out
}

#[cfg(windows)]
pub use host::{Clamps, Pass, Records};

#[cfg(windows)]
mod host {
    use windows::Win32::Graphics::Direct3D12::*;
    use xsemu_telemetry::alloc::owner_scope;
    use xsemu_telemetry::{Charge, Domain, Owner, charge};

    use super::{Checked, Clamped, GROUPS, Reason, VERTICES};
    use crate::d3d;

    /// The reason the pass logged as `code`.
    fn reason(code: u32) -> Option<Reason> {
        [Reason::AllOnes, Reason::Dimension, Reason::Groups, Reason::Budget, Reason::Vertices].into_iter().find(|r| *r as u32 == code)
    }

    /// The records one list's log holds; past them only the count goes on.
    const LOGGED: u32 = 120;
    /// A list's bytes: the remaining budget, the records logged and checked, a spare dword, then 8 dwords a record.
    const REGION: u64 = 4096;
    const REGIONS: u64 = 16;

    /// The pass: one thread walking the records in order, the arguments at `u0`, the list's budget and log at `u1`, the
    /// count at `u2`, the rest in `b0`.
    const PASS: &str = r"
RWByteAddressBuffer args : register(u0);
RWByteAddressBuffer state : register(u1);
RWByteAddressBuffer count : register(u2);
cbuffer Guard : register(b0) { uint commands; uint stride; uint threads; uint budget; uint fresh; uint call; uint counted; uint logged_max; uint shape; };
[numthreads(1, 1, 1)]
void main() {
    uint remaining = fresh != 0 ? budget : state.Load(0);
    uint logged = fresh != 0 ? 0 : state.Load(4);
    uint checked = fresh != 0 ? 0 : state.Load(8);
    uint n = counted != 0 ? min(commands, count.Load(0)) : commands;
    for (uint i = 0; i < n; i++) {
        uint at = i * stride;
        checked++;
        if (shape == 1) {
            uint2 d = args.Load2(at);
            uint why = 0;
            if (d.x == 0xffffffff || d.y == 0xffffffff) why = 1;
            else if (d.x == 0 || d.y == 0) {
                if ((d.x | d.y) != 0) args.Store2(at, uint2(0, 0));
                continue;
            }
            else if (d.x > VERTICES / d.y) why = 5;
            if (why != 0) {
                args.Store2(at, uint2(0, 0));
                if (logged < logged_max) {
                    uint e = 16 + logged * 32;
                    state.Store4(e, uint4(call, i, why, remaining));
                    state.Store3(e + 16, uint3(d, 0));
                }
                logged++;
            }
            continue;
        }
        uint3 g = args.Load3(at);
        if (g.x == 0 || g.y == 0 || g.z == 0) continue;
        uint reason = 0;
        uint3 o = g;
        if (g.x == 0xffffffff && g.y == 0xffffffff && g.z == 0xffffffff) {
            reason = 1;
            o = uint3(0, 0, 0);
        } else {
            if (o.x > 65535 || o.y > 65535 || o.z > 65535) {
                reason = 2;
                o = min(o, uint3(65535, 65535, 65535));
            }
            uint xy = o.x * o.y;
            if (xy > GROUPS || o.z > GROUPS / xy) {
                reason = 3;
                o = uint3(0, 0, 0);
            } else {
                uint t = xy * o.z * max(threads, 1);
                if (t > remaining) {
                    reason = 4;
                    o = uint3(0, 0, 0);
                } else {
                    remaining -= t;
                }
            }
        }
        if (reason != 0) {
            args.Store3(at, o);
            if (logged < logged_max) {
                uint e = 16 + logged * 32;
                state.Store4(e, uint4(call, i, reason, remaining));
                state.Store3(e + 16, g);
            }
            logged++;
        }
    }
    state.Store3(0, uint3(remaining, logged, checked));
}
";

    /// The pass's root signature and pipeline, made once a device.
    pub struct Pass {
        root: ID3D12RootSignature,
        pipeline: ID3D12PipelineState,
    }

    impl Pass {
        pub fn new(device: &ID3D12Device) -> Result<Pass, String> {
            let _scope = owner_scope(Owner::GpuObjects);
            let source = PASS.replace("GROUPS", &GROUPS.to_string()).replace("VERTICES", &VERTICES.to_string());
            let cs = crate::shader::compile(&source, "main", "cs_5_1").map_err(|e| format!("the indirect guard's program: {e}"))?;
            let uav = |register| D3D12_ROOT_PARAMETER {
                ParameterType: D3D12_ROOT_PARAMETER_TYPE_UAV,
                Anonymous: D3D12_ROOT_PARAMETER_0 { Descriptor: D3D12_ROOT_DESCRIPTOR { ShaderRegister: register, RegisterSpace: 0 } },
                ShaderVisibility: D3D12_SHADER_VISIBILITY_ALL,
            };
            let params = [
                uav(0),
                uav(1),
                uav(2),
                D3D12_ROOT_PARAMETER {
                    ParameterType: D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
                    Anonymous: D3D12_ROOT_PARAMETER_0 {
                        Constants: D3D12_ROOT_CONSTANTS { ShaderRegister: 0, RegisterSpace: 0, Num32BitValues: 9 },
                    },
                    ShaderVisibility: D3D12_SHADER_VISIBILITY_ALL,
                },
            ];
            let desc = D3D12_ROOT_SIGNATURE_DESC { NumParameters: params.len() as u32, pParameters: params.as_ptr(), ..Default::default() };
            let root = d3d::root_signature(device, &desc).map_err(|e| format!("the indirect guard's root signature: {e}"))?;
            let desc = D3D12_COMPUTE_PIPELINE_STATE_DESC {
                // SAFETY: a bitwise copy of the root signature without AddRef, alive for this call.
                pRootSignature: unsafe { std::mem::transmute_copy(&root) },
                CS: D3D12_SHADER_BYTECODE { pShaderBytecode: cs.as_ptr().cast(), BytecodeLength: cs.len() },
                ..Default::default()
            };
            // SAFETY: every pointer in the description is alive for the call.
            let pipeline =
                unsafe { device.CreateComputePipelineState(&desc) }.map_err(|e| format!("the indirect guard's pipeline: {e}"))?;
            Ok(Pass { root, pipeline })
        }
    }

    /// CPU-visible memory a shader can write, holding [`REGIONS`] lists' budgets and logs.
    struct Buffer {
        resource: ID3D12Resource,
        mapped: *mut u32,
        _charge: Charge,
    }

    /// An allocator's guarded lists since its last reset: each one's budget and log, and the dispatches its passes
    /// checked, read when the title resets the allocator (when its fence says the GPU is done).
    #[derive(Default)]
    pub struct Clamps {
        buffers: Vec<Buffer>,
        /// The dispatches each list's passes checked, in record order, by the list's region.
        regions: Vec<Vec<Checked>>,
        /// The region of the list recording now, from its first guarded dispatch.
        open: Option<usize>,
        refused: bool,
    }

    // SAFETY: the mapped pointers are only used under the allocator's lock: written before a list's first pass is
    // recorded, read after the GPU is done.
    unsafe impl Send for Clamps {}

    /// One guarded `ExecuteIndirect` of dispatches: its records' copy in a gather buffer, in `INDIRECT_ARGUMENT`,
    /// and the count's, if it has one; the list's budget of threads; and the title's predicate, if one is set.
    pub struct Records<'a> {
        pub args: (&'a ID3D12Resource, u64),
        pub count: Option<(&'a ID3D12Resource, u64)>,
        pub commands: u32,
        pub stride: u32,
        pub budget: u32,
        pub predicate: Option<&'a crate::xs::list::Predicate>,
    }

    impl Clamps {
        /// A list starts recording on the allocator.
        pub fn begin(&mut self) {
            self.open = None;
        }

        /// Records `pass` over `records` of dispatch `checked` on `list`, before the dispatch's own pipeline is set;
        /// `false` when there's no memory for the log, and the dispatch then runs as the title asked. The pass runs
        /// with the title's predicate lifted, as the copies of the records into their room do
        /// ([`crate::xs::list::Recorder::record_lifted_as`]), so a list's first pass always opens its budget and every
        /// pass reads the dispatch's own records; a dispatch the predicate then skips is charged all the same.
        pub fn record(
            &mut self,
            device: &ID3D12Device,
            pass: &Pass,
            list: &ID3D12GraphicsCommandList,
            checked: Checked,
            records: &Records<'_>,
        ) -> bool {
            if self.refused {
                return false;
            }
            let _scope = owner_scope(Owner::GpuObjects);
            let region = match self.open {
                Some(r) => r,
                None => {
                    let r = self.regions.len();
                    if r as u64 / REGIONS == self.buffers.len() as u64 {
                        match Self::buffer(device) {
                            Ok(b) => self.buffers.push(b),
                            Err(e) => {
                                eprintln!("xsemu-core: gpu: indirect guard: no memory for an allocator's budgets: {e}; off for it");
                                self.refused = true;
                                return false;
                            }
                        }
                    }
                    let b = &self.buffers[(r as u64 / REGIONS) as usize];
                    // SAFETY: the region's header in the mapped buffer, which no recorded command reaches yet.
                    unsafe { std::ptr::write_bytes(b.mapped.add((r as u64 % REGIONS * REGION / 4) as usize), 0, 4) };
                    self.regions.push(Vec::new());
                    self.open = Some(r);
                    r
                }
            };
            let serial = self.regions[region].len() as u32;
            self.regions[region].push(checked);
            let b = &self.buffers[(region as u64 / REGIONS) as usize];
            // SAFETY: a live buffer.
            let state = unsafe { b.resource.GetGPUVirtualAddress() } + region as u64 % REGIONS * REGION;
            let mut rooms: Vec<&ID3D12Resource> = vec![records.args.0];
            if let Some((c, _)) = records.count
                && !rooms.contains(&c)
            {
                rooms.push(c);
            }
            let barrier = d3d::transition;
            let (ia, uav, common) =
                (D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            let mut before: Vec<_> = rooms.iter().map(|r| barrier(r, ia, uav)).collect();
            before.push(barrier(&b.resource, common, uav));
            let mut after: Vec<_> = rooms.iter().map(|r| barrier(r, uav, ia)).collect();
            after.push(barrier(&b.resource, uav, common));
            let address = |(r, at): (&ID3D12Resource, u64)| {
                // SAFETY: a live buffer.
                (unsafe { r.GetGPUVirtualAddress() }) + at
            };
            let args = address(records.args);
            let count = records.count.map_or(args, address);
            let constants = [
                records.commands,
                records.stride,
                checked.threads,
                records.budget,
                u32::from(serial == 0),
                serial,
                u32::from(records.count.is_some()),
                LOGGED,
                checked.shape as u32,
            ];
            // SAFETY: a recording host list; the rooms live until the allocator's reset, the buffer and the pass with
            // the allocator and the device. The dispatch's own pipeline and root signature are set after this.
            crate::xs::list::lifted(list, records.predicate, || unsafe {
                list.ResourceBarrier(&before);
                list.SetComputeRootSignature(&pass.root);
                list.SetPipelineState(&pass.pipeline);
                list.SetComputeRootUnorderedAccessView(0, args);
                list.SetComputeRootUnorderedAccessView(1, state);
                list.SetComputeRootUnorderedAccessView(2, count);
                list.SetComputeRoot32BitConstants(3, constants.len() as u32, constants.as_ptr().cast(), 0);
                list.Dispatch(1, 1, 1);
                list.ResourceBarrier(&after);
            });
            true
        }

        fn buffer(device: &ID3D12Device) -> windows::core::Result<Buffer> {
            let heap = D3D12_HEAP_PROPERTIES {
                Type: D3D12_HEAP_TYPE_CUSTOM,
                CPUPageProperty: D3D12_CPU_PAGE_PROPERTY_WRITE_BACK,
                MemoryPoolPreference: D3D12_MEMORY_POOL_L0,
                ..Default::default()
            };
            let bytes = REGION * REGIONS;
            let desc = D3D12_RESOURCE_DESC { Flags: D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, ..d3d::buffer_desc(bytes) };
            let mut r: Option<ID3D12Resource> = None;
            // SAFETY: valid descriptions and out pointer.
            unsafe { device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, None, &mut r)? };
            let resource = r.ok_or_else(|| windows::core::Error::from(windows::Win32::Foundation::E_OUTOFMEMORY))?;
            let mut mapped = std::ptr::null_mut();
            // SAFETY: a CPU-visible buffer, mapped whole for its life.
            unsafe { resource.Map(0, None, Some(&mut mapped))? };
            Ok(Buffer { resource, mapped: mapped.cast(), _charge: charge(Owner::GpuObjects, Domain::Ram, bytes) })
        }

        /// Gives each record the lists since the last reset changed to the log (a list never run logged none).
        pub fn harvest(&mut self) {
            self.open = None;
            let regions = std::mem::take(&mut self.regions);
            for (r, checked) in regions.iter().enumerate() {
                let b = &self.buffers[r / REGIONS as usize];
                // SAFETY: the region in the mapped buffer, which the GPU is done writing.
                let at = unsafe { b.mapped.add(r % REGIONS as usize * (REGION / 4) as usize) };
                // SAFETY: as above.
                let logged = unsafe { at.add(1).read_volatile() };
                for e in 0..logged.min(LOGGED) as usize {
                    // SAFETY: as above; the log entry lies inside the region.
                    let w: [u32; 8] = std::array::from_fn(|k| unsafe { at.add(4 + e * 8 + k).read_volatile() });
                    let (Some(c), Some(reason)) = (checked.get(w[0] as usize), reason(w[2])) else { continue };
                    super::seen(c, &Clamped { record: w[1], groups: [w[4], w[5], w[6]], reason, remaining: w[3] });
                }
                if logged > LOGGED {
                    eprintln!("xsemu-core: gpu: indirect guard: a list changed {logged} records; the first {LOGGED} are logged");
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn records_run_as_asked_until_the_budget_runs_out() {
        let mut left = 1000;
        assert_eq!(clamp([2, 3, 1], 64, &mut left), ([2, 3, 1], None));
        assert_eq!(left, 1000 - 384);
        assert_eq!(clamp([0, 9, 9], 64, &mut left), ([0, 9, 9], None));
        assert_eq!(clamp([10, 1, 1], 64, &mut left), ([0; 3], Some(Reason::Budget)));
        assert_eq!(left, 616);
        assert_eq!(clamp([9, 1, 1], 64, &mut left), ([9, 1, 1], None));
        assert_eq!(left, 40);
    }

    #[test]
    fn all_ones_too_many_groups_and_wide_dimensions_are_caught() {
        let mut left = u32::MAX;
        assert_eq!(clamp([u32::MAX; 3], 1, &mut left), ([0; 3], Some(Reason::AllOnes)));
        assert_eq!(clamp([65535, 65535, 1], 1, &mut left), ([0; 3], Some(Reason::Groups)));
        assert_eq!(clamp([1024, 1024, 2], 1, &mut left), ([0; 3], Some(Reason::Groups)));
        assert_eq!(clamp([1024, 1024, 1], 1, &mut left), ([1024, 1024, 1], None));
        assert_eq!(clamp([70000, 1, 1], 1, &mut left), ([65535, 1, 1], Some(Reason::Dimension)));
        assert_eq!(clamp([u32::MAX, u32::MAX, 1], 1, &mut left), ([0; 3], Some(Reason::Groups)));
        assert_eq!(left, u32::MAX - (1 << 20) - 65535);
    }

    #[test]
    fn draw_records_of_all_ones_or_past_the_most_vertices_run_empty() {
        assert_eq!(clamp_draw(36, 1000), (36, None));
        assert_eq!(clamp_draw(0, 1 << 30), (0, None), "an empty record passes, with no instances");
        assert_eq!(clamp_draw(0, u32::MAX), (0, Some(Reason::AllOnes)));
        assert_eq!(clamp_draw(u32::MAX, 1), (0, Some(Reason::AllOnes)));
        assert_eq!(clamp_draw(3, u32::MAX), (0, Some(Reason::AllOnes)));
        assert_eq!(clamp_draw(VERTICES, 1), (VERTICES, None));
        assert_eq!(clamp_draw(VERTICES / 2 + 1, 2), (0, Some(Reason::Vertices)));
        assert_eq!(clamp_draw(1 << 20, 1 << 10), (0, Some(Reason::Vertices)));
    }

    #[test]
    fn the_setting_is_threads_a_list_and_0_is_off() {
        assert_eq!(budget_of(0), None);
        assert_eq!(budget_of(1 << 40), Some(u32::MAX));
        assert_eq!(budget_of(BUDGET), Some(1 << 27));
    }
}
