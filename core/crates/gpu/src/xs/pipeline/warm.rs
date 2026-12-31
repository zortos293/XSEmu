//! `xsemu-core warm-up`'s builds: each pipeline of a title's record ([`record::Pipeline`]) translated and compiled as
//! the run that recorded it built it, on a console device of the warm-up's own, outside the game. The record's static
//! samplers are placed where the run placed them before anything translates, so each program comes out as the run's
//! DXIL (from the translation cache where it holds it) and its host pipeline under the run's key in the pipeline
//! cache; a pipeline the cache holds already isn't compiled again. Nothing is placed for the GPU to run, and no
//! pipeline is kept past its compile.

use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, OnceLock};
use std::time::Instant;

use xsemu_telemetry::Owner;
use xsemu_telemetry::alloc::owner_scope;

use xsemu_shader::translate::Known;

use super::{
    Device, Found, Refusal, Stage, StageRecipe, compute_key, compute_pipeline, compute_refusal_key, drawn_by, graphics_key, graphics_root,
    host_root, stream_pipeline, translated,
};
use crate::device::Gpu;
use crate::xs::abi::Edition;
use crate::xs::com::{ComPtr, Hresult};
use crate::xs::entry::CreateDeviceParams;
use crate::xs::record::{self, Digest, Record};
use crate::xs::{compile, pipeline_cache};

/// What building one recorded pipeline came to.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Built {
    /// The pipeline cache holds its compiled form already.
    Kept,
    /// Compiled and kept, its driver compile taking `ms`, of `dxil` bytes.
    Compiled { ms: f64, dxil: usize },
    /// The pipeline cache holds its compiled form, and the driver was given it (`CachedPSO`), taking `ms`: the driver
    /// keeps what it makes of it in its own cache, under this executable's name, for the runs after.
    ReadBack { ms: f64 },
    /// Its programs trace rays, and `gpu.raytracing` is off.
    RaysOff,
    /// Not compiled: the warm-up was cancelled while it waited for memory.
    Cancelled,
}

/// A translated pipeline's compile.
type Compile = Box<dyn FnOnce(&Device) -> Result<(), Refusal> + Send>;

/// A pipeline translated, not yet compiled: its key in the pipeline cache and its DXIL bytes.
pub struct Translated {
    pub key: [u8; 16],
    /// The key a refusal of it is kept under.
    pub refusal: [u8; 16],
    pub dxil: usize,
    compile: Compile,
}

/// The warm-up's console device and the record's programs as builds take them.
pub struct Warmer {
    device: ComPtr<Device>,
    programs: HashMap<Digest, Arc<StageRecipe>>,
    /// Each program's analysis, made the first time a pipeline's shape is derived for it.
    found: HashMap<Digest, OnceLock<Found>>,
    /// The record's static samplers placed where it says.
    pub samplers_placed: usize,
}

// SAFETY: the device is free-threaded, as the title's is; the programs are shared read-only.
unsafe impl Send for Warmer {}
unsafe impl Sync for Warmer {}

impl Warmer {
    /// A console device on `gpu` with `record`'s static samplers placed, and its programs.
    pub fn new(gpu: Arc<Gpu>, raytracing: bool, record: &Record) -> Result<Warmer, Hresult> {
        let _scope = owner_scope(Owner::GpuObjects);
        let params = CreateDeviceParams { version: 0x0002_0004, ..Default::default() };
        let device = Device::new(gpu, params, raytracing, Edition::Marked)?;
        let samplers_placed = device.bindless.place_static_samplers(&record.samplers);
        let programs = record
            .programs
            .iter()
            .map(|(d, p)| {
                let recipe = StageRecipe::new(Arc::new(p.native.clone()), p.params.clone(), p.attributes.clone(), p.named.clone());
                let _ = recipe.rays.set(p.rays);
                (*d, Arc::new(recipe))
            })
            .collect();
        let found = record.programs.keys().map(|d| (*d, OnceLock::new())).collect();
        Ok(Warmer { device: ComPtr::new(device), programs, found, samplers_placed })
    }

    /// `p` translated as its run did, or `Built::RaysOff`, or why it can't be.
    pub fn translate(&self, p: &record::Pipeline) -> Result<Result<Translated, Built>, String> {
        let programs = p
            .programs()
            .iter()
            .map(|d| self.programs.get(d).cloned())
            .collect::<Option<Vec<_>>>()
            .ok_or("a program the record doesn't hold")?;
        let device = &self.device.inner;
        if !device.raytracing && programs.iter().any(|s| s.skipped_without_rays()) {
            return Ok(Err(Built::RaysOff));
        }
        let shape = self.shape(p, &programs);
        let known = |k: usize| shape.get(k).cloned().unwrap_or_else(Known::default);
        let why = |(hr, why): Refusal| format!("{why} ({hr:#010x})");
        match &p.of {
            record::Of::Compute { .. } => {
                let dxil = translated(device, &programs[0], &known(0)).map_err(why)?.dxil;
                let key = compute_key(&dxil);
                let refusal = compute_refusal_key(&programs[0], &known(0));
                let dxil_bytes = dxil.len();
                let compile = Box::new(move |device: &Device| {
                    let root = host_root(device).map_err(|hr| (hr, "the host refused the compute root signature".to_string()))?;
                    compute_pipeline(&device.gpu.device, &root, &dxil, &refusal)
                        .map(drop)
                        .map_err(|e| (e.code().0, "the host refused the pipeline".into()))
                });
                Ok(Ok(Translated { key, refusal, dxil: dxil_bytes, compile }))
            }
            record::Of::Graphics { g, stages, .. } => {
                let mut dxil: Vec<(Stage, Arc<Vec<u8>>)> = Vec::new();
                for (k, ((stage, _), s)) in stages.iter().zip(&programs).enumerate() {
                    dxil.push((*stage, translated(device, s, &known(k)).map_err(why)?.dxil));
                }
                let g = drawn_by(*g, programs.iter().map(|s| &*s.native));
                let shaders: Vec<(Stage, &[u8])> = dxil.iter().map(|(s, d)| (*s, &d[..])).collect();
                let (_, key) = graphics_key(&g, &shaders).map_err(why)?;
                let dxil_bytes = dxil.iter().map(|(_, d)| d.len()).sum();
                let compile = Box::new(move |device: &Device| {
                    let root = graphics_root(device).map_err(|hr| (hr, "the host refused the graphics root signature".to_string()))?;
                    let shaders: Vec<(Stage, &[u8])> = dxil.iter().map(|(s, d)| (*s, &d[..])).collect();
                    stream_pipeline(&device.gpu.device, &root, &g, &shaders).map(drop)
                });
                Ok(Ok(Translated { key, refusal: key, dxil: dxil_bytes, compile }))
            }
        }
    }

    /// The shape `p`'s build is for, as a run's bind would give it now: derived from what the bind that asked for it
    /// read, with each known run taking the next of the pipeline's in program order as a bind's do, where the record
    /// kept that; else the shape recorded.
    fn shape(&self, p: &record::Pipeline, programs: &[Arc<StageRecipe>]) -> Vec<Known> {
        let found: Option<Vec<&Found>> =
            p.programs().iter().zip(programs).map(|(d, s)| Some(self.found.get(d)?.get_or_init(|| Found::of(&s.native)))).collect();
        let derived = found.and_then(|found| p.derived(programs.iter().zip(found).map(|(s, f)| (&s.native.layout[..], f.sought()))));
        derived.unwrap_or_else(|| p.shape.clone())
    }

    /// Compiles `t` unless the pipeline cache holds its compiled form or a refusal of it; a compiled form it holds is
    /// given to the driver with `read_back`, past the compile memory gate as a compile is, else left alone. With `wait`, it starts once
    /// the compile memory gate ([`compile::admit`]) lets it, unless `cancelled` is set by then; without, `t` comes back
    /// (`Ok(Err(t))`) when the gate won't let it start now ([`compile::try_admit`]), for the caller to take other work.
    /// `running` is called with its DXIL bytes as the driver compile starts, and what it returns is held until it ends.
    pub fn compile<G>(
        &self,
        t: Translated,
        read_back: bool,
        cancelled: &AtomicBool,
        wait: bool,
        running: impl FnOnce(usize) -> G,
    ) -> Result<Result<Built, Translated>, String> {
        let kept = pipeline_cache::has(&t.key);
        if kept && !read_back {
            return Ok(Ok(Built::Kept));
        }
        if !kept && pipeline_cache::refused(&super::on_this_stack(&t.refusal)) {
            return Err("the host gave up compiling it before, on this adapter and driver".into());
        }
        let admitted = if wait { compile::admit_unless(t.dxil, || cancelled.load(Ordering::Relaxed)) } else { compile::try_admit(t.dxil) };
        let Some(_admitted) = admitted else {
            return Ok(if wait { Ok(Built::Cancelled) } else { Err(t) });
        };
        if cancelled.load(Ordering::Relaxed) {
            return Ok(Ok(Built::Cancelled));
        }
        let _running = running(t.dxil);
        let started = Instant::now();
        // admitted here, so a kept form the driver turns down is compiled again without waiting for room beside itself
        let gated = super::GATED.with(|g| g.replace(true));
        let made = (t.compile)(&self.device.inner);
        super::GATED.with(|g| g.set(gated));
        made.map_err(|(hr, why)| format!("{why} ({hr:#010x})"))?;
        let ms = started.elapsed().as_secs_f64() * 1e3;
        if kept {
            return Ok(Ok(Built::ReadBack { ms }));
        }
        Ok(Ok(Built::Compiled { ms, dxil: t.dxil }))
    }
}
