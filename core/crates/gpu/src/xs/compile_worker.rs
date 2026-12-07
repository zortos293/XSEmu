//! Driver compiles in short-lived worker processes (`xsemu-core compile-worker`): the host's driver keeps what a compile
//! allocated for the life of its process, refused compiles above all, so a run that compiles in its own process grows
//! until the PC pages and every compile stalls. A run with workers on hands each pipeline its caches don't hold to a
//! worker of its own, the same program under the same name, which compiles it on its own device, keeps its compiled
//! form in the sandbox's pipeline cache, answers and exits. Its exit is a clean one, which is when the driver writes what
//! it compiled into its own cache, kept for each executable name; only then does the run have the driver read the
//! compiled form back (`CachedPSO`), which takes milliseconds. Read back before the worker's exit, the driver compiles
//! the pipeline again in the run.
//!
//! Jobs and answers are frames on the worker's stdin and stdout: a 4-byte little-endian length, then the frame. Plain
//! Rust but for the processes ([`compile`], [`serve`]).

use super::record::codec::{Reader, Writer};

/// A compile a worker does: a compute pipeline's DXIL and the key a refusal of it is kept under, or a graphics state as
/// the pipeline record writes it and its stages' DXIL by stage tag.
#[derive(Clone, Debug, PartialEq)]
pub enum Job {
    Compute { dxil: Vec<u8>, refusal: [u8; 16] },
    Graphics { g: Vec<u8>, stages: Vec<(u8, Vec<u8>)> },
}

/// A worker's answer to job `id`: `hr` 0 once the compiled form is kept, else the driver's or the worker's failure and
/// why, the most private bytes the worker has held: the compile's peak, with one job a worker, and the milliseconds the
/// job took in it.
#[derive(Clone, Debug, PartialEq)]
pub struct Answer {
    pub id: u64,
    pub hr: i32,
    pub why: String,
    pub peak: u64,
    pub ms: u64,
}

pub fn job_frame(id: u64, job: &Job) -> Vec<u8> {
    let mut w = Writer::default();
    w.u64(id);
    match job {
        Job::Compute { dxil, refusal } => {
            w.u8(0);
            w.0.extend_from_slice(refusal);
            w.bytes(dxil);
        }
        Job::Graphics { g, stages } => {
            w.u8(1);
            w.bytes(g);
            w.list(stages, |w, (tag, dxil)| {
                w.u8(*tag);
                w.bytes(dxil);
            });
        }
    }
    w.0
}

pub fn read_job(b: &[u8]) -> Option<(u64, Job)> {
    let mut r = Reader::new(b);
    let id = r.u64()?;
    let job = match r.u8()? {
        0 => Job::Compute { refusal: r.take(16)?.try_into().ok()?, dxil: r.bytes()?.to_vec() },
        1 => Job::Graphics { g: r.bytes()?.to_vec(), stages: r.list(5, |r| Some((r.u8()?, r.bytes()?.to_vec())))? },
        _ => return None,
    };
    r.done().then_some((id, job))
}

pub fn answer_frame(a: &Answer) -> Vec<u8> {
    let mut w = Writer::default();
    w.u64(a.id);
    w.u32(a.hr as u32);
    w.bytes(a.why.as_bytes());
    w.u64(a.peak);
    w.u64(a.ms);
    w.0
}

pub fn read_answer(b: &[u8]) -> Option<Answer> {
    let mut r = Reader::new(b);
    let a = Answer { id: r.u64()?, hr: r.u32()? as i32, why: String::from_utf8(r.bytes()?.to_vec()).ok()?, peak: r.u64()?, ms: r.u64()? };
    r.done().then_some(a)
}

/// The longest frame either side takes: past any pipeline's DXIL.
const MAX_FRAME: usize = 256 << 20;

/// Writes `frame` with its length.
pub fn write_frame(w: &mut impl std::io::Write, frame: &[u8]) -> std::io::Result<()> {
    w.write_all(&(frame.len() as u32).to_le_bytes())?;
    w.write_all(frame)?;
    w.flush()
}

/// The next frame, `None` at the end of the stream; a torn or oversized one is an error.
pub fn read_frame(r: &mut impl std::io::Read) -> std::io::Result<Option<Vec<u8>>> {
    let mut len = [0u8; 4];
    match r.read_exact(&mut len) {
        Ok(()) => {}
        Err(e) if e.kind() == std::io::ErrorKind::UnexpectedEof => return Ok(None),
        Err(e) => return Err(e),
    }
    let len = u32::from_le_bytes(len) as usize;
    if len > MAX_FRAME {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidData, format!("a frame of {len} bytes")));
    }
    let mut frame = vec![0; len];
    r.read_exact(&mut frame)?;
    Ok(Some(frame))
}

#[cfg(windows)]
pub use host::{compile, describe, enable, serve};

#[cfg(windows)]
mod host {
    use std::ffi::OsString;
    use std::io::{BufReader, BufWriter};
    use std::os::windows::io::AsRawHandle;
    use std::path::PathBuf;
    use std::process::{Child, Command, Stdio};
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::sync::{Arc, Mutex, OnceLock};
    use std::time::Instant;

    use windows::Win32::Foundation::{E_FAIL, E_INVALIDARG, HANDLE};
    use windows::Win32::Graphics::Direct3D12::ID3D12RootSignature;
    use windows::Win32::System::ProcessStatus::{GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS, PROCESS_MEMORY_COUNTERS_EX};
    use windows::Win32::System::Threading::GetCurrentProcess;

    use xsemu_telemetry::Owner;
    use xsemu_telemetry::alloc::owner_scope;
    use xsemu_telemetry::thread::{Role, spawn_with_stack};

    use super::{Answer, Job, answer_frame, job_frame, read_answer, read_frame, read_job, write_frame};
    use crate::device::Gpu;
    use crate::xs::compile;

    /// How the run starts its workers, the ones running, and what they did.
    struct Client {
        exe: PathBuf,
        args: Vec<OsString>,
        /// Each running worker's process handle, held by the job that started it until the worker has exited.
        running: Mutex<Vec<isize>>,
        started: AtomicU64,
        unclean: AtomicU64,
        highest: AtomicU64,
        ms_in_workers: AtomicU64,
        ms_in_jobs: AtomicU64,
    }

    static CLIENT: OnceLock<Client> = OnceLock::new();

    /// Hands this process's driver compiles to workers from now on: `exe compile-worker` with `args`. The ledger reads
    /// the running workers' private bytes as `gpu.compile_workers`.
    pub fn enable(exe: PathBuf, args: Vec<OsString>) {
        let client = Client {
            exe,
            args,
            running: Mutex::new(Vec::new()),
            started: AtomicU64::new(0),
            unclean: AtomicU64::new(0),
            highest: AtomicU64::new(0),
            ms_in_workers: AtomicU64::new(0),
            ms_in_jobs: AtomicU64::new(0),
        };
        if CLIENT.set(client).is_ok() {
            xsemu_telemetry::gpu::set_compile_workers(running_private);
        }
    }

    /// The private bytes of the workers running now.
    fn running_private() -> u64 {
        let Some(c) = CLIENT.get() else { return 0 };
        let running = c.running.lock().unwrap_or_else(|e| e.into_inner());
        running.iter().map(|&h| memory(HANDLE(h as *mut _)).0).sum()
    }

    /// A process's private bytes and the most it has held.
    fn memory(process: HANDLE) -> (u64, u64) {
        let mut c = PROCESS_MEMORY_COUNTERS_EX { cb: size_of::<PROCESS_MEMORY_COUNTERS_EX>() as u32, ..Default::default() };
        // SAFETY: a live process handle, and `c` sized as its `cb` says.
        let ok = unsafe { GetProcessMemoryInfo(process, (&raw mut c).cast::<PROCESS_MEMORY_COUNTERS>(), c.cb) };
        if ok.is_ok() { (c.PrivateUsage as u64, c.PeakPagefileUsage as u64) } else { (0, 0) }
    }

    /// The stop notes' line: `None` with workers off.
    pub fn describe() -> Option<String> {
        let c = CLIENT.get()?;
        let started = c.started.load(Ordering::Relaxed);
        let (workers, jobs) = (c.ms_in_workers.load(Ordering::Relaxed), c.ms_in_jobs.load(Ordering::Relaxed));
        Some(format!(
            "{started} started, one job each, {:.1} s in them, {:.1} s of it in their jobs ({:.0} ms a worker besides its job), {} not exiting cleanly; the most one held {} MB",
            workers as f64 / 1000.0,
            jobs as f64 / 1000.0,
            workers.saturating_sub(jobs) as f64 / started.max(1) as f64,
            c.unclean.load(Ordering::Relaxed),
            c.highest.load(Ordering::Relaxed) >> 20
        ))
    }

    /// `job` compiled in a worker of its own: `None` with workers off, or when none starts (the caller compiles
    /// itself); else the worker's answer once it has exited, `Ok` once the compiled form is kept in the pipeline cache. A
    /// worker that ends without answering is tried once more.
    pub fn compile(job: impl FnOnce() -> Job) -> Option<Result<(), i32>> {
        let client = CLIENT.get()?;
        let frame = job_frame(0, &job());
        for attempt in 0..2 {
            let started = Instant::now();
            let mut child = client.start().inspect_err(|e| eprintln!("xsemu-core: compile worker: can't start one: {e}")).ok()?;
            let handle = child.as_raw_handle() as isize;
            client.running.lock().unwrap_or_else(|e| e.into_inner()).push(handle);
            let answer = ask(&mut child, &frame);
            let exit = child.wait();
            client.running.lock().unwrap_or_else(|e| e.into_inner()).retain(|&h| h != handle);
            let ms = started.elapsed().as_millis() as u64;
            client.ms_in_workers.fetch_add(ms, Ordering::Relaxed);
            if !matches!(&exit, Ok(s) if s.success()) {
                client.unclean.fetch_add(1, Ordering::Relaxed);
                eprintln!("xsemu-core: compile worker: exited {}", exit.map_or_else(|e| e.to_string(), |s| s.to_string()));
            }
            match answer {
                Some(a) => {
                    client.highest.fetch_max(a.peak, Ordering::Relaxed);
                    client.ms_in_jobs.fetch_add(a.ms, Ordering::Relaxed);
                    let slow = crate::xs::pipeline_stats::slow_compile_ms();
                    if slow != 0 && ms >= slow {
                        eprintln!("xsemu-core: compile worker: {ms} ms, {} ms of it in its job, {} MB at its peak", a.ms, a.peak >> 20);
                    }
                    if a.hr != 0 && !a.why.is_empty() {
                        eprintln!("xsemu-core: compile worker: {}", a.why);
                    }
                    return Some(if a.hr == 0 { Ok(()) } else { Err(a.hr) });
                }
                None if attempt == 0 => continue,
                None => return Some(Err(E_FAIL.0)),
            }
        }
        None
    }

    /// Hands `child` its one job, closes its input, which ends it once the job is done, and reads its answer.
    fn ask(child: &mut Child, frame: &[u8]) -> Option<Answer> {
        let mut stdin = BufWriter::new(child.stdin.take()?);
        write_frame(&mut stdin, frame).ok()?;
        drop(stdin);
        let mut out = BufReader::new(child.stdout.take()?);
        read_frame(&mut out).ok()?.and_then(|f| read_answer(&f))
    }

    impl Client {
        fn start(&self) -> std::io::Result<Child> {
            use std::os::windows::process::CommandExt;
            const CREATE_NO_WINDOW: u32 = 0x0800_0000;
            const BELOW_NORMAL_PRIORITY_CLASS: u32 = 0x0000_4000;
            let child = Command::new(&self.exe)
                .arg("compile-worker")
                .args(&self.args)
                .stdin(Stdio::piped())
                .stdout(Stdio::piped())
                .stderr(Stdio::inherit())
                .creation_flags(CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS)
                .spawn()?;
            self.started.fetch_add(1, Ordering::Relaxed);
            Ok(child)
        }
    }

    /// The worker: compiles each job on `gpu`, one at a time on a thread of compile stack, and answers it with the most
    /// private bytes it has held. It returns when its input ends: a clean exit, which is when the driver keeps what it
    /// compiled.
    pub fn serve(gpu: Arc<Gpu>) -> i32 {
        let _scope = owner_scope(Owner::GpuObjects);
        let roots = match crate::xs::pipeline::roots_on(&gpu.device) {
            Ok(r) => Arc::new(r),
            Err(e) => {
                eprintln!("xsemu-core: compile worker: the root signatures: {e}");
                return 1;
            }
        };
        let mut out = BufWriter::new(std::io::stdout());
        let mut input = BufReader::new(std::io::stdin());
        loop {
            let frame = match read_frame(&mut input) {
                Ok(Some(f)) => f,
                Ok(None) => return 0,
                Err(e) => {
                    eprintln!("xsemu-core: compile worker: its input: {e}");
                    return 1;
                }
            };
            let id = u64::from_le_bytes(frame.get(..8).and_then(|b| b.try_into().ok()).unwrap_or_default());
            let (gpu, roots) = (gpu.clone(), roots.clone());
            let started = Instant::now();
            let outcome = spawn_with_stack("compile-worker-job", Role::ShaderCompile, Some(compile::stack_bytes()), move || {
                let _scope = owner_scope(Owner::GpuObjects);
                match read_job(&frame) {
                    Some((_, job)) => build(&gpu, &roots, &job),
                    None => Err((E_INVALIDARG.0, "a job that doesn't read".to_string())),
                }
            })
            .map_err(|e| (E_FAIL.0, format!("a job's thread: {e}")))
            .and_then(|j| j.join().unwrap_or_else(|_| Err((E_FAIL.0, "the job panicked".to_string()))));
            // SAFETY: this process's own pseudo-handle.
            let peak = memory(unsafe { GetCurrentProcess() }).1;
            let ms = started.elapsed().as_millis() as u64;
            let (hr, why) = outcome.err().unwrap_or((0, String::new()));
            if write_frame(&mut out, &answer_frame(&Answer { id, hr, why, peak, ms })).is_err() {
                return 1;
            }
        }
    }

    fn build(gpu: &Gpu, roots: &(ID3D12RootSignature, ID3D12RootSignature), job: &Job) -> Result<(), (i32, String)> {
        crate::xs::pipeline::compile_job(&gpu.device, roots, job)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn jobs_and_answers_read_back_as_written() {
        let jobs = [
            Job::Compute { dxil: vec![1, 2, 3], refusal: [7; 16] },
            Job::Graphics { g: vec![9; 40], stages: vec![(0, vec![4; 10]), (1, vec![5; 3])] },
        ];
        for (id, job) in jobs.iter().enumerate() {
            assert_eq!(read_job(&job_frame(id as u64, job)), Some((id as u64, job.clone())));
        }
        let a = Answer { id: 3, hr: 0x8007_000Eu32 as i32, why: "refused".into(), peak: 5 << 30, ms: 41_000 };
        assert_eq!(read_answer(&answer_frame(&a)), Some(a.clone()));
        let mut torn = job_frame(1, &jobs[1]);
        torn.pop();
        assert_eq!(read_job(&torn), None);
        torn = answer_frame(&a);
        torn.push(0);
        assert_eq!(read_answer(&torn), None, "a byte past the answer");
    }

    #[test]
    fn frames_read_back_until_the_stream_ends() {
        let mut stream = Vec::new();
        write_frame(&mut stream, b"one").unwrap();
        write_frame(&mut stream, b"").unwrap();
        let mut r = std::io::Cursor::new(stream.clone());
        assert_eq!(read_frame(&mut r).unwrap().as_deref(), Some(&b"one"[..]));
        assert_eq!(read_frame(&mut r).unwrap().as_deref(), Some(&b""[..]));
        assert_eq!(read_frame(&mut r).unwrap(), None);
        stream.truncate(5);
        let mut r = std::io::Cursor::new(stream);
        assert!(read_frame(&mut r).is_err(), "a torn frame");
        let mut r = std::io::Cursor::new(u32::MAX.to_le_bytes().to_vec());
        assert!(read_frame(&mut r).is_err(), "past the longest frame");
    }
}
