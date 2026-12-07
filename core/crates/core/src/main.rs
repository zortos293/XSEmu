//! xsemu-core.exe. `run` runs the title the game folder's package starts, inside the launcher's
//! window when given `--host-hwnd`, or the harness in its place when the folder has no package;
//! `harness` opens the harness in a window of its own.

#[cfg(windows)]
mod app;
mod cli;
#[cfg(any(windows, test))]
mod grab;
mod inspect;
#[cfg(any(windows, test))]
mod keys;
#[cfg(any(windows, test))]
mod panel;
mod shaders;
#[cfg(windows)]
mod title;
#[cfg(any(windows, test))]
mod warmup;

use std::process::ExitCode;

use cli::Command;
use xsemu_settings::{Apply, Def, Kind};

#[global_allocator]
static ALLOC: xsemu_telemetry::alloc::TaggedAlloc<std::alloc::System> = xsemu_telemetry::alloc::TaggedAlloc::new(std::alloc::System);

pub const SETTINGS: &[Def] = &[
    Def {
        id: "console.profile",
        group: "System",
        label: "Console",
        help: "The console the title is told it runs on. series_s: 7,998 MiB of title memory, 7,904 of it GPU-optimal, or 8,572 MiB when the title's config asks for Advanced. series_x: 10,208 MiB, all GPU-optimal, or 13,312 MiB with Advanced. It sets the memory budget and what the memory-status calls report, the OEM console mode the title reads its model from, and the adapter's name. The GPU stays the Series S's either way: its clock and hardware version.",
        kind: Kind::Choice { options: xsemu_memory::profile::Profile::OPTIONS, default: 0 },
        apply: Apply::Restart,
    },
    Def {
        id: "window.maximized",
        group: "Window",
        label: "Start maximized",
        help: "Makes the Core's own window maximized when it opens (a run without the launcher). Inside the launcher's view it has no effect.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "telemetry.sample_hz",
        group: "Telemetry",
        label: "Samples per second",
        help: "How often CPU, threads, memory and the GPU are sampled.",
        kind: Kind::Int { min: 1, max: 20, default: 4, unit: "Hz" },
        apply: Apply::Live,
    },
    Def {
        id: "telemetry.busy_cores",
        group: "Telemetry",
        label: "Busy cores by thread kind",
        help: "Counts, at each sample, the cores the title's threads, the shader compiles, the Core's other threads and the rest keep busy, and writes their mean, 95th percentile and most to the log when the run stops: what gpu.compile_threads must leave room for.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "telemetry.memory_sites",
        group: "Telemetry",
        label: "Memory by call site",
        help: "Counts the memory each place in the Core's code charged (every owner scope and charge, with its owner), and writes the 24 holding the most beside the memory books at each grab and when the run stops. A diagnostic: each owner scope and heap block costs a little more while it's on.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "telemetry.memory_spans",
        group: "Telemetry",
        label: "Memory in the Core's ranges",
        help: "Walks every range the Core holds private memory in (xmem's reservations and pools, its regions, the D3D12 buffers it maps) for its committed private bytes, and writes them per owner, with the five ranges holding the most, beside the memory books at each grab and when the run stops: where the books' unnamed RAM sits. A diagnostic: each walk queries every view in the ranges.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "warmup.restart_mb",
        group: "Warm-up",
        label: "New process every",
        help: "Warm-up builds in processes of its own, starting the next where the last stopped each time the host's heaps grow this much past what they were once that process had settled: the driver keeps memory for every pipeline it refuses for lack of it, for the life of the process. 0 builds in one process.",
        kind: Kind::Int { min: 0, max: 65536, default: 4096, unit: "MB" },
        apply: Apply::Restart,
    },
    Def {
        id: "telemetry.grab",
        group: "Telemetry",
        label: "Frame grabs",
        help: "Writes PNGs of the window as presented, overlay included, when the run stops and at a crash, into the sandbox's xsemu-grabs (--grab names another of its folders).",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
];

/// Every module's settings, in the order the overlay lists them.
pub fn all_settings() -> Vec<Def> {
    let mut defs = Vec::new();
    #[cfg(windows)]
    defs.extend_from_slice(xsemu_gpu::SETTINGS);
    defs.extend_from_slice(xsemu_audio::output::SETTINGS);
    defs.extend_from_slice(xsemu_harness::SETTINGS);
    defs.extend_from_slice(xsemu_input::SETTINGS);
    defs.extend_from_slice(xsemu_kernel::SETTINGS);
    defs.extend_from_slice(xsemu_overlay::SETTINGS);
    defs.extend_from_slice(xsemu_storage::SETTINGS);
    defs.extend_from_slice(SETTINGS);
    defs
}

/// Everything the Core answers for a title's imports: the kernel's functions, the console's texture
/// layout library (`xg_xs`) and, on Windows, the console's D3D12 (`d3d12_xs`: its entry points and
/// interface IIDs), GameInput and DirectStorage.
pub fn title_exports() -> xsemu_kernel::Exports {
    #[allow(unused_mut)]
    let mut all = xsemu_kernel::core_exports();
    #[cfg(windows)]
    {
        let xs = xsemu_gpu::xs::exports();
        let xs: Vec<_> = xs.iter().map(|e| xsemu_kernel::Export { family: e.module, name: e.name, address: e.address }).collect();
        all.extend(&xs);
    }
    let xg: Vec<_> =
        xsemu_gpu::xg::exports().iter().map(|e| xsemu_kernel::Export { family: e.module, name: e.name, address: e.address }).collect();
    all.extend(&xg);
    let input: Vec<_> =
        xsemu_input::exports().iter().map(|e| xsemu_kernel::Export { family: e.module, name: e.name, address: e.address }).collect();
    all.extend(&input);
    let storage: Vec<_> =
        xsemu_storage::exports().iter().map(|e| xsemu_kernel::Export { family: e.module, name: e.name, address: e.address }).collect();
    all.extend(&storage);
    let audio: Vec<_> =
        xsemu_audio::exports().iter().map(|e| xsemu_kernel::Export { family: e.module, name: e.name, address: e.address }).collect();
    all.extend(&audio);
    all
}

fn main() -> ExitCode {
    #[cfg(windows)]
    xsemu_shell::crash::no_crash_ui();
    let args: Vec<String> = std::env::args().skip(1).collect();
    match cli::parse(&args) {
        Ok(Command::Version) => {
            println!("{}", cli::version_line());
            ExitCode::SUCCESS
        }
        Ok(Command::Help) => {
            print!("{}", cli::HELP);
            ExitCode::SUCCESS
        }
        Ok(Command::WarmUp(opts)) => warm_up(&opts),
        Ok(Command::CompileWorker(opts)) => compile_worker(&opts),
        Ok(Command::Run(opts)) => run(opts),
        Ok(Command::Inspect { path, map }) => match inspect::run(&path, map) {
            Ok(report) => {
                print!("{report}");
                ExitCode::SUCCESS
            }
            Err(e) => {
                eprintln!("xsemu-core: {e}");
                ExitCode::FAILURE
            }
        },
        Ok(Command::Shaders { paths }) => match shaders::run(&paths) {
            Ok(report) => {
                print!("{report}");
                ExitCode::SUCCESS
            }
            Err(e) => {
                eprintln!("xsemu-core: {e}");
                ExitCode::FAILURE
            }
        },
        Err(e) => {
            eprintln!("xsemu-core: {e}\n\n{}", cli::HELP);
            ExitCode::from(2)
        }
    }
}

#[cfg(windows)]
fn warm_up(opts: &cli::WarmUpOptions) -> ExitCode {
    warmup::run(opts)
}

#[cfg(not(windows))]
fn warm_up(opts: &cli::WarmUpOptions) -> ExitCode {
    if opts.progress_json {
        println!(r#"{{"ev":"warmup_start","total":0,"full":{},"threads":0}}"#, opts.full);
        println!(
            r#"{{"ev":"warmup_done","built":0,"failed":0,"left":0,"too_big":0,"took_s":0.0,"complete":true,"cancelled":false,"code":0}}"#
        );
    } else {
        eprintln!("xsemu-core: the warm-up builds on Windows only.");
    }
    ExitCode::SUCCESS
}

/// A run's compile worker ([`xsemu_gpu::xs::compile_worker`]): it returns from `main` once its input ends, so the
/// driver keeps what it compiled.
#[cfg(windows)]
fn compile_worker(opts: &cli::WorkerOptions) -> ExitCode {
    let gpu = match xsemu_gpu::device::Gpu::new(opts.warp) {
        Ok(g) => g,
        Err(e) => {
            eprintln!("xsemu-core: compile worker: the GPU: {e}");
            return ExitCode::FAILURE;
        }
    };
    let folder = std::path::absolute(opts.sandbox.join("xsemu-pipeline-cache"));
    if let Err(e) = folder.and_then(|f| xsemu_gpu::xs::pipeline_cache::set_folder(Some(f), &gpu.driver_identity())) {
        eprintln!("xsemu-core: compile worker: the pipeline cache: {e}");
        return ExitCode::FAILURE;
    }
    if opts.stack_mb > 0 {
        xsemu_gpu::xs::compile::set_stack_mb(opts.stack_mb);
    }
    match xsemu_gpu::xs::compile_worker::serve(gpu) {
        0 => ExitCode::SUCCESS,
        _ => ExitCode::FAILURE,
    }
}

#[cfg(not(windows))]
fn compile_worker(_opts: &cli::WorkerOptions) -> ExitCode {
    eprintln!("xsemu-core: compile workers run on Windows only.");
    ExitCode::from(2)
}

#[cfg(windows)]
fn run(opts: cli::RunOptions) -> ExitCode {
    let reserved = opts.game.as_deref().map(title::reserve_early).transpose().map(Option::flatten);
    app::run(opts, reserved)
}

#[cfg(not(windows))]
fn run(_opts: cli::RunOptions) -> ExitCode {
    eprintln!("xsemu-core runs on Windows only.");
    ExitCode::from(2)
}

#[cfg(test)]
mod tests {
    #[test]
    fn every_setting_has_a_unique_id_and_a_valid_default() {
        let store = xsemu_settings::Store::new(super::all_settings()).unwrap();
        assert!(store.key::<bool>("gpu.raytracing").is_ok() || cfg!(not(windows)));
        assert!(store.key::<i64>("telemetry.sample_hz").is_ok());
        assert!(store.key::<f64>("overlay.scale").is_ok());
    }

    #[test]
    #[cfg(windows)]
    fn a_title_binds_d3d12_xs_to_the_core() {
        use xsemu_kernel::Name;
        let exports = super::title_exports();
        assert!(exports.find("d3d12_xs.dll", Name::Name("D3D12XboxCreateDevice")).is_some());
        assert!(exports.find("D3D12_XS", Name::Name("D3D12ConfigureVirtualMemoryX")).is_some());
        assert!(exports.find("d3d12_xs.dll", Name::Name("IID_ID3D12Device")).is_some(), "interface IIDs, as data");
        assert!(exports.find("kernel32.dll", Name::Name("LoadLibraryW")).is_some(), "with the kernel's own");
        #[cfg(windows)]
        assert!(exports.find("GameInput.dll", Name::Ordinal(1)).is_some(), "GameInputCreate, by ordinal");
    }

    #[test]
    fn a_title_binds_xg_xs_to_the_core_on_every_host() {
        use xsemu_kernel::Name;
        let exports = super::title_exports();
        assert!(exports.find("xg_xs.dll", Name::Name("XGCreateTextureComputer")).is_some());
        assert!(exports.find("XG_XS", Name::Name("XGSuggestSwizzleMode")).is_some());
    }
}
