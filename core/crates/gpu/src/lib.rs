//! D3D12.X to D3D12 (docs/core/ARCHITECTURE.md, section 6).
//!
//! Phase 1 holds the host side the overlay and harness need: the adapter and device
//! ([`device`]), the swap chain, frame slots and GPU timestamps ([`present`]), and the GPU
//! settings. The console's d3d12 is [`xs`], the console GPU's descriptors and formats are
//! [`formats`], and the console's `xg_xs` layout library [`xg`]; packets and ray tracing come later (`src/packets/`, `src/rt/`).

#[cfg(windows)]
pub mod blit;
pub mod cpu_times;
#[cfg(windows)]
pub mod d3d;
#[cfg(windows)]
pub mod debug_layer;
#[cfg(windows)]
pub mod device;
#[cfg(windows)]
pub mod dispatch;
pub mod formats;
#[cfg(windows)]
pub mod present;
#[cfg(windows)]
pub mod removed;
#[cfg(windows)]
pub mod shader;
pub mod xg;
pub mod xs;

use xsemu_settings::{Apply, Def, Kind};

/// `gpu.section_window`'s choices, and their sizes in bytes.
pub const SECTION_WINDOWS: &[&str] = &["16mib", "2mib", "64kib"];
pub const SECTION_WINDOW_BYTES: [u64; 3] = [16 << 20, 2 << 20, 64 << 10];
/// `gpu.section_window`'s default: a window is the buffer's own bytes, rounded out to 64 KiB.
pub const SECTION_WINDOW_DEFAULT: usize = 2;

pub const SETTINGS: &[Def] = &[
    Def {
        id: "gpu.frame_diag_at",
        group: "GPU",
        label: "Frame diagnosis at",
        help: "Diagnostics (0, off, by default): the first frame presented this many seconds into the run is logged call by call (ran, skipped while compiling, skipped with ray tracing off, dropped), and every texture it moves out of a write state and its presented planes are read back, into xsemu-frame-diag in the sandbox.",
        kind: Kind::Int { min: 0, max: 7200, default: 0, unit: "s" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_every",
        group: "GPU",
        label: "Frame diagnosis every",
        help: "Diagnostics: seconds between the frames gpu.frame_diag_at diagnoses.",
        kind: Kind::Int { min: 1, max: 3600, default: 60, unit: "s" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_count",
        group: "GPU",
        label: "Frames diagnosed",
        help: "Diagnostics: how many frames gpu.frame_diag_at diagnoses.",
        kind: Kind::Int { min: 1, max: 16, default: 3, unit: "" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_min_size",
        group: "GPU",
        label: "Frame diagnosis smallest texture",
        help: "Diagnostics: textures whose width and height are both under this many texels aren't read back by gpu.frame_diag_at, so its copies go to the frame's large targets; the presented planes always are.",
        kind: Kind::Int { min: 0, max: 16384, default: 0, unit: "texels" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_buffers_of",
        group: "GPU",
        label: "Frame diagnosis buffers of",
        help: "Diagnostics (0, off, by default): in each frame gpu.frame_diag_at diagnoses, every draw or dispatch running a program whose id starts with these 32 bits (the first 8 hex digits frame.txt shows) has the first gpu.frame_diag_buffer_bytes of each buffer it binds read back right after it.",
        kind: Kind::Int { min: 0, max: 0xFFFF_FFFF, default: 0, unit: "" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_buffers_also",
        group: "GPU",
        label: "Frame diagnosis buffers also of",
        help: "Diagnostics (0, off, by default): a second program, as gpu.frame_diag_buffers_of, whose calls' buffers are read back too.",
        kind: Kind::Int { min: 0, max: 0xFFFF_FFFF, default: 0, unit: "" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_buffer_bytes",
        group: "GPU",
        label: "Frame diagnosis buffer bytes",
        help: "Diagnostics: how many bytes of each buffer gpu.frame_diag_buffers_of reads back, at most the buffer's own size.",
        kind: Kind::Int { min: 16, max: 4096, default: 256, unit: "bytes" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_watch_at",
        group: "GPU",
        label: "Frame diagnosis watched address",
        help: "Diagnostics (0, off, by default): in each frame gpu.frame_diag_at diagnoses, gpu.frame_diag_watch_bytes of title memory at this address are read on the CPU at each ExecuteCommandLists.",
        kind: Kind::Int { min: 0, max: 1 << 47, default: 0, unit: "" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.frame_diag_watch_bytes",
        group: "GPU",
        label: "Frame diagnosis watched bytes",
        help: "Diagnostics: how many bytes gpu.frame_diag_watch_at reads.",
        kind: Kind::Int { min: 4, max: 4096, default: 128, unit: "bytes" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.raytracing",
        group: "GPU",
        label: "Ray tracing",
        help: "Off: the title is told there's no ray tracing, builds are dropped (the acceleration-structure builder's compute pipelines with them), and traversal finds an empty structure: under gpu.ray_misses programs that trace rays run with every ray missing, else their draws and dispatches are dropped too.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.ray_misses",
        group: "GPU",
        label: "Rays miss with ray tracing off",
        help: "With gpu.raytracing off, run each draw and dispatch whose programs trace rays with every ray missing, as the translator lowers their intersections, so their other work (counters, queues, clears the frame relies on) still happens. Off drops those draws and dispatches.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.log_failures",
        group: "GPU",
        label: "Log GPU failures",
        help: "Log every failing result a d3d12_xs or xg_xs function or method returns to the title, with the method and its inputs, once per method and result (a pipeline's once per reason).",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.activity",
        group: "GPU",
        label: "Log GPU activity",
        help: "Diagnostics: every 10 seconds, log how many presents, frame events, frame intervals, submits, fence signals and waits, draws and dispatches the title made since the last line, what filling placed textures from title memory cost, write tracking's pages and faults, and the host queues' load.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.time_calls",
        group: "GPU",
        label: "Time draws and dispatches",
        help: "Diagnostics: bracket each draw and dispatch with two GPU timestamps and, with gpu.activity on, log every 10 seconds the programs whose calls took the most GPU time. Costs two timestamps a call.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.cpu_times",
        group: "GPU",
        label: "Time D3D12.X calls on the CPU",
        help: "Diagnostics: time each D3D12.X call the title's threads make into the Core (draws, dispatches, ExecuteIndirect, pipeline and root argument sets, barriers, copies, clears, ExecuteCommandLists, page remaps, presents) and, with gpu.activity on, log every 10 seconds each kind's calls, time, time a call and longest call. Costs two clock reads a call.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.slow_compiles",
        group: "GPU",
        label: "Log slow pipeline compiles",
        help: "Diagnostics: log each driver compile of a pipeline that takes at least this many seconds, with its programs as gpu.time_calls names them, each one's DXIL size and VGPRs, and the buffer words it was built for. 0 is off.",
        kind: Kind::Int { min: 0, max: 3600, default: 0, unit: "s" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.probe",
        group: "GPU",
        label: "Watch one dword of title memory",
        help: "Diagnostics: read one dword of title memory back after every draw, dispatch, copy, UAV clear, query resolve and immediate write, on every queue, and with gpu.activity on log every 10 seconds how often it went up and down and after which calls. 0 is off, 1 follows the arguments of the indirect dispatch that took the most GPU time (with gpu.time_calls), anything else is the dword's title GPU address. Costs a global barrier and a copy a call.",
        kind: Kind::Int { min: 0, max: 1 << 47, default: 0, unit: "" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.indirect_budget",
        group: "GPU",
        label: "Indirect dispatch budget",
        help: "Threads one command list may run through indirect dispatches. Before each indirect dispatch a small pass of the Core's own checks every record in a copy of the title's arguments: a record of all ones or more than 2^20 groups runs empty, a dimension past 65535 is cut to it, and a record past what is left of the list's budget runs empty. Every record it changes is logged with the program and its group counts, so a runaway work queue turns into empty dispatches and log lines instead of seconds of GPU work a frame. 0 is off. Costs a copy of the arguments and a one-thread pass an indirect dispatch.",
        kind: Kind::Int { min: 0, max: 1 << 32, default: 1 << 27, unit: "threads" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.binds_diag",
        group: "GPU",
        label: "Log dispatches reaching a buffer",
        help: "Diagnostics: log each dispatch whose root arguments reach a watched buffer (a root address in it, or a V# over it in the first 2 KiB at an address its tables, root addresses or root constants name), with its programs and whether it ran or was dropped and why; each program and outcome the first time and each time its count doubles. 0 is off; below 2^32 it is the first 32 bits of a program id (as gpu.time_calls shows it), whose calls' buffers are then watched; anything else is the buffer's title GPU address. Costs a scan of title memory a dispatch.",
        kind: Kind::Int { min: 0, max: 1 << 47, default: 0, unit: "" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.capture_shaders",
        group: "GPU",
        label: "Capture shaders",
        help: "Diagnostics: write each distinct shader container the title hands to pipeline creation, and each distinct serialized pipeline it deserializes, to xsemu-captured-shaders in the run's sandbox, for xsemu-core shaders to count.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.shader_cache",
        group: "GPU",
        label: "Translation cache",
        help: "Keep each program's translation in xsemu-shader-cache and each compiled pipeline in xsemu-pipeline-cache in the run's sandbox, so the next launch reads them back instead of translating and compiling again, and record each pipeline the run builds in the title's record in xsemu-pipeline-record, which xsemu-core warm-up builds from before the next launch.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.async_pipelines",
        group: "GPU",
        label: "Compile pipelines in the background",
        help: "Hand the title each pipeline at once and compile it on background threads; the first draw or dispatch that uses it waits for it, or is skipped under gpu.skip_compiling. Off compiles each in its creation call.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.section_window",
        group: "GPU",
        label: "Title memory window",
        help: "How much of a section of the title's memory is opened as one GPU heap around a buffer placed on it: the buffer's bytes rounded out to this grid. Opening a heap commits and pins every page of it, so a smaller window keeps the title's memory nearer to what it uses, at the cost of more heaps.",
        kind: Kind::Choice { options: SECTION_WINDOWS, default: SECTION_WINDOW_DEFAULT as u32 },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.lazy_pipelines",
        group: "GPU",
        label: "Build pipelines when first used",
        help: "A pipeline is translated and compiled the first time a draw or dispatch binds it, not when the title creates it: titles create thousands they never draw with. The first draw with it is skipped under gpu.skip_compiling and gpu.async_pipelines; with async pipelines off it waits for the build. A program the translator refuses no longer fails the creation call: each draw with it is dropped, and the refusal is logged and counted at its first bind. Off builds each in its creation call.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.specialize_buffers",
        group: "GPU",
        label: "Build pipelines for the buffers bound",
        help: "With lazy pipelines, a pipeline is built for the formats and range modes of the buffers its first draws bind (each V#'s word 3, read where the program loads it), so the driver compiles only that shape's decode instead of every format's. Another shape gets its own build, up to 4 a pipeline; past them, the build that decodes each buffer as it runs. Off builds each pipeline once, for any buffer.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.specialize_volatile",
        group: "GPU",
        label: "Build pipelines for buffers in volatile tables",
        help: "With gpu.specialize_buffers, a bind reads each V#'s word 3 from a volatile descriptor table too (root signature version 1.0, or a range marked DESCRIPTORS_VOLATILE), where the title may still change it until the list runs. The program checks each such word as it runs and reaches nothing through a V# that changed since its build, and each submit reads the words again: when one changed, gpu.log_failures says so and its pipeline reads volatile V#s as it runs from then on. Off reads only static tables at a bind.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.analysis_lane",
        group: "GPU",
        label: "Find what a bind reads on its own thread",
        help: "A pipeline's first bind waits for its programs to be read for where their V#s are loaded (with gpu.specialize_buffers) and for its build to be translated before its driver compile can start. On, both run on threads of their own (gpu.analysis_threads), so neither waits behind a driver compile: each bind has its translation within moments and its driver compile queues on the compile threads. Off, they queue on the compile threads with the driver compiles.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.analysis_threads",
        group: "GPU",
        label: "Bind analysis threads",
        help: "How many threads read a first bind's programs for where they load their V#s, and translate its builds, under gpu.analysis_lane. 0 is the PC's hardware threads less 4, as for gpu.compile_threads. Both are short CPU work at below normal priority, so a burst of new pipelines is read and translated in parallel and the threads sit idle otherwise.",
        kind: Kind::Int { min: 0, max: 64, default: 0, unit: "threads" },
        apply: Apply::Live,
    },
    Def {
        id: "gpu.wait_small_dispatches",
        group: "GPU",
        label: "Small dispatches wait for their pipeline",
        help: "With gpu.skip_compiling on, a dispatch of a compute program of at most this many dwords of console code waits for its pipeline, whose compile then goes first, instead of being skipped. A title's small compute passes clear, reset and count; one skipped while it queues behind the frame's other compiles leaves what it should have reset growing frame after frame. 0 skips them too.",
        kind: Kind::Int { min: 0, max: 1 << 20, default: 512, unit: "dwords" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.wait_limit_ms",
        group: "GPU",
        label: "Longest wait for a pipeline",
        help: "With gpu.skip_compiling on, how long a draw or dispatch that waits for its pipeline (gpu.wait_small_dispatches, or a draw into a presented plane) waits for each step of it before it is skipped like the rest. A pipeline a wait gave up on is skipped while it compiles, its compile still first, so a driver compile stuck behind large ones can't hold the title's thread. 0 waits as long as it takes.",
        kind: Kind::Int { min: 0, max: 60_000, default: 100, unit: "ms" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.wait_budget_ms",
        group: "GPU",
        label: "Pipeline waits a frame",
        help: "With gpu.wait_limit_ms set, how long the draws and dispatches that wait for their pipeline (small dispatches, draws into a presented plane, passes that feed it) may wait in all between two presents. Once a frame's budget is spent the rest are skipped like any other, their compiles still first, so a burst of new pipelines fills in over a few frames without stalling the title. 0 for no budget.",
        kind: Kind::Int { min: 0, max: 1000, default: 8, unit: "ms" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.wait_feeding_passes",
        group: "GPU",
        label: "Passes that make the shown frame wait for their pipeline",
        help: "With gpu.skip_compiling on, a draw whose render target the title presents, or that makes a texture such a pass reads, and a dispatch that binds one, waits for its pipeline (up to gpu.wait_limit_ms), its compile first, instead of being skipped. What feeds the present is found backwards a frame at a time from the presented planes, up to 8 passes back and 256 textures besides the newest 64 planes (past 256, a new mark replaces one unreached for 120 presents, else one further back), each logged once. A pass's textures are read by the bind's analysis, so this needs gpu.specialize_buffers (on by default). Off, only draws into a presented plane wait.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.skip_compiling",
        group: "GPU",
        label: "Skip draws while pipelines compile",
        help: "A draw or dispatch whose pipeline's background compile is still running is skipped and counted, so a slow driver compile never stops the title's frames. Off, it waits for the compile.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.queued_remaps",
        group: "GPU",
        label: "Page remaps return once queued",
        help: "A queue's CopyPageMappingsX, CopyPageMappingsBatchX and ClearPageMappingsX return once their records are checked and queued, and are applied when the queue reaches them, its later signals and presents waiting for them; a refusal is logged then. Off, the call returns once the pages are remapped.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.fill_plans",
        group: "GPU",
        label: "Plan texture fills from shared layouts",
        help: "A texture filled from title memory is planned from its description's layout (its console surface and each subresource's footprint), made at its first fill and shared by the textures with the same description, instead of laid out again at every fill.",
        kind: Kind::Bool { default: true },
        apply: Apply::Live,
    },
    Def {
        id: "gpu.untile_on_gpu",
        group: "GPU",
        label: "Untile textures on the GPU",
        help: "A texture filled from title memory is untiled by a compute program reading the title's bytes in place, where one host heap holds them all and it is a 2D colour texture, instead of read and untiled on the title's thread. Volumes and the rest stay on the CPU.",
        kind: Kind::Bool { default: true },
        apply: Apply::Live,
    },
    Def {
        id: "gpu.untile_verify",
        group: "GPU",
        label: "Check GPU untiles",
        help: "Diagnostics: one in every this many textures the GPU untiles is read back and compared with the CPU untile of the same bytes, counted in gpu.activity, the first few that differ logged with their format, size and subresource. 0 checks none.",
        kind: Kind::Int { min: 0, max: 4096, default: 0, unit: "textures" },
        apply: Apply::Live,
    },
    Def {
        id: "gpu.untile_pool_windows",
        group: "GPU",
        label: "Untile pooled textures on the GPU",
        help: "With gpu.untile_on_gpu, a texture whose pages are a page pool's mapped out of order is untiled on the GPU through a page table over windows of the pool: one over the whole pool, or 2 MiB windows opened as its pages are used where a whole window would commit more than 16 MiB the title hasn't. Off, such textures are untiled on the CPU.",
        kind: Kind::Bool { default: true },
        apply: Apply::Live,
    },
    Def {
        id: "gpu.spill_user_data",
        group: "GPU",
        label: "Spill compute user data past 16 registers",
        help: "A compute program whose root layout reaches past the stage's 16 user registers gets the dwords from 16 on in a table of the list's allocator, its address in SGPRs 0 and 1, as the console's driver spills them. Off, such a dispatch is dropped and counted.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.compile_threads",
        group: "GPU",
        label: "Pipeline compile threads",
        help: "How many threads translate and compile pipelines in the background, taking the pipeline a draw waits on first. 0 is the PC's hardware threads less 4 kept for the title and the Core's other threads. Compile threads run below normal priority and start no compile while another runs and less than 3 GiB of memory is free.",
        kind: Kind::Int { min: 0, max: 64, default: 0, unit: "threads" },
        apply: Apply::Live,
    },
    Def {
        id: "gpu.compile_stack_mb",
        group: "GPU",
        label: "Compile thread stack",
        help: "The stack each pipeline compile thread reserves, run and warm-up alike. The host's shader compiler runs on the thread that asks for the pipeline and recurses, and one that runs out of stack gives up with E_OUTOFMEMORY. Reserved, not committed: only the pages a compile touches take memory.",
        kind: Kind::Int { min: 2, max: 1024, default: 64, unit: "MB" },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.compile_workers",
        group: "GPU",
        label: "Compile in worker processes",
        help: "Hand each pipeline the caches don't hold to a compile worker of its own, xsemu-core.exe in a process of its own, which compiles it into xsemu-pipeline-cache and exits; the run then reads the compiled form back. The host's driver keeps what a compile allocated for the life of its process, so compiling in the run grows it until the PC pages. Needs gpu.shader_cache; off compiles in the run's process.",
        kind: Kind::Bool { default: true },
        apply: Apply::Restart,
    },
    Def {
        id: "gpu.dred",
        group: "GPU",
        label: "Device removal details",
        help: "When the host GPU device is removed (a hang or a fault), also log each unfinished list's last command, the marker before it (each indirect call is marked with its kind, programs and records) and the faulting address. Costs a little on every command.",
        kind: Kind::Bool { default: false },
        apply: Apply::Restart,
    },
    Def {
        id: "present.vsync",
        group: "Present",
        label: "Vsync",
        help: "Wait for the display's refresh. Off presents at once (tearing where the display allows it).",
        kind: Kind::Bool { default: true },
        apply: Apply::Live,
    },
    Def {
        id: "present.frame_cap",
        group: "Present",
        label: "Frame cap",
        help: "Highest frame rate; 0 is no cap.",
        kind: Kind::Int { min: 0, max: 360, default: 0, unit: "fps" },
        apply: Apply::Live,
    },
];
