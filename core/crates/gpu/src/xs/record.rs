//! The pipeline record (L3, docs/core/ARCHITECTURE.md section 7): per title, each pipeline a run built, in the order its
//! first draw or dispatch bound it, with everything its build translated (each program as its pipeline took it, the
//! graphics state, the shape the bind gave each program and what it read to give it), and each static sampler where the
//! run placed it, and what a run's binds said of each pipeline: that one came before the title's first present, and how
//! near the present the nearest bound draw or dispatch writing what feeds it was (`super::feeds`). `xsemu-core
//! warm-up` builds from it outside the game, what feeds the present first ([`Record::warm_order`]), each shape derived again from what was read so a
//! change in how the Core derives shapes leaves the record good, and the next run places the samplers where the record says before the
//! title makes any, so a program translates to the same DXIL in both and every cache keyed on that DXIL hits.
//!
//! One file per title in the run's sandbox, only ever appended to: a frame per program, pipeline and sampler, each
//! written once a file and checked by a digest of its bytes. A run that is killed part way leaves at most one torn
//! frame at the end, which the next open cuts off. On Windows one run writes it at a time: another run of the title
//! places the samplers it holds and records nothing. Nothing leaves the PC. Plain Rust.
//!
//! ```text
//! file   "XPR4", then frames
//! frame  u8 kind, u32 payload length, payload, the first 8 bytes of the MD5 of kind, length and payload
//!        1 program:  the program as `codec.rs` writes it, its parameter links (u8 some, pairs), its attributes, its name,
//!                    u8 whether it traces rays
//!        2 pipeline: u64 its place in bind order (taken when the bind asks for its build, after every place the
//!                    record held when the run opened it), u8 0 compute (program digest, threads) or 1 graphics (state, u8 serialized, stages and their
//!                    program digests), then the shape: each program's known words, then (from runs that keep it) for
//!                    each program whether its build was for none and what its bind read (`binder::Facts`)
//!        3 sampler:  the S#'s 4 words and its sampler heap index
//!        4 warmed:   a pipeline's digest (its frame's payload past its place) and the digest of the Core build, ray settings,
//!                    adapter and driver a warm-up tried it for (built, kept or refused alike)
//!        5 role:     the digest of what a pipeline runs ([`of_digest`]: its frame's payload past its place, up to its
//!                    shape), u8 how many passes back from the present the bound call writing what feeds it was (255
//!                    none), u8 whether one bound it before the first present
//! ```

use std::collections::{HashMap, HashSet};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc::Sender;
use std::time::{Duration, Instant};

use xsemu_shader::container::NativeProgram;
use xsemu_shader::container::native::RootParam;
use xsemu_shader::dxil::md5::md5;
use xsemu_shader::translate::{Attribute, Known};
use xsemu_telemetry::Owner;
use xsemu_telemetry::alloc::owner_scope;

use codec::{Reader, Writer};

use super::binder::{Facts, Sought};
use super::graphics::{Blend, Bytecode, DepthStencil, Face, Graphics, Rasterizer, Stage, TargetBlend};

mod codec;

const MAGIC: &[u8; 4] = b"XPR4";
const PROGRAM: u8 = 1;
const PIPELINE: u8 = 2;
const SAMPLER: u8 = 3;
const WARMED: u8 = 4;
const ROLE: u8 = 5;
const CHECK: usize = 8;
/// Others may read the record while a run writes it, and none may write it.
#[cfg(windows)]
const FILE_SHARE_READ: u32 = 1;
const ERROR_SHARING_VIOLATION: i32 = 32;
/// The longest frame read back: no program comes near it.
const MAX_FRAME: usize = 64 << 20;

/// A program's name in the record: the MD5 of its frame's payload.
pub type Digest = [u8; 16];

/// One program as a pipeline's build translates it.
#[derive(Clone, Debug, PartialEq)]
pub struct Program {
    pub native: NativeProgram,
    pub params: Option<Vec<(u8, u8)>>,
    pub attributes: Vec<Attribute>,
    pub named: String,
    /// Whether it traces rays, by its code or by where the title made it.
    pub rays: bool,
}

/// What a recorded pipeline runs.
#[derive(Clone, Debug, PartialEq)]
#[allow(clippy::large_enum_variant)]
pub enum Of {
    Compute {
        program: Digest,
        threads: [u32; 3],
    },
    /// `g` as the pipeline keeps it: whether each program is there, no title addresses.
    Graphics {
        g: Graphics,
        serialized: bool,
        stages: Vec<(Stage, Digest)>,
    },
}

/// A pipeline a run built, and the shape it was built for: each program's known words, in its order, and, where the
/// run kept them, what each program's part of it was read from.
#[derive(Clone, Debug, PartialEq)]
pub struct Pipeline {
    pub of: Of,
    pub shape: Vec<Known>,
    /// One for each program, or none.
    pub read: Vec<ReadFrom>,
}

/// What a bind read a program's part of a shape from, and whether the build was for none in its place instead (past
/// the program's own shapes, `pipeline::PROGRAM_SHAPES`).
#[derive(Clone, Debug, PartialEq)]
pub struct ReadFrom {
    pub facts: Facts,
    pub none: bool,
}

impl Pipeline {
    /// The shape a bind would give it now from what the bind that asked for its build read, its `programs`' root
    /// layouts and analyses in order, each known run taking the next of the pipeline's as a bind's do; `None` where the
    /// record kept only the shape.
    pub fn derived<'a>(&self, programs: impl IntoIterator<Item = (&'a [RootParam], Sought<'a>)>) -> Option<Vec<Known>> {
        let mut runs = Vec::new();
        let shape: Vec<Known> = programs
            .into_iter()
            .zip(&self.read)
            .map(|((layout, sought), r)| {
                let known = r.facts.shape(layout, sought, &mut runs);
                if r.none { Known::default() } else { known }
            })
            .collect();
        (!self.read.is_empty() && shape.len() == self.read.len()).then_some(shape)
    }

    /// Its programs' digests, in the order its shape holds them.
    pub fn programs(&self) -> Vec<Digest> {
        match &self.of {
            Of::Compute { program, .. } => vec![*program],
            Of::Graphics { stages, .. } => stages.iter().map(|&(_, d)| d).collect(),
        }
    }
}

/// Where the record of the title whose folders in `sandbox` are named `id` lives (`xsemu_loader::Package::folder_id`).
pub fn path(sandbox: &Path, id: &str) -> PathBuf {
    sandbox.join("xsemu-pipeline-record").join(format!("{id}.xpr"))
}

/// A title's record as a warm-up reads it.
#[derive(Default)]
pub struct Record {
    pub programs: HashMap<Digest, Program>,
    /// In the order their first binds came.
    pub pipelines: Vec<Pipeline>,
    /// Each pipeline's digest, as `pipelines` holds them.
    pub keys: Vec<Digest>,
    /// The pipelines a warm-up built, each by its digest with the digest of the adapter and driver it built them for
    /// ([`host`]).
    pub warmed: HashSet<(Digest, Digest)>,
    /// Each static sampler's S# and where it was placed.
    pub samplers: Vec<([u32; 4], u32)>,
    /// What runs' binds said of what pipelines run, by [`of_digest`], all runs' together.
    pub roles: HashMap<Digest, Role>,
    /// Frames whose bytes read whole but whose contents don't (written by another version of the Core).
    pub unreadable: usize,
}

fn program_payload(native: &NativeProgram, params: Option<&[(u8, u8)]>, attributes: &[Attribute], named: &str, rays: bool) -> Vec<u8> {
    let mut w = Writer::default();
    codec::program(&mut w, native);
    w.bool(params.is_some());
    w.list(params.unwrap_or_default(), |w, &(a, b)| {
        w.u8(a);
        w.u8(b);
    });
    codec::attributes(&mut w, attributes);
    w.bytes(named.as_bytes());
    w.bool(rays);
    w.0
}

fn read_program(b: &[u8]) -> Option<Program> {
    let mut r = Reader::new(b);
    let native = codec::read_program(&mut r)?;
    let some = r.bool()?;
    let params = r.list(2, |r| Some((r.u8()?, r.u8()?)))?;
    let attributes = codec::read_attributes(&mut r)?;
    let named = String::from_utf8(r.bytes()?.to_vec()).ok()?;
    let rays = r.bool()?;
    r.done().then_some(Program { native, params: some.then_some(params), attributes, named, rays })
}

fn bytecode(w: &mut Writer, b: Bytecode) {
    let Bytecode { at, bytes } = b;
    w.u64(at);
    w.u64(bytes);
}

fn read_bytecode(r: &mut Reader<'_>) -> Option<Bytecode> {
    Some(Bytecode { at: r.u64()?, bytes: r.u64()? })
}

fn face(w: &mut Writer, f: &Face) {
    let Face { fail, depth_fail, pass, func, read_mask, write_mask, _pad } = *f;
    [fail, depth_fail, pass, func].into_iter().for_each(|v| w.u32(v));
    w.u8(read_mask);
    w.u8(write_mask);
}

fn read_face(r: &mut Reader<'_>) -> Option<Face> {
    Some(Face {
        fail: r.u32()?,
        depth_fail: r.u32()?,
        pass: r.u32()?,
        func: r.u32()?,
        read_mask: r.u8()?,
        write_mask: r.u8()?,
        _pad: [0; 2],
    })
}

/// Writes `g` but its root signature's address, which is the run's.
fn graphics(w: &mut Writer, g: &Graphics) {
    let Graphics {
        root_signature: _,
        vs,
        ps,
        ds,
        hs,
        gs,
        amplification,
        mesh,
        stream_output_entries,
        blend,
        sample_mask,
        rasterizer,
        depth_stencil,
        input_layout,
        strip_cut,
        topology,
        targets,
        target_formats,
        depth_format,
        samples,
        view_instances,
        flags,
    } = *g;
    [vs, ps, ds, hs, gs, amplification, mesh].into_iter().for_each(|b| bytecode(w, b));
    w.u32(stream_output_entries);
    let Blend { alpha_to_coverage, independent, targets: blends } = blend;
    w.u32(alpha_to_coverage);
    w.u32(independent);
    for t in blends {
        let TargetBlend { enable, logic_enable, src, dst, op, src_alpha, dst_alpha, op_alpha, logic_op, write_mask, _pad } = t;
        [enable, logic_enable, src, dst, op, src_alpha, dst_alpha, op_alpha, logic_op].into_iter().for_each(|v| w.u32(v));
        w.u8(write_mask);
    }
    w.u32(sample_mask);
    let Rasterizer {
        fill,
        cull,
        front_ccw,
        depth_bias,
        depth_bias_clamp,
        slope_scaled_depth_bias,
        depth_clip,
        multisample,
        antialiased_lines,
        forced_sample_count,
        conservative,
    } = rasterizer;
    [fill, cull, front_ccw, depth_bias as u32, depth_bias_clamp.to_bits(), slope_scaled_depth_bias.to_bits()]
        .into_iter()
        .chain([depth_clip, multisample, antialiased_lines, forced_sample_count, conservative])
        .for_each(|v| w.u32(v));
    let DepthStencil { depth_enable, depth_write_mask, depth_func, stencil_enable, front, back, depth_bounds } = depth_stencil;
    [depth_enable, depth_write_mask, depth_func, stencil_enable].into_iter().for_each(|v| w.u32(v));
    face(w, &front);
    face(w, &back);
    w.u32(depth_bounds);
    w.u64(input_layout.0);
    w.u32(input_layout.1);
    [strip_cut, topology, targets].into_iter().chain(target_formats).chain([depth_format]).chain(samples).for_each(|v| w.u32(v));
    w.u32(view_instances);
    w.u32(flags);
}

fn read_graphics(r: &mut Reader<'_>) -> Option<Graphics> {
    let [vs, ps, ds, hs, gs, amplification, mesh] = [(); 7].map(|()| read_bytecode(r));
    let mut g = Graphics {
        root_signature: 0,
        vs: vs?,
        ps: ps?,
        ds: ds?,
        hs: hs?,
        gs: gs?,
        amplification: amplification?,
        mesh: mesh?,
        stream_output_entries: r.u32()?,
        ..Graphics::default()
    };
    g.blend.alpha_to_coverage = r.u32()?;
    g.blend.independent = r.u32()?;
    for t in &mut g.blend.targets {
        let v = [(); 9].map(|()| r.u32());
        let [enable, logic_enable, src, dst, op, src_alpha, dst_alpha, op_alpha, logic_op] = v.map(Option::unwrap_or_default);
        if v.iter().any(Option::is_none) {
            return None;
        }
        *t =
            TargetBlend { enable, logic_enable, src, dst, op, src_alpha, dst_alpha, op_alpha, logic_op, write_mask: r.u8()?, _pad: [0; 3] };
    }
    g.sample_mask = r.u32()?;
    g.rasterizer = Rasterizer {
        fill: r.u32()?,
        cull: r.u32()?,
        front_ccw: r.u32()?,
        depth_bias: r.u32()? as i32,
        depth_bias_clamp: f32::from_bits(r.u32()?),
        slope_scaled_depth_bias: f32::from_bits(r.u32()?),
        depth_clip: r.u32()?,
        multisample: r.u32()?,
        antialiased_lines: r.u32()?,
        forced_sample_count: r.u32()?,
        conservative: r.u32()?,
    };
    g.depth_stencil = DepthStencil {
        depth_enable: r.u32()?,
        depth_write_mask: r.u32()?,
        depth_func: r.u32()?,
        stencil_enable: r.u32()?,
        front: read_face(r)?,
        back: read_face(r)?,
        depth_bounds: r.u32()?,
    };
    g.input_layout = (r.u64()?, r.u32()?);
    g.strip_cut = r.u32()?;
    g.topology = r.u32()?;
    g.targets = r.u32()?;
    for f in &mut g.target_formats {
        *f = r.u32()?;
    }
    g.depth_format = r.u32()?;
    g.samples = [r.u32()?, r.u32()?];
    g.view_instances = r.u32()?;
    g.flags = r.u32()?;
    Some(g)
}

fn stage_tag(s: Stage) -> u8 {
    Stage::ALL.iter().position(|&a| a == s).expect("every stage") as u8
}

/// What a run's binds said of a pipeline.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Role {
    /// How many passes back from the present the nearest bound draw or dispatch writing what feeds the present was.
    pub feeds: Option<u8>,
    /// Whether one bound it before the title's first present.
    pub early: bool,
}

impl Role {
    /// Where a warm-up builds it: what feeds the present, nearest first, then what was bound before the first present,
    /// then the rest.
    pub fn rank(self) -> (u8, u8) {
        match self {
            Role { feeds: Some(depth), .. } => (0, depth),
            Role { early: true, .. } => (1, 0),
            _ => (2, 0),
        }
    }

    /// What a pipeline's record of its binds `noted` (bit 7 an early bind, the rest one more than the nearest depth, 0
    /// for none) becomes once a bind says this, where that's news: an early bind the first time, or a depth nearer
    /// than any before.
    pub fn news(self, noted: u8) -> Option<u8> {
        let nearer = self.feeds.filter(|d| noted & 0x7f == 0 || d + 1 < noted & 0x7f);
        let early = self.early && noted & 0x80 == 0;
        if nearer.is_none() && !early {
            return None;
        }
        let now = noted | u8::from(self.early) << 7;
        Some(nearer.map_or(now, |d| now & 0x80 | (d + 1)))
    }

    fn with(self, other: Role) -> Role {
        let feeds = match (self.feeds, other.feeds) {
            (Some(a), Some(b)) => Some(a.min(b)),
            (a, b) => a.or(b),
        };
        Role { feeds, early: self.early || other.early }
    }
}

fn of_bytes(w: &mut Writer, of: &Of) {
    match of {
        Of::Compute { program, threads } => {
            w.u8(0);
            w.0.extend_from_slice(program);
            threads.iter().for_each(|&t| w.u32(t));
        }
        Of::Graphics { g, serialized, stages } => {
            w.u8(1);
            graphics(w, g);
            w.bool(*serialized);
            w.list(stages, |w, (s, d)| {
                w.u8(stage_tag(*s));
                w.0.extend_from_slice(d);
            });
        }
    }
}

/// The digest of what a pipeline runs, its shape left out, as role frames name it.
pub fn of_digest(of: &Of) -> Digest {
    let mut w = Writer::default();
    of_bytes(&mut w, of);
    md5(&w.0)
}

fn role_payload(of: &Of, role: Role) -> Vec<u8> {
    let mut b = of_digest(of).to_vec();
    b.push(role.feeds.unwrap_or(u8::MAX));
    b.push(u8::from(role.early));
    b
}

fn read_role(b: &[u8]) -> Option<(Digest, Role)> {
    let (digest, rest) = b.split_first_chunk::<16>()?;
    let &[feeds, early] = rest else { return None };
    Some((*digest, Role { feeds: (feeds != u8::MAX).then_some(feeds), early: early != 0 }))
}

fn pipeline_payload(order: u64, p: &Pipeline) -> Vec<u8> {
    let mut w = Writer::default();
    w.0.extend_from_slice(&order.to_le_bytes());
    of_bytes(&mut w, &p.of);
    w.list(&p.shape, codec::known);
    if !p.read.is_empty() {
        w.list(&p.read, |w, r| {
            w.bool(r.none);
            codec::facts(w, &r.facts);
        });
    }
    w.0
}

fn digest_of(r: &mut Reader<'_>) -> Option<Digest> {
    r.take(16)?.try_into().ok()
}

fn read_pipeline(b: &[u8]) -> Option<Pipeline> {
    let mut r = Reader::new(b);
    let of = match r.u8()? {
        0 => Of::Compute { program: digest_of(&mut r)?, threads: [r.u32()?, r.u32()?, r.u32()?] },
        1 => {
            let g = read_graphics(&mut r)?;
            let serialized = r.bool()?;
            let stages = r.list(17, |r| Some((*Stage::ALL.get(usize::from(r.u8()?))?, digest_of(r)?)))?;
            Of::Graphics { g, serialized, stages }
        }
        _ => return None,
    };
    let shape = r.list(9, codec::read_known)?;
    let read = if r.done() { Vec::new() } else { r.list(26, |r| Some(ReadFrom { none: r.bool()?, facts: codec::read_facts(r)? }))? };
    (r.done() && (read.is_empty() || read.len() == shape.len())).then_some(Pipeline { of, shape, read })
}

fn sampler_payload(words: &[u32; 4], index: u32) -> Vec<u8> {
    let mut w = Writer::default();
    words.iter().chain([&index]).for_each(|&v| w.u32(v));
    w.0
}

fn read_sampler(b: &[u8]) -> Option<([u32; 4], u32)> {
    let mut r = Reader::new(b);
    let s = ([r.u32()?, r.u32()?, r.u32()?, r.u32()?], r.u32()?);
    r.done().then_some(s)
}

fn check(kind: u8, payload: &[u8]) -> [u8; CHECK] {
    let mut data = Vec::with_capacity(payload.len() + 5);
    data.push(kind);
    data.extend_from_slice(&(payload.len() as u32).to_le_bytes());
    data.extend_from_slice(payload);
    md5(&data)[..CHECK].try_into().expect("8 bytes")
}

fn frame(kind: u8, payload: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(payload.len() + 5 + CHECK);
    out.push(kind);
    out.extend_from_slice(&(payload.len() as u32).to_le_bytes());
    out.extend_from_slice(payload);
    out.extend_from_slice(&check(kind, payload));
    out
}

/// A record's frames: each one's kind and payload.
type Frames<'a> = Vec<(u8, &'a [u8])>;

/// Each whole frame of `file` after its magic, and the length of the part they fill; `None` for a file of another kind.
fn frames(file: &[u8]) -> Option<(Frames<'_>, usize)> {
    let mut at = MAGIC.len();
    if file.get(..at)? != MAGIC {
        return None;
    }
    let mut out = Vec::new();
    while let Some(head) = file.get(at..at + 5) {
        let (kind, len) = (head[0], u32::from_le_bytes(head[1..5].try_into().expect("4 bytes")) as usize);
        let end = at + 5 + len;
        if len > MAX_FRAME {
            break;
        }
        let (Some(payload), Some(sum)) = (file.get(at + 5..end), file.get(end..end + CHECK)) else { break };
        if check(kind, payload) != sum {
            break;
        }
        out.push((kind, payload));
        at = end + CHECK;
    }
    Some((out, at))
}

impl Record {
    /// The record `file` holds: every whole frame up to the first torn one. Bytes of another kind hold none.
    pub fn parse(file: &[u8]) -> Record {
        let mut record = Record::default();
        let Some((frames, _)) = frames(file) else { return record };
        let (mut seen, mut pipelines) = (HashSet::new(), Vec::new());
        for (kind, payload) in frames {
            let read = match kind {
                PROGRAM => read_program(payload).map(|p| record.programs.insert(md5(payload), p)).is_some(),
                PIPELINE => payload
                    .split_first_chunk::<8>()
                    .and_then(|(order, rest)| Some((u64::from_le_bytes(*order), rest, read_pipeline(rest)?)))
                    .map(|(order, rest, p)| {
                        let key = md5(rest);
                        seen.insert(key).then(|| pipelines.push((order, key, p)))
                    })
                    .is_some(),
                SAMPLER => read_sampler(payload).map(|s| record.samplers.push(s)).is_some(),
                WARMED => read_warmed(payload).map(|w| record.warmed.insert(w)).is_some(),
                ROLE => read_role(payload)
                    .map(|(d, r)| {
                        let had = record.roles.entry(d).or_default();
                        *had = had.with(r);
                    })
                    .is_some(),
                _ => false,
            };
            record.unreadable += usize::from(!read);
        }
        pipelines.sort_by_key(|(order, ..)| *order);
        (record.keys, record.pipelines) = pipelines.into_iter().map(|(_, key, p)| (key, p)).unzip();
        record
    }

    /// What runs' binds said of the pipeline at `n` in [`Record::pipelines`].
    pub fn role(&self, n: usize) -> Role {
        self.roles.get(&of_digest(&self.pipelines[n].of)).copied().unwrap_or_default()
    }

    /// The places in [`Record::pipelines`] in the order a warm-up builds them: what feeds the present, nearest first,
    /// then what was bound before the first present, then the rest, each in bind order.
    pub fn warm_order(&self) -> Vec<usize> {
        let mut order: Vec<usize> = (0..self.pipelines.len()).collect();
        order.sort_by_cached_key(|&n| self.role(n).rank());
        order
    }

    /// The record at `path`, or an empty one where there is none.
    pub fn read(path: &Path) -> std::io::Result<Record> {
        match std::fs::read(path) {
            Ok(file) => Ok(Record::parse(&file)),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Record::default()),
            Err(e) => Err(e),
        }
    }
}

/// The record a run appends to, and the digests of the frames it holds.
struct Open {
    file: std::fs::File,
    written: HashSet<Digest>,
}

static OPEN: Mutex<Option<Open>> = Mutex::new(None);
/// Whether a record is open: read first, so recording costs nothing while it isn't.
static ON: AtomicBool = AtomicBool::new(false);
/// The next pipeline's place in bind order.
static ORDER: AtomicU64 = AtomicU64::new(0);
static UNWRITTEN: AtomicU64 = AtomicU64::new(0);

/// What the run recorded, for its stop notes.
pub struct Stats {
    pub pipelines: AtomicU64,
    pub programs: AtomicU64,
    pub samplers: AtomicU64,
}

pub static STATS: Stats = Stats { pipelines: AtomicU64::new(0), programs: AtomicU64::new(0), samplers: AtomicU64::new(0) };

/// The samplers of the record the run opened, to place before the title makes any.
static SAMPLERS: Mutex<Vec<([u32; 4], u32)>> = Mutex::new(Vec::new());

/// Appends what this run builds to the record at `path` from now on (made with its folder if missing, a torn last frame
/// cut off, a file of another kind started again), or stops with `None`.
pub fn open(path: Option<PathBuf>) -> std::io::Result<()> {
    let _scope = owner_scope(Owner::GpuObjects);
    let mut guard = OPEN.lock().unwrap_or_else(|e| e.into_inner());
    ON.store(false, Ordering::Relaxed);
    *guard = None;
    let Some(path) = path else { return Ok(()) };
    if let Some(folder) = path.parent() {
        std::fs::create_dir_all(folder)?;
    }
    let mut options = std::fs::OpenOptions::new();
    options.create(true).truncate(false).read(true).write(true);
    #[cfg(windows)]
    std::os::windows::fs::OpenOptionsExt::share_mode(&mut options, FILE_SHARE_READ);
    let mut file = match options.open(&path) {
        Ok(file) => file,
        Err(e) if e.raw_os_error() == Some(ERROR_SHARING_VIOLATION) => {
            let held = Record::read(&path)?;
            *SAMPLERS.lock().unwrap_or_else(|e| e.into_inner()) = held.samplers;
            return Err(std::io::Error::other("another run of this title is writing it; this run records nothing"));
        }
        Err(e) => return Err(e),
    };
    let mut bytes = Vec::new();
    file.read_to_end(&mut bytes)?;
    let (mut written, mut samplers, mut keep, mut next) = (HashSet::new(), Vec::new(), 0, 0);
    if let Some((frames, end)) = frames(&bytes) {
        keep = end;
        for (kind, payload) in frames {
            written.insert(key(kind, payload));
            if kind == SAMPLER
                && let Some(s) = read_sampler(payload)
            {
                samplers.push(s);
            }
            if kind == PIPELINE
                && let Some(order) = payload.first_chunk::<8>()
            {
                next = next.max(u64::from_le_bytes(*order).saturating_add(1));
            }
        }
    }
    ORDER.store(next, Ordering::Relaxed);
    if keep == 0 {
        file.set_len(0)?;
        file.write_all(MAGIC)?;
    } else {
        file.set_len(keep as u64)?;
    }
    file.seek(SeekFrom::End(0))?;
    *SAMPLERS.lock().unwrap_or_else(|e| e.into_inner()) = samplers;
    *guard = Some(Open { file, written });
    ON.store(true, Ordering::Relaxed);
    Ok(())
}

/// Whether a record is open.
pub fn enabled() -> bool {
    ON.load(Ordering::Relaxed)
}

/// The static samplers the open record placed, each S# and its index.
pub fn samplers() -> Vec<([u32; 4], u32)> {
    SAMPLERS.lock().unwrap_or_else(|e| e.into_inner()).clone()
}

/// What tells a frame from the others: the digest of its payload, a pipeline's place in bind order left out.
fn key(kind: u8, payload: &[u8]) -> Digest {
    match payload.split_at_checked(8) {
        Some((_, pipeline)) if kind == PIPELINE => md5(pipeline),
        _ => md5(payload),
    }
}

/// The next pipeline's place in the record's bind order, taken where its bind asks for its build; `None` while no
/// record is open.
pub fn order() -> Option<u64> {
    enabled().then(|| ORDER.fetch_add(1, Ordering::Relaxed))
}

/// A frame's making, for the record's thread.
type Note = Box<dyn FnOnce() + Send>;

/// The record's thread, once started: what it makes, in the order given.
static NOTES: Mutex<Option<Sender<Note>>> = Mutex::new(None);
/// Notes given and not yet made.
static QUEUED: AtomicU64 = AtomicU64::new(0);

/// Runs `note` on the record's own thread, after the notes given before it, while a record is open; on the caller's
/// thread where that thread can't start.
pub fn later(note: impl FnOnce() + Send + 'static) {
    if !enabled() {
        return;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    let mut notes = NOTES.lock().unwrap_or_else(|e| e.into_inner());
    if notes.is_none() {
        let (send, made) = std::sync::mpsc::channel::<Note>();
        let started = xsemu_telemetry::thread::spawn("pipeline-record", xsemu_telemetry::thread::Role::Io, move || {
            let _scope = owner_scope(Owner::GpuObjects);
            for note in made {
                note();
                QUEUED.fetch_sub(1, Ordering::Relaxed);
            }
        });
        match started {
            Ok(_) => *notes = Some(send),
            Err(_) => return note(),
        }
    }
    QUEUED.fetch_add(1, Ordering::Relaxed);
    if let Some(Err(unsent)) = notes.as_ref().map(|s| s.send(Box::new(note))) {
        QUEUED.fetch_sub(1, Ordering::Relaxed);
        drop(notes);
        (unsent.0)();
    }
}

/// Waits up to `wait` for the notes given so far to be written, when the title stops.
pub fn finish(wait: Duration) {
    let until = Instant::now() + wait;
    while QUEUED.load(Ordering::Relaxed) > 0 && Instant::now() < until {
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// Appends a frame of `kind` holding `payload` unless the record holds it; whether it was new.
fn append(kind: u8, payload: &[u8]) -> bool {
    let digest = key(kind, payload);
    let mut guard = OPEN.lock().unwrap_or_else(|e| e.into_inner());
    let Some(open) = guard.as_mut() else { return false };
    if !open.written.insert(digest) {
        return false;
    }
    if open.file.write_all(&frame(kind, payload)).is_err() && UNWRITTEN.fetch_add(1, Ordering::Relaxed) == 0 {
        eprintln!("xsemu-core: the pipeline record couldn't be written; what this run builds isn't recorded");
    }
    true
}

/// Records a program (as [`Program`] holds it), once a record, and gives its digest; `None` while no record is open.
pub fn program(native: &NativeProgram, params: Option<&[(u8, u8)]>, attributes: &[Attribute], named: &str, rays: bool) -> Option<Digest> {
    if !enabled() {
        return None;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    let payload = program_payload(native, params, attributes, named, rays);
    if append(PROGRAM, &payload) {
        STATS.programs.fetch_add(1, Ordering::Relaxed);
    }
    Some(md5(&payload))
}

/// Records `pipeline`, whose programs [`program`] recorded, once a record.
/// Records `pipeline` at `order` (from [`order`]), once a record.
pub fn pipeline(order: u64, pipeline: &Pipeline) {
    if !enabled() {
        return;
    }
    let _scope = owner_scope(Owner::GpuObjects);
    if append(PIPELINE, &pipeline_payload(order, pipeline)) {
        STATS.pipelines.fetch_add(1, Ordering::Relaxed);
    }
}

/// The digest of what a warmed mark is good for (a Core build, its ray settings, an adapter and its driver), as warmed frames name them.
pub fn host(identity: &[u8]) -> Digest {
    md5(identity)
}

impl Record {
    /// Its pipelines no warm-up has tried for the Core build, adapter and driver `host` names.
    pub fn unwarmed(&self, host: &Digest) -> usize {
        self.unwarmed_for(std::slice::from_ref(host))
    }

    /// Its pipelines no warm-up has tried for one or more of `hosts`.
    pub fn unwarmed_for(&self, hosts: &[Digest]) -> usize {
        self.keys.iter().filter(|k| hosts.iter().any(|h| !self.is_warmed(k, h))).count()
    }

    /// Whether a warm-up tried the pipeline of digest `pipeline` for `host`.
    pub fn is_warmed(&self, pipeline: &Digest, host: &Digest) -> bool {
        self.warmed.contains(&(*pipeline, *host))
    }
}

/// Records that a warm-up tried the pipeline of digest `pipeline` (from [`Record::keys`]) for `host`, once a record.
pub fn warmed(pipeline: &Digest, host: &Digest) {
    if enabled() {
        append(WARMED, &[&pipeline[..], &host[..]].concat());
    }
}

fn read_warmed(b: &[u8]) -> Option<(Digest, Digest)> {
    let (pipeline, host) = b.split_first_chunk::<16>()?;
    Some((*pipeline, host.try_into().ok()?))
}

/// Records what a run's bind said of the pipeline that runs `of`, once a record.
pub fn role(of: &Of, role: Role) {
    if enabled() {
        append(ROLE, &role_payload(of, role));
    }
}

/// Records that the static sampler of S# `words` was placed at `index`, once a record.
pub fn sampler(words: &[u32; 4], index: u32) {
    if enabled() && append(SAMPLER, &sampler_payload(words, index)) {
        STATS.samplers.fetch_add(1, Ordering::Relaxed);
    }
}

/// What the run recorded, or that it records nothing.
pub fn describe() -> String {
    if !enabled() {
        return "off".into();
    }
    let get = |n: &AtomicU64| n.load(Ordering::Relaxed);
    format!(
        "{} new pipelines, {} new programs, {} new static samplers recorded{}",
        get(&STATS.pipelines),
        get(&STATS.programs),
        get(&STATS.samplers),
        match get(&UNWRITTEN) {
            0 => String::new(),
            n => format!(", {n} frames not written"),
        }
    )
}

/// The record is the process's: tests that open one take turns.
#[cfg(test)]
pub(super) static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());

#[cfg(test)]
mod tests {
    use super::*;
    use xsemu_shader::container::{HwStage, StageIo, Wave};
    use xsemu_shader::translate::BufferPlace;

    fn native(code: u32) -> NativeProgram {
        NativeProgram {
            stage: HwStage::Ps,
            wave: Wave::W32,
            vgprs: 8,
            sgprs: 16,
            lds_bytes: 0,
            layout: Vec::new(),
            used: Vec::new(),
            io: StageIo::Merged,
            code: vec![code, 0xBF81_0000],
        }
    }

    fn program_of(code: u32) -> Program {
        Program {
            native: native(code),
            params: code.is_multiple_of(2).then(|| vec![(0, 1), (2, 3)]),
            attributes: vec![Attribute { slot: 0, offset: 4, format: 9, select: [4, 5, 6, 7], instance_rate: None }],
            named: format!("the pixel shader (container {code:x})"),
            rays: code == 5,
        }
    }

    fn payload(p: &Program) -> Vec<u8> {
        program_payload(&p.native, p.params.as_deref(), &p.attributes, &p.named, p.rays)
    }

    fn record(p: &Program) -> Option<Digest> {
        program(&p.native, p.params.as_deref(), &p.attributes, &p.named, p.rays)
    }

    fn a_graphics_state() -> Graphics {
        let mut g = Graphics {
            root_signature: 0x7777,
            vs: Bytecode { at: 1, bytes: 300 },
            ps: Bytecode { at: 1, bytes: 200 },
            topology: 3,
            targets: 2,
            depth_format: 45,
            samples: [1, 0],
            sample_mask: u32::MAX,
            flags: 0x8000_0001,
            ..Graphics::default()
        };
        g.target_formats[..2].copy_from_slice(&[28, 10]);
        g.blend.targets[1] = TargetBlend { enable: 1, src: 5, dst: 6, op: 1, write_mask: 0xF, ..TargetBlend::default() };
        g.rasterizer = Rasterizer {
            cull: 3,
            depth_bias: -4,
            depth_bias_clamp: 0.5,
            slope_scaled_depth_bias: -1.25,
            depth_clip: 1,
            ..Rasterizer::default()
        };
        g.depth_stencil.front = Face { fail: 1, depth_fail: 2, pass: 3, func: 4, read_mask: 0xF0, write_mask: 0x0F, _pad: [0; 2] };
        g.depth_stencil.depth_bounds = 1;
        g
    }

    fn pipelines(a: Digest, b: Digest) -> Vec<Pipeline> {
        let known = Known { buffer_word3: vec![(BufferPlace { param: 1, offset: 8 }, 0x3004_DFAC)], ..Known::default() };
        vec![
            Pipeline {
                of: Of::Graphics { g: a_graphics_state(), serialized: true, stages: vec![(Stage::Vertex, a), (Stage::Pixel, b)] },
                shape: vec![known.clone(), Known::default()],
                read: vec![
                    ReadFrom {
                        facts: Facts {
                            tables: vec![(1, 0x2_0000_0040)],
                            resource_heap: 0x3_0000_0000,
                            static_tables: vec![false, true],
                            volatile: true,
                            images_common: false,
                            words: vec![(0x2_0000_0048, 7), (0x2_0000_0054, 0x3004_DFAC)],
                            extents: vec![(0x5_0000_0000, 0x1_0000)],
                        },
                        none: false,
                    },
                    ReadFrom { facts: Facts { images_common: true, ..Facts::default() }, none: true },
                ],
            },
            Pipeline { of: Of::Compute { program: b, threads: [64, 1, 1] }, shape: vec![], read: vec![] },
        ]
    }

    #[test]
    fn programs_pipelines_and_samplers_read_back_as_written() {
        let (a, b) = (program_of(4), program_of(5));
        let mut file = MAGIC.to_vec();
        file.extend(frame(PROGRAM, &payload(&a)));
        file.extend(frame(PROGRAM, &payload(&b)));
        let (da, db) = (md5(&payload(&a)), md5(&payload(&b)));
        for p in pipelines(da, db) {
            file.extend(frame(PIPELINE, &pipeline_payload(0, &p)));
        }
        file.extend(frame(SAMPLER, &sampler_payload(&[1, 2, 3, 4], 17)));
        let record = Record::parse(&file);
        assert_eq!(record.programs.get(&da), Some(&a));
        assert_eq!(record.programs.get(&db), Some(&b));
        let mut want = pipelines(da, db);
        let Of::Graphics { g, .. } = &mut want[0].of else { unreachable!() };
        g.root_signature = 0;
        assert_eq!(record.pipelines, want, "in order, the root signature's address left out");
        assert_eq!(record.samplers, vec![([1, 2, 3, 4], 17)]);
        assert_eq!(record.unreadable, 0);
    }

    /// What a bind read, kept in the record, gives a warm-up the shapes the bind gave and so the keys its translations
    /// were made under: two programs sharing the pipeline's known runs past their cap, V#s in a static table, in a
    /// volatile one (guarded) and in no one run, T#s in a table and in the resource heap, an image pair and a table's
    /// own run.
    #[test]
    fn a_warm_up_derives_from_the_record_the_shapes_and_keys_of_the_binds_that_recorded_them() {
        use crate::xs::binder::{self, RootArgs, Roots, State};
        use crate::xs::bindless::Directory;
        use xsemu_shader::binding::KNOWN_RUNS;
        use xsemu_shader::container::native::RootType;
        use xsemu_shader::translate::ImagePair;

        const P: u64 = 1 << 16;
        let (table, volatile, heap) = (0x2000_0000u64, 0x2100_0000u64, 0x3000_0000u64);
        let mut directory = Directory::new(8);
        assert!(directory.map(0x1_0000_0000, 64 * P, 1, 2, 0));
        assert!(directory.map(0x1_0100_0000, 2 * P, 3, 4, 0));
        assert!(directory.map(table, P, 5, 6, 0));
        let mut words = HashMap::new();
        let mut put = |at: u64, v: &[u32]| v.iter().enumerate().for_each(|(i, &w)| _ = words.insert(at + 4 * i as u64, w));
        for k in 0..40u32 {
            put(table + 16 * u64::from(k), &[k * 0x1_0000, 1, 256, 3 << 28]);
        }
        put(table + 16 * 40, &[0, 1 | 4 << 16, 0x10_0000, 1 << 28]);
        put(volatile, &[0, 0x101, 64, 3 << 28]);
        put(table + 0x800, &[0, 0x49 << 20, 0, 0, 0, 0, 0, 0]);
        put(heap + 0x40, &[0, 0x0D << 20, 0, 0, 0, 0, 0, 0]);
        let read = |at: u64| words.get(&at).copied();

        let param = |root, slot| RootParam { root, table_offset_dwords: 0, sgprs: 1, base_register: 0, user_data: slot, slot };
        let a_layout = [param(RootType::Table, 0), param(RootType::Table, 1), param(RootType::ResourceHeap, 2)];
        let b_layout = [param(RootType::Table, 0)];
        let a_places: Vec<BufferPlace> =
            (0..=40).map(|k| BufferPlace { param: 0, offset: 16 * k }).chain([BufferPlace { param: 1, offset: 0 }]).collect();
        let b_places = [BufferPlace { param: 0, offset: 16 }, BufferPlace { param: 0, offset: 32 }];
        let pairs = [ImagePair { read: (0, 0x800), store: (2, 0x40) }];
        let images = [(0, 0x800), (2, 0x40)];
        let tables = [(0, 64, None)];
        let a = Sought { places: &a_places, pairs: &pairs, images: &images, tables: &tables };
        let b = Sought { places: &b_places, pairs: &[], images: &[], tables: &[] };

        let mut args = RootArgs::default();
        args.set_signature(1);
        args.set_table(0, table);
        args.set_table(1, volatile);
        let roots = Roots { resource_heap: heap, ..Roots::default() };
        let static_tables = [true, false, false];
        let state = |images_common| State { args: &args, roots: &roots, static_tables: &static_tables, volatile: true, images_common };

        let mut runs = Vec::new();
        let mut bound = Vec::new();
        let mut read_from = Vec::new();
        for (layout, sought, common) in [(&a_layout[..], a, true), (&b_layout[..], b, false)] {
            let run = |base: u64, bytes: u64, _| {
                directory.run_covering(base, bytes)?;
                (runs.len() < KNOWN_RUNS as usize).then(|| runs.push((base, bytes))).map(|()| runs.len() as u8 - 1)
            };
            bound.push(binder::shape(layout, sought, state(common), read, run, &mut Vec::new()));
            let facts = binder::facts(layout, sought, state(common), read, |at| directory.run_extent(at));
            read_from.push(ReadFrom { facts, none: false });
        }
        assert_eq!(runs.len(), KNOWN_RUNS as usize, "the runs ran out");
        let [a_bound, b_bound] = &bound[..] else { unreachable!() };
        assert_eq!((a_bound.buffer_word3.len(), a_bound.buffer_runs.len()), (42, 31), "one V# in no one run, the last past the runs");
        assert_eq!((a_bound.buffer_guarded.len(), a_bound.image_classes.len(), a_bound.image_guarded.len()), (1, 2, 1));
        assert_eq!(a_bound.table_runs, [(0, 0)]);
        assert!(a_bound.images_apart && a_bound.images_common);
        assert_eq!((b_bound.buffer_word3.len(), b_bound.buffer_runs.len()), (2, 0), "no runs left for the second program");

        let (da, db) = ([1; 16], [2; 16]);
        let recorded = Pipeline {
            of: Of::Graphics { g: Graphics::default(), serialized: false, stages: vec![(Stage::Vertex, da), (Stage::Pixel, db)] },
            shape: bound.clone(),
            read: read_from,
        };
        let mut file = MAGIC.to_vec();
        file.extend(frame(PIPELINE, &pipeline_payload(0, &recorded)));
        let record = Record::parse(&file);
        assert_eq!(record.pipelines, [recorded]);
        let warmed = record.pipelines[0].derived([(&a_layout[..], a), (&b_layout[..], b)]).expect("the record kept what was read");
        assert_eq!(warmed, bound);
        let program = native(4);
        for (w, k) in warmed.iter().zip(&bound) {
            assert_eq!(xsemu_shader::cache::key(&program, None, &[], w), xsemu_shader::cache::key(&program, None, &[], k));
        }
    }

    /// What a bind read can be the least a frame holds: no tables, words or runs, only the images' common case.
    #[test]
    fn a_pipeline_whose_bind_read_nothing_but_its_state_reads_back() {
        let p = Pipeline {
            of: Of::Compute { program: [3; 16], threads: [64, 1, 1] },
            shape: vec![Known { images_common: true, ..Known::default() }],
            read: vec![ReadFrom { facts: Facts { images_common: true, ..Facts::default() }, none: false }],
        };
        let mut file = MAGIC.to_vec();
        file.extend(frame(PIPELINE, &pipeline_payload(0, &p)));
        let record = Record::parse(&file);
        assert_eq!((record.pipelines, record.unreadable), (vec![p], 0));
    }

    #[test]
    fn pipelines_read_back_in_bind_order_and_once_whatever_order_their_builds_wrote_them() {
        let [graphics, compute] = <[Pipeline; 2]>::try_from(pipelines([1; 16], [2; 16])).unwrap();
        let mut file = MAGIC.to_vec();
        for (order, p) in [(7, &compute), (3, &graphics), (9, &graphics)] {
            file.extend(frame(PIPELINE, &pipeline_payload(order, p)));
        }
        let record = Record::parse(&file);
        let compute_at = record.pipelines.iter().map(|p| matches!(p.of, Of::Compute { .. })).collect::<Vec<_>>();
        assert_eq!(compute_at, [false, true]);
        assert_eq!(key(PIPELINE, &pipeline_payload(3, &graphics)), key(PIPELINE, &pipeline_payload(9, &graphics)));
    }

    #[test]
    fn notes_are_made_on_the_records_thread_in_the_order_given_and_finish_waits_for_them() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        let dir = std::env::temp_dir().join(format!("xsemu-record-notes-{}", std::process::id()));
        open(Some(dir.join("title.xpr"))).unwrap();
        let made = std::sync::Arc::new(Mutex::new(Vec::new()));
        let caller = std::thread::current().id();
        for n in 0..100 {
            let made = made.clone();
            later(move || {
                std::thread::sleep(Duration::from_micros(200));
                made.lock().unwrap().push((n, std::thread::current().id() != caller));
            });
        }
        finish(Duration::from_secs(10));
        let made = std::mem::take(&mut *made.lock().unwrap());
        assert_eq!(made, (0..100).map(|n| (n, true)).collect::<Vec<_>>());
        open(None).unwrap();
        later(|| panic!("nothing is noted while no record is open"));
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// Role frames from several runs read back as one role per pipeline, the nearest depth and any early bind kept,
    /// whatever shape each pipeline was built for, and a warm-up's order puts what feeds the present first, nearest
    /// first, then what was bound before the first present, then the rest, each in bind order.
    #[test]
    fn a_warm_up_builds_what_feeds_the_present_first_then_what_was_bound_early() {
        let [graphics, compute] = <[Pipeline; 2]>::try_from(pipelines([1; 16], [2; 16])).unwrap();
        let other_shape = Pipeline { shape: vec![Known::default(); 2], read: vec![], ..graphics.clone() };
        let early = Pipeline { of: Of::Compute { program: [3; 16], threads: [8, 8, 1] }, shape: vec![], read: vec![] };
        let near = Pipeline { of: Of::Compute { program: [4; 16], threads: [8, 8, 1] }, shape: vec![], read: vec![] };
        let mut file = MAGIC.to_vec();
        for (order, p) in [&compute, &graphics, &early, &other_shape, &near].into_iter().enumerate() {
            file.extend(frame(PIPELINE, &pipeline_payload(order as u64, p)));
        }
        let role = |of: &Of, feeds, early| frame(ROLE, &role_payload(of, Role { feeds, early }));
        file.extend(role(&graphics.of, Some(5), false));
        file.extend(role(&graphics.of, Some(3), true));
        file.extend(role(&graphics.of, Some(6), false));
        file.extend(role(&early.of, None, true));
        file.extend(role(&near.of, Some(0), false));
        let record = Record::parse(&file);
        assert_eq!(record.unreadable, 0);
        assert_eq!(record.role(1), Role { feeds: Some(3), early: true }, "the nearest depth and an early bind, of every run");
        assert_eq!(record.role(3), record.role(1), "what a pipeline runs, whatever shape it was built for");
        assert_eq!(record.role(0), Role::default());
        assert_eq!(record.warm_order(), [4, 1, 3, 2, 0]);
        assert_eq!(of_digest(&graphics.of), of_digest(&other_shape.of));
        assert_ne!(of_digest(&graphics.of), of_digest(&compute.of));
        assert_eq!(
            read_role(&role_payload(&compute.of, Role { feeds: None, early: false })),
            Some((of_digest(&compute.of), Role::default()))
        );
        let (early, feeds) = (Role { feeds: None, early: true }, |d| Role { feeds: Some(d), early: false });
        assert_eq!(early.news(0), Some(0x80));
        assert_eq!(early.news(0x80), None, "an early bind is news once");
        assert_eq!(Role::default().news(0), None);
        assert_eq!(feeds(3).news(0x80), Some(0x84));
        assert_eq!(feeds(3).news(0x84), None);
        assert_eq!(feeds(5).news(0x84), None, "a deeper bind is no news");
        assert_eq!(feeds(0).news(0x84), Some(0x81));
        assert_eq!(Role { feeds: Some(8), early: true }.news(0), Some(0x89));
    }

    #[test]
    fn a_pipeline_counts_as_warmed_only_for_the_adapter_and_driver_a_warm_up_built_it_for() {
        let mut file = MAGIC.to_vec();
        for (order, p) in pipelines([1; 16], [2; 16]).iter().enumerate() {
            file.extend(frame(PIPELINE, &pipeline_payload(order as u64, p)));
        }
        let record = Record::parse(&file);
        let (this, other) = (host(b"adapter, driver 1"), host(b"adapter, driver 2"));
        assert_eq!(record.keys.len(), 2);
        assert_eq!(record.unwarmed(&this), 2);
        file.extend(frame(WARMED, &[&record.keys[0][..], &this[..]].concat()));
        let record = Record::parse(&file);
        assert_eq!((record.unwarmed(&this), record.unwarmed(&other), record.unreadable), (1, 2, 0));
    }

    /// A pipeline is warmed for several hosts (a Core build, and a read-back under the executable's name) only once
    /// a warm-up tried it for each.
    #[test]
    fn a_pipeline_is_warmed_for_several_hosts_only_once_tried_for_each() {
        let mut file = MAGIC.to_vec();
        for (order, p) in pipelines([1; 16], [2; 16]).iter().enumerate() {
            file.extend(frame(PIPELINE, &pipeline_payload(order as u64, p)));
        }
        let (build, name) = (host(b"build"), host(b"read back under a name"));
        let keys = Record::parse(&file).keys;
        file.extend(frame(WARMED, &[&keys[0][..], &build[..]].concat()));
        file.extend(frame(WARMED, &[&keys[1][..], &build[..]].concat()));
        file.extend(frame(WARMED, &[&keys[1][..], &name[..]].concat()));
        let record = Record::parse(&file);
        assert_eq!((record.unwarmed_for(&[build, name]), record.unwarmed(&build), record.unwarmed(&name)), (1, 0, 1));
        assert!(record.is_warmed(&keys[1], &name) && !record.is_warmed(&keys[0], &name));
    }

    #[test]
    fn the_record_lives_in_the_sandbox_under_the_titles_folder_id() {
        assert_eq!(path(Path::new("sb"), "1A2B3C4D"), Path::new("sb").join("xsemu-pipeline-record").join("1A2B3C4D.xpr"));
    }

    #[test]
    fn a_torn_or_altered_frame_ends_the_record_there() {
        let a = program_of(4);
        let mut file = MAGIC.to_vec();
        file.extend(frame(PROGRAM, &payload(&a)));
        let whole = file.len();
        file.extend(frame(SAMPLER, &sampler_payload(&[1, 2, 3, 4], 17)));
        for cut in whole..file.len() {
            let (frames, end) = frames(&file[..cut]).unwrap();
            assert_eq!((frames.len(), end), (1, whole), "cut at {cut}");
        }
        let mut altered = file.clone();
        altered[whole + 7] ^= 1;
        assert_eq!(Record::parse(&altered).samplers, vec![]);
        assert_eq!(Record::parse(b"XPR0").programs.len(), 0);
    }

    #[test]
    fn a_frame_another_core_wrote_is_counted_unreadable_and_skipped() {
        let mut file = MAGIC.to_vec();
        file.extend(frame(PIPELINE, &[9, 9, 9]));
        file.extend(frame(SAMPLER, &sampler_payload(&[5, 6, 7, 8], 1)));
        let record = Record::parse(&file);
        assert_eq!((record.unreadable, record.samplers.len()), (1, 1));
    }

    #[test]
    fn a_run_appends_each_frame_once_and_the_next_cuts_a_torn_end_and_goes_on() {
        let _one = ONE_AT_A_TIME.lock().unwrap_or_else(|e| e.into_inner());
        let dir = std::env::temp_dir().join(format!("xsemu-record-test-{}", std::process::id()));
        let path = dir.join("title.xpr");
        open(Some(path.clone())).unwrap();
        let (a, b) = (program_of(4), program_of(5));
        let (da, db) = (record(&a).unwrap(), record(&b).unwrap());
        assert_eq!(record(&a), Some(da));
        for p in pipelines(da, db).iter().chain(&pipelines(da, db)) {
            pipeline(order().unwrap(), p);
        }
        sampler(&[1, 2, 3, 4], 17);
        open(None).unwrap();
        assert_eq!(record(&a), None, "nothing is recorded while none is open");
        let mut bytes = std::fs::read(&path).unwrap();
        let first = Record::parse(&bytes);
        assert_eq!((first.programs.len(), first.pipelines.len(), first.samplers.len()), (2, 2, 1));

        bytes.extend_from_slice(&frame(SAMPLER, &sampler_payload(&[9, 9, 9, 9], 3))[..10]);
        std::fs::write(&path, &bytes).unwrap();
        open(Some(path.clone())).unwrap();
        assert_eq!(samplers(), vec![([1, 2, 3, 4], 17)]);
        record(&program_of(6));
        assert_eq!(order(), Some(2), "the places go on after the last the record holds");
        pipeline(order().unwrap(), &pipelines(da, db)[0]);
        sampler(&[1, 2, 3, 4], 17);
        sampler(&[4, 3, 2, 1], 18);
        open(None).unwrap();
        let second = Record::read(&path).unwrap();
        assert_eq!((second.programs.len(), second.pipelines.len(), second.samplers.len()), (3, 2, 2));
        assert_eq!(Record::read(&dir.join("none.xpr")).unwrap().pipelines.len(), 0);
        std::fs::remove_dir_all(dir).unwrap();
    }
}
