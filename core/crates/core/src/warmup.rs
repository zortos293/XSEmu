//! `xsemu-core warm-up`: a title's pipelines built before it runs, so its first minutes of play compile none
//! (docs/core/ARCHITECTURE.md section 7). It reads the title's pipeline record (`xsemu_gpu::xs::record`: each pipeline
//! a run bound, in the order it first did, with what its build translated) and builds each one as that run did,
//! outside the game, on threads of its own, what a run found feeding the present first, nearest first, then what it
//! bound before the title's first present, then the rest ([`present_first`]): translated into the translation cache, compiled into the compiled-pipeline
//! cache, both in the sandbox the runs use. A pipeline either cache already holds costs a lookup, so a warm-up stopped
//! part way goes on where it stopped when run again, and pipelines that come out the same are compiled once. With
//! `--progress-json` it speaks the launcher's warm-up lines on stdout (docs/launcher-protocol.md, "Warm-up") and takes
//! `{"cmd":"cancel"}` (or the end of stdin) as a cancel: no more builds start, the running ones finish and it exits with
//! code 4.

use std::io::BufRead;

use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};

use serde_json::json;

/// The exit code of a warm-up cancelled with builds left; 3 refuses one beside another Core, 2 is no GPU.
pub const CANCELLED: u8 = 4;
#[cfg(windows)]
pub const ANOTHER_CORE: u8 = 3;
#[cfg(windows)]
pub const NO_DEVICE: u8 = 2;
/// The exit code of a warm-up process that stopped to give back what the driver kept for the pipelines it refused,
/// for the warm-up that started it to start another ([`supervise`]).
#[cfg(windows)]
const RESTART: u8 = 5;
/// Set on a warm-up process another started: how many started before it, and the PID of the one that started it.
#[cfg(windows)]
const CHILD: &str = "XSEMU_WARMUP_CHILD";
#[cfg(windows)]
const PARENT: &str = "XSEMU_WARMUP_PARENT";
/// The file a warm-up process that stops to restart leaves its counters and seconds in, for the next to go on from.
#[cfg(windows)]
const CARRY: &str = "XSEMU_WARMUP_CARRY";
/// How long after a warm-up process starts the host's heaps are first read as its own: the telemetry's host pass reads
/// them every 10 s.
#[cfg(windows)]
const SETTLE: std::time::Duration = std::time::Duration::from_secs(25);

#[cfg(windows)]
/// DXIL bytes from which a compile counts among the giants the progress lines name.
const GIANT_DXIL: usize = 1 << 20;

/// A pass's counters, shared by its threads.
#[derive(Default)]
pub struct Counts {
    /// Pipelines of the phase whose build ended, whatever it came to.
    pub done: AtomicU64,
    pub failed: AtomicU64,
    /// Compiled now, found compiled in the pipeline cache, the same as one built before in this pass, and tracing rays
    /// with `gpu.raytracing` off.
    pub compiled: AtomicU64,
    pub kept: AtomicU64,
    pub same: AtomicU64,
    /// Found compiled in the pipeline cache and given to the driver, as no warm-up had under this executable's name
    /// ([`read_back_host`]), and the milliseconds the driver took over them.
    pub read_back: AtomicU64,
    pub read_back_ms: AtomicU64,
    pub rays_off: AtomicU64,
    /// Driver compiles running, past the compile memory gate, and those of them of at least `GIANT_DXIL` bytes.
    pub in_flight: AtomicU64,
    pub giants: AtomicU64,
    /// Milliseconds the driver compiles took, summed over the threads.
    pub compile_ms: AtomicU64,
    /// The pipelines of the pass a run found writing what feeds the present, and those of them whose build ended.
    pub present_total: AtomicU64,
    pub present_done: AtomicU64,
}

#[cfg(windows)]
impl Counts {
    /// Counts a driver compile of `dxil` bytes in flight until the guard drops.
    fn running(&self, dxil: usize) -> Running<'_> {
        let giant = u64::from(dxil >= GIANT_DXIL);
        self.in_flight.fetch_add(1, Ordering::Relaxed);
        self.giants.fetch_add(giant, Ordering::Relaxed);
        Running(self, giant)
    }
}

#[cfg(windows)]
struct Running<'a>(&'a Counts, u64);

#[cfg(windows)]
impl Drop for Running<'_> {
    fn drop(&mut self) {
        self.0.in_flight.fetch_sub(1, Ordering::Relaxed);
        self.0.giants.fetch_sub(self.1, Ordering::Relaxed);
    }
}

fn get(n: &AtomicU64) -> u64 {
    n.load(Ordering::Relaxed)
}

/// What a warm-up process that stopped to restart hands the next: its counters, all but those running, and its seconds.
fn carried(counts: &Counts, secs: f64) -> serde_json::Value {
    json!({
        "failed": get(&counts.failed),
        "compiled": get(&counts.compiled),
        "kept": get(&counts.kept),
        "same": get(&counts.same),
        "rays_off": get(&counts.rays_off),
        "compile_ms": get(&counts.compile_ms),
        "read_back": get(&counts.read_back),
        "read_back_ms": get(&counts.read_back_ms),
        "secs": secs,
    })
}

/// Takes up what [`carried`] handed on into `counts`; the seconds it ran.
fn carry_on(counts: &Counts, v: &serde_json::Value) -> f64 {
    let n = |k: &str| v[k].as_u64().unwrap_or(0);
    counts.failed.store(n("failed"), Ordering::Relaxed);
    counts.compiled.store(n("compiled"), Ordering::Relaxed);
    counts.kept.store(n("kept"), Ordering::Relaxed);
    counts.same.store(n("same"), Ordering::Relaxed);
    counts.rays_off.store(n("rays_off"), Ordering::Relaxed);
    counts.compile_ms.store(n("compile_ms"), Ordering::Relaxed);
    counts.read_back.store(n("read_back"), Ordering::Relaxed);
    counts.read_back_ms.store(n("read_back_ms"), Ordering::Relaxed);
    v["secs"].as_f64().unwrap_or(0.0)
}

/// The phase of the launcher's list this warm-up runs: the pipelines a run bound.
pub const BOUND: &str = "bound";

pub fn start_line(total: u64, full: bool, threads: usize) -> String {
    json!({"ev": "warmup_start", "total": total, "full": full, "threads": threads}).to_string()
}

/// A progress line: `counts` of `phase`, `total` pipelines in it, `secs` since it started.
pub fn progress_line(phase: &str, counts: &Counts, total: u64, secs: f64, ram_free_mb: Option<u64>, paused_for_ram: bool) -> String {
    let done = get(&counts.done);
    let rate = if secs > 0.0 { done as f64 / secs } else { 0.0 };
    let mut line = json!({
        "ev": "warmup_progress",
        "done": done,
        "total": total,
        "keys_per_s": (rate * 10.0).round() / 10.0,
        "giants_compiling": get(&counts.giants),
        "in_flight": get(&counts.in_flight),
        "failed": get(&counts.failed),
        "read_back": get(&counts.read_back),
        "phase": phase,
        "paused_for_ram": paused_for_ram,
        "present_done": get(&counts.present_done),
        "present_total": get(&counts.present_total),
        "present_ready": present_ready(counts),
    });
    if rate > 0.0 {
        line["eta_s"] = json!((total.saturating_sub(done) as f64 / rate).round() as u64);
    }
    if let Some(mb) = ram_free_mb {
        line["ram_free_mb"] = json!(mb);
    }
    line.to_string()
}

/// Whether every pipeline a run found writing what feeds the present has been built, so a run started now draws its
/// picture without waiting on compiles; false while the record knows of none.
pub fn present_ready(counts: &Counts) -> bool {
    let total = get(&counts.present_total);
    total > 0 && get(&counts.present_done) >= total
}

/// Puts `record`'s pipelines (and their keys) in the order a warm-up builds them ([`Record::warm_order`]): what a run
/// found feeding the present, nearest first, then what it bound before the first present, then the rest. Whether each
/// feeds the present, in the new order.
#[cfg(any(windows, test))]
fn present_first(record: &mut xsemu_gpu::xs::record::Record) -> Vec<bool> {
    let order = record.warm_order();
    let feeding = order.iter().map(|&n| record.role(n).feeds.is_some()).collect();
    let mut pipelines: Vec<_> = std::mem::take(&mut record.pipelines).into_iter().map(Some).collect();
    let keys = std::mem::take(&mut record.keys);
    for &n in &order {
        record.pipelines.push(pipelines[n].take().expect("each place once"));
        record.keys.push(keys[n]);
    }
    feeding
}

/// The last line: what the pass built, whether it ran out its list, and its exit code.
pub fn done_line(counts: &Counts, total: u64, secs: f64, cancelled: bool) -> String {
    let left = total.saturating_sub(get(&counts.done));
    let built = get(&counts.compiled) + get(&counts.kept) + get(&counts.same) + get(&counts.read_back);
    json!({
        "ev": "warmup_done",
        "built": built,
        "failed": get(&counts.failed),
        "left": left,
        "too_big": 0,
        "took_s": (secs * 10.0).round() / 10.0,
        "complete": left == 0,
        "cancelled": cancelled && left > 0,
        "code": if cancelled && left > 0 { CANCELLED } else { 0 },
        "compiled": get(&counts.compiled),
        "kept": get(&counts.kept),
        "read_back": get(&counts.read_back),
        "same": get(&counts.same),
        "rays_off": get(&counts.rays_off),
    })
    .to_string()
}

/// The ray settings a warmed mark names: `gpu.raytracing`, and `gpu.ray_misses` only while ray tracing is off, the
/// only time it changes what a pipeline tracing rays builds to.
#[cfg(windows)]
fn rays(on: &impl Fn(&str) -> bool) -> [bool; 2] {
    let tracing = on("gpu.raytracing");
    [tracing, !tracing && on("gpu.ray_misses")]
}

/// What a warmed mark is good for: the adapter and driver `adapter` names (`Gpu::driver_identity`), this build of the
/// Core, by its executable's size and time, since another build may translate a pipeline differently, and whether
/// `gpu.raytracing` and `gpu.ray_misses` are on, since with ray tracing off a pipeline tracing rays is built with its
/// rays missing or skipped.
#[cfg(windows)]
fn host(adapter: &[u8], rays: [bool; 2]) -> xsemu_gpu::xs::record::Digest {
    let build = std::env::current_exe().and_then(std::fs::metadata).map_or_else(
        |_| Vec::new(),
        |m| {
            let at = m.modified().ok().and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_nanos() as u64);
            [m.len().to_le_bytes(), at.to_le_bytes()].concat()
        },
    );
    xsemu_gpu::xs::record::host(&[adapter, &build, &rays.map(u8::from)].concat())
}

/// What a read-back mark is good for: the adapter and driver `adapter` names and the name this Core's executable has,
/// in lower case, whatever its folder or build. NVIDIA's driver keeps what it makes of a compiled form it is given
/// (`CachedPSO`) in a cache of its own for each executable name: a pipeline given to it under one name is read back
/// again at full cost under another, and a new build under the same name finds it.
#[cfg(any(windows, test))]
fn read_back_host(adapter: &[u8], exe: &std::path::Path) -> xsemu_gpu::xs::record::Digest {
    let name = exe.file_name().map(|n| n.to_string_lossy().to_lowercase()).unwrap_or_default();
    xsemu_gpu::xs::record::host(&[b"read back under".as_slice(), adapter, name.as_bytes()].concat())
}

/// The longest read-back counted as one the driver had kept, or cheap enough not to matter: one it took longer over is
/// given to it again by the next warm-up, which finds it kept if this one's exit kept it.
#[cfg(windows)]
const READ_BACK_KEPT_MS: f64 = 1000.0;

/// Whether what building a pipeline came to leaves nothing for the driver to read back under this executable's name:
/// compiled here, read back quickly, nothing to read back, or a failure another warm-up would only repeat.
#[cfg(windows)]
fn read_back_settled(outcome: &Result<Option<xsemu_gpu::xs::warm::Built>, String>) -> bool {
    use xsemu_gpu::xs::warm::Built;
    match outcome {
        Ok(Some(Built::ReadBack { ms })) => *ms <= READ_BACK_KEPT_MS,
        Ok(Some(Built::Cancelled)) | Ok(None) => false,
        Ok(Some(Built::Kept | Built::Compiled { .. } | Built::RaysOff)) | Err(_) => true,
    }
}

/// `--check`'s line: the recorded pipelines, those no warm-up has built for this adapter and driver or read back under
/// this executable's name, and of them the ones only owed a read-back.
pub fn check_line(pipelines: usize, unwarmed: usize, read_back_owed: usize) -> String {
    json!({"ev": "warmup_check", "pipelines": pipelines, "unwarmed": unwarmed, "read_back_owed": read_back_owed}).to_string()
}

pub fn error_line(message: &str) -> String {
    json!({"ev": "error", "message": message}).to_string()
}

/// Whether the launcher's line is a cancel.
fn is_cancel(line: &str) -> bool {
    serde_json::from_str::<serde_json::Value>(line).is_ok_and(|v| v["cmd"] == "cancel")
}

/// Sets `cancel` when `input` gives a cancel line or ends.
pub fn watch(input: impl BufRead, cancel: &AtomicBool) {
    for line in input.lines() {
        match line {
            Ok(l) if !is_cancel(&l) => continue,
            _ => break,
        }
    }
    cancel.store(true, Ordering::Relaxed);
}

/// A one-line account of a pass for stderr.
pub fn summary(counts: &Counts, total: u64, secs: f64) -> String {
    format!(
        "{} of {total} recorded pipelines in {secs:.1} s: {} compiled ({:.1} s of driver compiles), {} already compiled, {} read back \
         ({:.1} s), {} the same as another, {} tracing rays with gpu.raytracing off, {} failed",
        get(&counts.done),
        get(&counts.compiled),
        get(&counts.compile_ms) as f64 / 1e3,
        get(&counts.kept),
        get(&counts.read_back),
        get(&counts.read_back_ms) as f64 / 1e3,
        get(&counts.same),
        get(&counts.rays_off),
        get(&counts.failed)
    )
}

#[cfg(windows)]
/// Prints `line` to stdout with `--progress-json`, else its account to stderr.
fn say(json_out: bool, line: &str, human: impl FnOnce() -> String) {
    if json_out {
        println!("{line}");
    } else {
        eprintln!("xsemu-core: warm-up: {}", human());
    }
}

/// Each recorded pipeline's shape as a run's first binds build it: a program whose image accesses have a common case
/// (`tagged`, by `translate::report_tag`) is built for it (`Known::images_common`, with a shape where it had none)
/// until a run reports otherwise, and a report lasts one run, so every run's first builds are those. A record from
/// before the common case, or a build after a report, has it off; warmed as recorded, it fills the caches with
/// builds the next run's first binds don't ask for. What a bind read for a shape is read so too.
#[cfg(any(windows, test))]
fn as_first_built(pipelines: &mut [xsemu_gpu::xs::record::Pipeline], tagged: impl Fn(&xsemu_gpu::xs::record::Digest) -> bool) {
    for p in pipelines {
        let programs = p.programs();
        if !programs.iter().any(&tagged) {
            continue;
        }
        if p.shape.is_empty() {
            p.shape = vec![xsemu_shader::translate::Known::default(); programs.len()];
        }
        for (k, d) in p.shape.iter_mut().zip(&programs) {
            k.images_common |= tagged(d);
        }
        for (r, d) in p.read.iter_mut().zip(&programs) {
            r.facts.images_common |= tagged(d);
        }
    }
}

#[cfg(windows)]
pub fn run(opts: &crate::cli::WarmUpOptions) -> std::process::ExitCode {
    use std::collections::VecDeque;
    use std::process::ExitCode;
    use std::sync::{Arc, Mutex};
    use std::time::{Duration, Instant};

    use xsemu_gpu::xs::record::Record;
    use xsemu_gpu::xs::warm::{Built, Translated, Warmer};
    use xsemu_settings::Store;
    use xsemu_telemetry::alloc::owner_scope;
    use xsemu_telemetry::sampler::{self, Sampler};
    use xsemu_telemetry::thread::{Role, spawn, spawn_with_stack};
    use xsemu_telemetry::{Domain, Owner};

    let json_out = opts.progress_json;
    let started = Instant::now();
    let fail = |code: u8, message: String| {
        say(json_out, &error_line(&message), || message.clone());
        ExitCode::from(code)
    };
    let nothing = |why: &str| {
        if opts.check {
            say(json_out, &check_line(0, 0, 0), || why.to_string());
            return ExitCode::SUCCESS;
        }
        let counts = Counts::default();
        say(json_out, &start_line(0, opts.full, 0), || why.to_string());
        say(json_out, &done_line(&counts, 0, 0.0, false), String::new);
        ExitCode::SUCCESS
    };
    let Some(game) = &opts.game else { return nothing("no game folder given: nothing to warm up") };
    let child: Option<u32> = std::env::var(CHILD).ok().and_then(|n| n.parse().ok());
    if !opts.check
        && let Some(pid) = other_core()
    {
        return fail(ANOTHER_CORE, format!("another XSEmu Core is running (xsemu-core.exe {pid})"));
    }
    let store = match Store::new(crate::all_settings()) {
        Ok(s) => s,
        Err(e) => return fail(1, e.to_string()),
    };
    if let Some(path) = &opts.settings {
        match std::fs::read_to_string(path) {
            Ok(text) => store.load_toml(&text).iter().for_each(|p| eprintln!("xsemu-core: {p}")),
            Err(e) => eprintln!("xsemu-core: settings file {}: {e}", path.display()),
        }
    }
    let on = |id: &str| store.key::<bool>(id).map(|k| store.get(k)).unwrap_or(false);
    let restart_mb = store.key::<i64>("warmup.restart_mb").map(|k| store.get(k).max(0) as u64).unwrap_or(0);
    if !opts.check && child.is_none() && restart_mb > 0 {
        return supervise();
    }
    if !on("gpu.shader_cache") {
        return nothing("gpu.shader_cache is off, so a run reads no cache a warm-up could fill");
    }
    let sandbox = match crate::app::sandbox_of(opts.sandbox.as_deref()) {
        Ok(s) => s,
        Err(e) => return fail(1, e.to_string()),
    };
    let package = match xsemu_loader::Package::open(game) {
        Ok(p) => p,
        Err(e) => return fail(1, e.to_string()),
    };
    let Some(id) = package.folder_id() else { return nothing("the package names no title id to keep a record under") };
    let record_scope = owner_scope(Owner::GpuObjects);
    let path = xsemu_gpu::xs::record::path(&sandbox, id);
    // a static sampler first placed here (its pipeline's run stopped before building it) is recorded, so the next run
    // places it where its translation here did
    if !opts.check
        && let Err(e) = xsemu_gpu::xs::record::open(Some(path.clone()))
    {
        eprintln!("xsemu-core: warm-up: the pipeline record can't be added to: {e}; samplers placed here aren't recorded");
    }
    let read_started = Instant::now();
    let mut record = match Record::read(&path) {
        Ok(r) => r,
        Err(e) => return fail(1, format!("the pipeline record: {e}")),
    };
    drop(record_scope);
    if record.pipelines.is_empty() {
        return nothing("the title has no pipeline record yet: one run of it records what it builds");
    }
    if opts.check {
        let read_ms = read_started.elapsed().as_secs_f64() * 1e3;
        let adapter_started = Instant::now();
        let (host, read_back) = match xsemu_gpu::device::driver_identity(opts.warp) {
            Ok(identity) => (host(&identity, rays(&on)), read_back_host(&identity, &exe())),
            Err(e) => return fail(NO_DEVICE, format!("no D3D12 adapter: {e}")),
        };
        let unwarmed = record.unwarmed_for(&[host, read_back]);
        let read_back_owed = record.unwarmed(&read_back);
        let total = record.keys.len();
        eprintln!(
            "xsemu-core: warm-up --check: the record read in {read_ms:.0} ms, the adapter in {:.0} ms, {:.0} ms in all",
            adapter_started.elapsed().as_secs_f64() * 1e3,
            started.elapsed().as_secs_f64() * 1e3
        );
        say(json_out, &check_line(total, unwarmed, read_back_owed), || {
            format!(
                "{unwarmed} of {total} recorded pipelines not warmed up for this Core, GPU and driver, {read_back_owed} not read back under \
                 this executable's name"
            )
        });
        return ExitCode::SUCCESS;
    }
    if on("gpu.lazy_pipelines") && on("gpu.specialize_buffers") {
        let _scope = owner_scope(Owner::GpuObjects);
        let tagged: std::collections::HashSet<_> =
            record.programs.iter().filter(|(_, p)| xsemu_shader::translate::report_tag(&p.native).is_some()).map(|(&d, _)| d).collect();
        as_first_built(&mut record.pipelines, |d| tagged.contains(d));
    }
    let _sampler = Sampler::start(|| Duration::from_secs(1));
    let gpu = match xsemu_gpu::device::Gpu::new(opts.warp) {
        Ok(g) => g,
        Err(e) => return fail(NO_DEVICE, format!("no D3D12 device: {e}")),
    };
    let host = host(&gpu.driver_identity(), rays(&on));
    let read_back = read_back_host(&gpu.driver_identity(), &exe());
    let caches = std::path::absolute(sandbox.join("xsemu-shader-cache"))
        .and_then(|f| xsemu_shader::cache::set_folder(Some(f)))
        .and_then(|()| std::path::absolute(sandbox.join("xsemu-pipeline-cache")))
        .and_then(|f| xsemu_gpu::xs::pipeline_cache::set_folder(Some(f), &gpu.driver_identity()));
    if let Err(e) = caches {
        return fail(1, format!("the caches: {e}"));
    }
    xsemu_gpu::xs::compile::set_ray_misses(on("gpu.ray_misses"));
    if let Ok(k) = store.key::<i64>("gpu.compile_stack_mb") {
        xsemu_gpu::xs::compile::set_stack_mb(store.get(k).max(0) as usize);
    }
    let warmer = match Warmer::new(gpu, on("gpu.raytracing"), &record) {
        Ok(w) => Arc::new(w),
        Err(hr) => return fail(NO_DEVICE, format!("the console device: {hr:#010x}")),
    };
    eprintln!(
        "xsemu-core: warm-up: {} recorded pipelines of {} programs, {} of {} static samplers placed where the record says{}",
        record.pipelines.len(),
        record.programs.len(),
        warmer.samplers_placed,
        record.samplers.len(),
        match record.unreadable {
            0 => String::new(),
            n => format!(", {n} entries another version of the Core wrote skipped"),
        }
    );

    let threads = if opts.threads == 0 { xsemu_gpu::xs::compile::threads() } else { opts.threads };
    xsemu_gpu::xs::compile::set_threads(threads);
    let total = record.pipelines.len() as u64;
    let counts = Arc::new(Counts::default());
    let carry = std::env::var_os(CARRY).map(std::path::PathBuf::from);
    let before_secs = match carry.as_ref().filter(|_| child.is_some_and(|n| n > 0)) {
        Some(file) => std::fs::read(file).ok().and_then(|b| serde_json::from_slice(&b).ok()).map_or(0.0, |v| carry_on(&counts, &v)),
        None => 0.0,
    };
    let mut feeding = present_first(&mut record);
    let present_total = feeding.iter().filter(|&&f| f).count() as u64;
    counts.present_total.store(present_total, Ordering::Relaxed);
    eprintln!("xsemu-core: warm-up: {present_total} of the {total} pipelines feed the present, built first");
    // a warm-up started again after one stopped to give memory back goes on where that one stopped: the pipelines it
    // tried are counted done, and the launcher sees one warm-up
    if child.is_some_and(|n| n > 0) {
        let left: Vec<bool> = record.keys.iter().map(|k| !record.warmed.contains(&(*k, host))).collect();
        let mut kept = left.iter().copied();
        record.pipelines.retain(|_| kept.next().unwrap_or(true));
        let mut kept = left.iter().copied();
        record.keys.retain(|_| kept.next().unwrap_or(true));
        let built = feeding.iter().zip(&left).filter(|&(&f, &l)| f && !l).count() as u64;
        counts.present_done.store(built, Ordering::Relaxed);
        let mut kept = left.iter().copied();
        feeding.retain(|_| kept.next().unwrap_or(true));
        counts.done.store(total - record.pipelines.len() as u64, Ordering::Relaxed);
    } else {
        say(json_out, &start_line(total, opts.full, threads), || format!("{total} pipelines on {threads} threads"));
    }
    let feeding = Arc::new(feeding);
    let read_backs = Arc::new(xsemu_gpu::xs::pipeline_cache::ReadBacks::under(&exe_name()));
    let owed: Arc<Vec<bool>> = Arc::new(record.keys.iter().map(|k| !record.is_warmed(k, &read_back)).collect());
    let pipelines = Arc::new(record.pipelines);
    let pipeline_keys = Arc::new(record.keys);
    let cancel = Arc::new(AtomicBool::new(false));
    if json_out {
        let cancel = cancel.clone();
        let _ = spawn("warm-up-stdin", Role::Io, move || watch(std::io::stdin().lock(), &cancel));
    }
    let next = Arc::new(AtomicU64::new(0));
    let keys = Arc::new(Mutex::new(std::collections::HashSet::new()));
    let said = Arc::new(AtomicU64::new(0));
    let waiting: Arc<Mutex<VecDeque<usize>>> = Arc::default();
    let same_as_another: Arc<Mutex<Vec<usize>>> = Arc::default();
    let phase_started = Instant::now();
    let workers: Vec<_> = (0..threads)
        .filter_map(|k| {
            let (warmer, pipelines, counts, next, keys, cancel, said, waiting) = (
                warmer.clone(),
                pipelines.clone(),
                counts.clone(),
                next.clone(),
                keys.clone(),
                cancel.clone(),
                said.clone(),
                waiting.clone(),
            );
            let (pipeline_keys, same_as_another, owed, read_backs, feeding) =
                (pipeline_keys.clone(), same_as_another.clone(), owed.clone(), read_backs.clone(), feeding.clone());
            spawn_with_stack(&format!("warm-up-{k}"), Role::ShaderCompile, Some(xsemu_gpu::xs::compile::stack_bytes()), move || {
                let _scope = owner_scope(Owner::GpuObjects);
                let compile =
                    |t: Translated, read_back: bool, wait: bool| warmer.compile(t, read_back, &cancel, wait, |dxil| counts.running(dxil));
                let held = || waiting.lock().unwrap_or_else(|e| e.into_inner());
                let attempt = |n: usize, again: bool, wait: bool| match warmer.translate(&pipelines[n]) {
                    Err(why) => Some(Err(why)),
                    Ok(Err(built)) => Some(Ok(Some(built))),
                    Ok(Ok(t)) if !again && !keys.lock().unwrap_or_else(|e| e.into_inner()).insert(t.key) => Some(Ok(None)),
                    Ok(Ok(t)) => {
                        let (key, owed) = (t.key, !read_backs.has(&t.key));
                        match compile(t, owed, wait) {
                            Ok(Err(_)) => None,
                            built => {
                                let built = built.map(|b| b.ok());
                                if owed && read_back_settled(&built) {
                                    read_backs.mark(&key);
                                }
                                Some(built)
                            }
                        }
                    }
                };
                while !cancel.load(Ordering::Relaxed) {
                    let mut outcome = None;
                    let first_held = held().pop_front();
                    if let Some(n) = first_held {
                        match attempt(n, true, false) {
                            None => held().push_front(n),
                            Some(o) => outcome = Some((n, o)),
                        }
                    }
                    if outcome.is_none() {
                        let n = next.fetch_add(1, Ordering::Relaxed) as usize;
                        outcome = if n < pipelines.len() {
                            match attempt(n, false, false) {
                                None => {
                                    held().push_back(n);
                                    None
                                }
                                Some(o) => Some((n, o)),
                            }
                        } else {
                            let last_held = held().pop_front();
                            match last_held {
                                Some(n) => attempt(n, true, true).map(|o| (n, o)),
                                None => break,
                            }
                        };
                    }
                    let Some((n, outcome)) = outcome else { continue };
                    match outcome {
                        Ok(Some(Built::Cancelled)) => {}
                        Ok(None) => same_as_another.lock().unwrap_or_else(|e| e.into_inner()).push(n),
                        _ => xsemu_gpu::xs::record::warmed(&pipeline_keys[n], &host),
                    }
                    if owed[n] && read_back_settled(&outcome) {
                        xsemu_gpu::xs::record::warmed(&pipeline_keys[n], &read_back);
                    }
                    match outcome {
                        Ok(Some(Built::Cancelled)) => break,
                        Ok(None) => counts.same.fetch_add(1, Ordering::Relaxed),
                        Ok(Some(Built::Kept)) => counts.kept.fetch_add(1, Ordering::Relaxed),
                        Ok(Some(Built::ReadBack { ms })) => {
                            counts.read_back_ms.fetch_add(ms as u64, Ordering::Relaxed);
                            counts.read_back.fetch_add(1, Ordering::Relaxed)
                        }
                        Ok(Some(Built::RaysOff)) => counts.rays_off.fetch_add(1, Ordering::Relaxed),
                        Ok(Some(Built::Compiled { ms, .. })) => {
                            counts.compile_ms.fetch_add(ms as u64, Ordering::Relaxed);
                            counts.compiled.fetch_add(1, Ordering::Relaxed)
                        }
                        Err(why) => {
                            if said.fetch_add(1, Ordering::Relaxed) < 20 {
                                eprintln!("xsemu-core: warm-up: recorded pipeline {n}: {why}");
                            }
                            counts.failed.fetch_add(1, Ordering::Relaxed)
                        }
                    };
                    counts.done.fetch_add(1, Ordering::Relaxed);
                    if feeding[n] && counts.present_done.fetch_add(1, Ordering::Relaxed) + 1 == present_total {
                        eprintln!(
                            "xsemu-core: warm-up: the {present_total} pipelines that feed the present are built in {:.1} s: a run \
                             started now draws its picture without waiting on them",
                            started.elapsed().as_secs_f64()
                        );
                    }
                }
            })
            .ok()
        })
        .collect();
    let mut held = xsemu_gpu::xs::compile::held_for_memory();
    let host_heaps_mb = || {
        sampler::try_latest().and_then(|s| {
            s.owners.iter().find(|r| r.owner == Owner::HostHeaps && r.domain == Domain::Ram).map(|r| r.bytes.max(0) as u64 >> 20)
        })
    };
    let (mut baseline, mut restart) = (None, false);
    while workers.iter().any(|w| !w.is_finished()) {
        std::thread::sleep(Duration::from_millis(250));
        if child.is_some()
            && !restart
            && started.elapsed() >= SETTLE
            && let Some(mb) = host_heaps_mb()
        {
            let b = *baseline.get_or_insert(mb);
            if restart_due(mb.saturating_sub(b), restart_mb) {
                eprintln!(
                    "xsemu-core: warm-up: host.heaps {mb} MB, {} MB past this process's {b} MB (warmup.restart_mb {restart_mb}): \
                     a new warm-up process once the running builds end",
                    mb - b
                );
                restart = true;
                cancel.store(true, Ordering::Relaxed);
            }
        }
        if phase_started.elapsed().as_millis() % 1000 >= 250 {
            continue;
        }
        let now = xsemu_gpu::xs::compile::held_for_memory();
        let ram = sampler::try_latest().map(|s| s.system.available >> 20).filter(|&mb| mb > 0);
        let line = progress_line(BOUND, &counts, total, before_secs + phase_started.elapsed().as_secs_f64(), ram, now > held);
        held = now;
        say(json_out, &line, || summary(&counts, total, phase_started.elapsed().as_secs_f64()));
    }
    for w in workers {
        let _ = w.join();
    }
    let secs = before_secs + phase_started.elapsed().as_secs_f64();
    let line = progress_line(BOUND, &counts, total, secs, None, false);
    say(json_out, &line, String::new);
    eprintln!("xsemu-core: warm-up: {}", summary(&counts, total, secs));
    for line in xsemu_gpu::xs::pipeline_stats::status() {
        eprintln!("xsemu-core: {line}");
    }
    if restart && get(&counts.done) < total {
        // the next process counts what this one tried as done; one that came out the same as another is covered once
        // that other one's compile ends, which the next process tries if this one didn't finish it
        for n in same_as_another.lock().unwrap_or_else(|e| e.into_inner()).iter() {
            xsemu_gpu::xs::record::warmed(&pipeline_keys[*n], &host);
        }
        xsemu_gpu::xs::record::finish(Duration::from_secs(5));
        if let Some(file) = &carry {
            let _ = std::fs::write(file, carried(&counts, before_secs + started.elapsed().as_secs_f64()).to_string());
        }
        return ExitCode::from(RESTART);
    }
    let cancelled = cancel.load(Ordering::Relaxed) && get(&counts.done) < total;
    // a pipeline that came out the same as another is tried once that other one's compile ends, which only a complete
    // warm-up promises
    if !cancelled {
        for n in same_as_another.lock().unwrap_or_else(|e| e.into_inner()).iter() {
            xsemu_gpu::xs::record::warmed(&pipeline_keys[*n], &host);
            if owed[*n] {
                xsemu_gpu::xs::record::warmed(&pipeline_keys[*n], &read_back);
            }
        }
    }
    say(json_out, &done_line(&counts, total, before_secs + started.elapsed().as_secs_f64(), cancelled), || summary(&counts, total, secs));
    if cancelled { ExitCode::from(CANCELLED) } else { ExitCode::SUCCESS }
}

/// This Core's executable, as the driver names its cache after it.
#[cfg(windows)]
fn exe() -> std::path::PathBuf {
    std::env::current_exe().unwrap_or_default()
}

/// This Core's executable's file name.
#[cfg(windows)]
fn exe_name() -> String {
    exe().file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
}

/// Runs the warm-up in processes of its own, one after another: each stops once the host's heaps have grown
/// `warmup.restart_mb` past what they were when it settled ([`RESTART`]), since the driver keeps what it allocated for
/// every pipeline it refused for the life of the process, and the next goes on where it stopped. Their lines go to the
/// launcher as one warm-up's; a cancel on stdin reaches the one running.
#[cfg(windows)]
fn supervise() -> std::process::ExitCode {
    let exe = match std::env::current_exe() {
        Ok(e) => e,
        Err(e) => {
            eprintln!("xsemu-core: warm-up: this program's path: {e}");
            return std::process::ExitCode::from(1);
        }
    };
    let carry = std::env::temp_dir().join(format!("xsemu-warmup-{}.json", std::process::id()));
    let _gone = Removed(carry.clone());
    for n in 0u32.. {
        let status = std::process::Command::new(&exe)
            .args(std::env::args_os().skip(1))
            .env(CHILD, n.to_string())
            .env(PARENT, std::process::id().to_string())
            .env(CARRY, &carry)
            .status();
        match status.map(|s| s.code()) {
            Ok(Some(code)) if code == i32::from(RESTART) => {
                eprintln!("xsemu-core: warm-up: process {n} stopped to give its memory back; starting process {}", n + 1)
            }
            Ok(Some(code)) => return std::process::ExitCode::from(u8::try_from(code).unwrap_or(1)),
            Ok(None) => return std::process::ExitCode::from(1),
            Err(e) => {
                eprintln!("xsemu-core: warm-up: starting process {n}: {e}");
                return std::process::ExitCode::from(1);
            }
        }
    }
    unreachable!("0.. never ends")
}

/// A file removed when dropped.
#[cfg(windows)]
struct Removed(std::path::PathBuf);

#[cfg(windows)]
impl Drop for Removed {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

/// When the host's heaps, grown `grown_mb` past what they were once the warm-up process settled, call for a new
/// process: at `restart_mb` or more, unless `restart_mb` is 0.
#[cfg(any(windows, test))]
fn restart_due(grown_mb: u64, restart_mb: u64) -> bool {
    restart_mb > 0 && grown_mb >= restart_mb
}

/// Another `xsemu-core.exe` process than this one, by its PID.
#[cfg(windows)]
fn other_core() -> Option<u32> {
    use windows::Win32::Foundation::CloseHandle;
    use windows::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
    };
    // SAFETY: a snapshot of the process list, closed below.
    let snap = unsafe { CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) }.ok()?;
    let mut e = PROCESSENTRY32W { dwSize: size_of::<PROCESSENTRY32W>() as u32, ..Default::default() };
    let me = std::process::id();
    let parent: Option<u32> = std::env::var(PARENT).ok().and_then(|p| p.parse().ok());
    let mut found = None;
    // SAFETY: walks the snapshot with an entry of the size it says.
    let mut more = unsafe { Process32FirstW(snap, &mut e) }.is_ok();
    while more {
        let len = e.szExeFile.iter().position(|&c| c == 0).unwrap_or(e.szExeFile.len());
        let name = String::from_utf16_lossy(&e.szExeFile[..len]);
        if e.th32ProcessID != me && Some(e.th32ProcessID) != parent && name.eq_ignore_ascii_case("xsemu-core.exe") {
            found = Some(e.th32ProcessID);
            break;
        }
        // SAFETY: as above.
        more = unsafe { Process32NextW(snap, &mut e) }.is_ok();
    }
    // SAFETY: the snapshot opened above.
    let _ = unsafe { CloseHandle(snap) };
    found
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_restarted_warm_up_goes_on_with_the_counters_and_seconds_the_last_handed_on() {
        let before = Counts::default();
        for (n, v) in [
            (&before.failed, 3),
            (&before.compiled, 40),
            (&before.kept, 7),
            (&before.same, 2),
            (&before.rays_off, 1),
            (&before.compile_ms, 9000),
            (&before.read_back, 11),
            (&before.read_back_ms, 500),
        ] {
            n.store(v, Ordering::Relaxed);
        }
        let next = Counts::default();
        let secs = carry_on(&next, &serde_json::from_str(&carried(&before, 312.5).to_string()).unwrap());
        assert_eq!(secs, 312.5);
        assert_eq!(done_line(&next, 100, secs, false), done_line(&before, 100, 312.5, false));
    }

    #[test]
    fn a_new_process_is_due_once_the_host_heaps_grow_the_setting() {
        assert!(!restart_due(4095, 4096));
        assert!(restart_due(4096, 4096));
        assert!(!restart_due(60_000, 0), "0 never restarts");
    }

    /// A recorded shape without the common case (from before it, or after a report), and a pipeline built with no
    /// shape, are warmed as a run's first binds build them: each tagged program for its common case, the others as
    /// recorded; a pipeline with no tagged program keeps its shape.
    #[test]
    fn recorded_shapes_are_warmed_as_a_runs_first_binds_build_them() {
        use xsemu_gpu::xs::record::{Of, Pipeline};
        use xsemu_shader::translate::Known;
        let compute = |program: u8, shape: Vec<Known>| Pipeline {
            of: Of::Compute { program: [program; 16], threads: [64, 1, 1] },
            shape,
            read: Vec::new(),
        };
        let classed = Known { image_classes: vec![((0, 0), 1)], ..Known::default() };
        let mut pipelines =
            vec![compute(1, vec![classed.clone()]), compute(2, Vec::new()), compute(3, Vec::new()), compute(3, vec![classed.clone()])];
        as_first_built(&mut pipelines, |d| d[0] != 3);
        let common = Known { images_common: true, ..Known::default() };
        assert_eq!(pipelines[0].shape, vec![Known { images_common: true, ..classed.clone() }]);
        assert_eq!(pipelines[1].shape, vec![common]);
        assert_eq!((pipelines[2].shape.clone(), pipelines[3].shape.clone()), (Vec::new(), vec![classed.clone()]));
        let mut read = compute(1, vec![classed]);
        read.read = vec![xsemu_gpu::xs::record::ReadFrom { facts: xsemu_gpu::xs::binder::Facts::default(), none: false }];
        as_first_built(std::slice::from_mut(&mut read), |_| true);
        assert!(read.read[0].facts.images_common, "what a bind read for it is read so too");
    }

    fn value(line: &str) -> serde_json::Value {
        serde_json::from_str(line).unwrap()
    }

    /// A warm-up builds what a run found feeding the present first, nearest first, then what it bound before the first
    /// present, then the rest, each pipeline keeping its key; the progress line says when the first of them are built.
    #[test]
    fn what_feeds_the_present_is_built_first_and_the_line_says_when_it_is_done() {
        use xsemu_gpu::xs::record::{Of, Pipeline, Record, Role, of_digest};
        let compute =
            |program: u8| Pipeline { of: Of::Compute { program: [program; 16], threads: [64, 1, 1] }, shape: vec![], read: vec![] };
        let mut record =
            Record { pipelines: (0..5).map(compute).collect(), keys: (0..5).map(|k| [k + 100; 16]).collect(), ..Record::default() };
        let mut role = |program: u8, feeds, early| record.roles.insert(of_digest(&compute(program).of), Role { feeds, early });
        role(1, None, true);
        role(2, Some(4), false);
        role(4, Some(1), true);
        let feeding = present_first(&mut record);
        let programs: Vec<u8> = record.pipelines.iter().map(|p| p.programs()[0][0]).collect();
        assert_eq!(programs, [4, 2, 1, 0, 3]);
        assert_eq!(record.keys.iter().map(|k| k[0] - 100).collect::<Vec<_>>(), programs, "each keeps its key");
        assert_eq!(feeding, [true, true, false, false, false]);

        let c = Counts::default();
        let p = value(&progress_line(BOUND, &c, 5, 1.0, None, false));
        assert_eq!(p["present_ready"].as_bool(), Some(false), "no run found what feeds the present");
        c.present_total.store(2, Ordering::Relaxed);
        c.present_done.store(1, Ordering::Relaxed);
        let p = value(&progress_line(BOUND, &c, 5, 1.0, None, false));
        assert_eq!(
            (p["present_done"].as_u64(), p["present_total"].as_u64(), p["present_ready"].as_bool()),
            (Some(1), Some(2), Some(false))
        );
        c.present_done.store(2, Ordering::Relaxed);
        assert_eq!(value(&progress_line(BOUND, &c, 5, 1.0, None, false))["present_ready"].as_bool(), Some(true));
    }

    #[test]
    fn the_lines_are_the_protocols() {
        let s = value(&start_line(1775, false, 4));
        assert_eq!(
            (s["ev"].as_str(), s["total"].as_u64(), s["full"].as_bool(), s["threads"].as_u64()),
            (Some("warmup_start"), Some(1775), Some(false), Some(4))
        );
        let c = Counts::default();
        let p = value(&progress_line(BOUND, &c, 100, 0.0, None, false));
        assert_eq!((p["done"].as_u64(), p["phase"].as_str(), p["keys_per_s"].as_f64()), (Some(0), Some("bound"), Some(0.0)));
        assert!(p.get("eta_s").is_none() && p.get("ram_free_mb").is_none(), "no rate, no ETA");
        c.done.store(30, Ordering::Relaxed);
        c.in_flight.store(3, Ordering::Relaxed);
        let p = value(&progress_line(BOUND, &c, 100, 10.0, Some(12288), true));
        assert_eq!((p["keys_per_s"].as_f64(), p["eta_s"].as_u64(), p["ram_free_mb"].as_u64()), (Some(3.0), Some(23), Some(12288)));
        assert_eq!((p["in_flight"].as_u64(), p["paused_for_ram"].as_bool()), (Some(3), Some(true)));
    }

    #[test]
    fn a_cancel_with_builds_left_ends_with_code_4_and_one_after_the_last_as_a_finish() {
        let c = Counts::default();
        c.done.store(40, Ordering::Relaxed);
        c.compiled.store(25, Ordering::Relaxed);
        c.kept.store(10, Ordering::Relaxed);
        c.same.store(3, Ordering::Relaxed);
        c.failed.store(2, Ordering::Relaxed);
        let d = value(&done_line(&c, 100, 12.34, true));
        assert_eq!((d["built"].as_u64(), d["failed"].as_u64(), d["left"].as_u64()), (Some(38), Some(2), Some(60)));
        assert_eq!((d["complete"].as_bool(), d["cancelled"].as_bool(), d["code"].as_u64()), (Some(false), Some(true), Some(4)));
        assert_eq!(d["took_s"].as_f64(), Some(12.3));
        c.done.store(100, Ordering::Relaxed);
        let d = value(&done_line(&c, 100, 1.0, true));
        assert_eq!((d["complete"].as_bool(), d["cancelled"].as_bool(), d["code"].as_u64()), (Some(true), Some(false), Some(0)));
        assert_eq!(value(&error_line("another \"Core\"\n"))["message"].as_str(), Some("another \"Core\"\n"));
        assert!(summary(&c, 100, 1.0).starts_with("100 of 100 recorded pipelines"));
    }

    #[test]
    fn a_check_says_how_many_recorded_pipelines_no_warm_up_has_built() {
        let v: serde_json::Value = serde_json::from_str(&check_line(1909, 12, 5)).unwrap();
        assert_eq!((v["ev"].as_str(), v["pipelines"].as_u64(), v["unwarmed"].as_u64()), (Some("warmup_check"), Some(1909), Some(12)));
        assert_eq!(v["read_back_owed"].as_u64(), Some(5));
    }

    /// A read-back mark holds for the executable's name on one adapter and driver, whatever folder or build it is.
    #[test]
    fn a_read_back_mark_holds_for_the_executables_name_on_one_driver() {
        use std::path::Path;
        let at = |exe: &str| read_back_host(b"adapter 1, driver 2", Path::new(exe));
        assert_eq!(at("D:/a/xsemu-core.exe"), at("C:/runners/app/xsemu-core.exe"), "another folder");
        assert_eq!(at("D:/a/xsemu-core.exe"), at("D:/a/XSEmu-Core.EXE"), "the name's case");
        assert_ne!(at("D:/a/xsemu-core.exe"), at("D:/a/xsemu-core-2.exe"), "another name");
        assert_ne!(at("D:/a/xsemu-core.exe"), read_back_host(b"adapter 1, driver 3", Path::new("D:/a/xsemu-core.exe")), "another driver");
    }

    /// A pipeline is settled under this executable's name once compiled, read back quickly, or with nothing to read
    /// back; a slow read-back, a cancel, or one waiting on another the same is tried again.
    #[cfg(windows)]
    #[test]
    fn a_pipeline_is_settled_unless_its_read_back_was_slow_or_never_ran() {
        use xsemu_gpu::xs::warm::Built;
        let settled = |o: Result<Option<Built>, String>| read_back_settled(&o);
        assert!(settled(Ok(Some(Built::ReadBack { ms: 49.0 }))));
        assert!(settled(Ok(Some(Built::ReadBack { ms: READ_BACK_KEPT_MS }))));
        assert!(!settled(Ok(Some(Built::ReadBack { ms: 790.0 + READ_BACK_KEPT_MS }))), "slow: the driver had none of it");
        assert!(settled(Ok(Some(Built::Compiled { ms: 9000.0, dxil: 1 }))), "compiled here, under this name");
        assert!(settled(Ok(Some(Built::Kept))));
        assert!(settled(Ok(Some(Built::RaysOff))));
        assert!(settled(Err("refused".into())));
        assert!(!settled(Ok(Some(Built::Cancelled))));
        assert!(!settled(Ok(None)), "the same as another, settled with it at the end");
    }

    /// The progress and last lines count the pipelines given to the driver to read back.
    #[test]
    fn the_lines_count_read_backs() {
        let counts = Counts::default();
        counts.read_back.store(7, Ordering::Relaxed);
        counts.done.store(7, Ordering::Relaxed);
        let p = value(&progress_line(BOUND, &counts, 10, 1.0, None, false));
        assert_eq!(p["read_back"].as_u64(), Some(7));
        let d = value(&done_line(&counts, 7, 1.0, false));
        assert_eq!((d["read_back"].as_u64(), d["built"].as_u64()), (Some(7), Some(7)));
    }

    #[test]
    fn a_cancel_line_or_the_end_of_input_cancels_and_other_lines_dont() {
        let cancel = AtomicBool::new(false);
        watch(std::io::Cursor::new("{\"cmd\":\"pause\"}\nnot json\n{\"cmd\":\"cancel\"}\n{\"cmd\":\"x\"}\n"), &cancel);
        assert!(cancel.load(Ordering::Relaxed));
        let cancel = AtomicBool::new(false);
        watch(std::io::Cursor::new(""), &cancel);
        assert!(cancel.load(Ordering::Relaxed), "the launcher gone counts as a cancel");
        assert!(!is_cancel("{\"cmd\":\"pause\"}") && is_cancel(" {\"cmd\": \"cancel\"} "));
    }
}
