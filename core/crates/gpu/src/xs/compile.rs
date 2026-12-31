//! Host pipelines compiled off the title's threads (docs/core/ARCHITECTURE.md section 7), under `gpu.async_pipelines`:
//! a creation call hands the title its pipeline at once while its driver compile runs on the `gpu.compile` pool, and
//! the first draw or dispatch that binds it waits for it, its wait timed. Under `gpu.skip_compiling` (on by default)
//! nothing waits: a draw or dispatch whose pipeline is still compiling is skipped and counted, so a slow driver compile
//! never holds the title's submitting thread. With `gpu.async_pipelines` off, each compile runs in its creation call.
//!
//! The pool has `gpu.compile_threads` threads, live: 0 is the PC's hardware threads less [`RESERVE`]. It runs the job
//! a draw or dispatch is blocked on first, then the ones a skipped draw bound, then the ones a creation call made
//! ahead; within each kind, the one a draw or dispatch was last skipped for most recently first (to the second), so the
//! pipelines the frame on screen keeps skipping go before ones bound once while loading, then first come first served. Under `gpu.analysis_lane` (on by default) the analysis a bind waits on
//! before it can ask for a build (where a program reads its V#s) runs on `gpu.analyze` threads of its own (`gpu.analysis_threads`), in
//! the same order, so it never queues behind a driver compile. Plain Rust.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicU8, AtomicU32, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex, OnceLock, Weak};
use std::time::{Duration, Instant};

use xsemu_telemetry::thread::{Role, spawn_with_stack};

use super::pipeline_stats::STATS;

static ASYNC: AtomicBool = AtomicBool::new(false);
static SKIP: AtomicBool = AtomicBool::new(true);
static LAZY: AtomicBool = AtomicBool::new(false);
static SPECIALIZE: AtomicBool = AtomicBool::new(true);
static ANALYSIS_LANE: AtomicBool = AtomicBool::new(true);

/// Runs the analysis and translations a bind waits on on threads of their own from now on (`gpu.analysis_lane`), or on
/// the compile pool.
pub fn set_analysis_lane(on: bool) {
    ANALYSIS_LANE.store(on, Ordering::Relaxed);
}

/// Builds each pipeline when a draw or dispatch first binds it from now on (`gpu.lazy_pipelines`), or in its creation
/// call.
pub fn set_lazy(on: bool) {
    LAZY.store(on, Ordering::Relaxed);
}

pub fn is_lazy() -> bool {
    LAZY.load(Ordering::Relaxed)
}

/// Builds each lazy pipeline made from now on for the V# words its binds read (`gpu.specialize_buffers`), or once
/// for any.
pub fn set_specialize(on: bool) {
    SPECIALIZE.store(on, Ordering::Relaxed);
}

pub fn specializes() -> bool {
    SPECIALIZE.load(Ordering::Relaxed)
}

static VOLATILE: AtomicBool = AtomicBool::new(true);

/// Reads V# words from volatile tables at a bind too, each submit reading them again (`gpu.specialize_volatile`).
pub fn set_specialize_volatile(on: bool) {
    VOLATILE.store(on, Ordering::Relaxed);
}

pub fn specializes_volatile() -> bool {
    VOLATILE.load(Ordering::Relaxed)
}

static RAY_MISSES: AtomicBool = AtomicBool::new(true);

/// With `gpu.raytracing` off, runs programs that trace rays with every ray missing, as the translator lowers their
/// intersections, rather than skipping their draws and dispatches (`gpu.ray_misses`).
pub fn set_ray_misses(on: bool) {
    RAY_MISSES.store(on, Ordering::Relaxed);
}

pub fn ray_misses() -> bool {
    RAY_MISSES.load(Ordering::Relaxed)
}

/// What a pipeline whose programs trace rays is built as while `gpu.raytracing` is off, and what each draw or dispatch
/// that binds it fails with: it is skipped and counted (`pipeline_stats::STATS.rays_skipped`), not logged as a failure.
/// A customer HRESULT, so no host call answers with it.
pub const RAYS_OFF: super::com::Hresult = 0xA058_0001_u32 as i32;

/// What a draw or dispatch whose pipeline is still compiling fails with, under [`skips`]: it is skipped, and
/// counted rather than logged as a failure.
pub const COMPILING: super::com::Hresult = 0x8000_000a_u32 as i32;

static WAIT_DISPATCHES: AtomicU32 = AtomicU32::new(512);
static WAIT_LIMIT_MS: AtomicU32 = AtomicU32::new(100);
static BUDGET: Budget = Budget::new(0);

/// Under [`skips`], dispatches of compute programs of at most `dwords` dwords of console code wait for their pipeline
/// rather than being skipped (`gpu.wait_small_dispatches`), 0 none: a title's small compute passes clear, reset and
/// count, and one skipped while it queues behind the frame's other compiles leaves what it should have reset to grow.
pub fn set_wait_dispatches(dwords: u32) {
    WAIT_DISPATCHES.store(dwords, Ordering::Relaxed);
}

/// Whether a dispatch of a compute program of `dwords` dwords waits for its pipeline under [`skips`].
pub fn waits_for_dispatch(dwords: usize) -> bool {
    let most = WAIT_DISPATCHES.load(Ordering::Relaxed);
    most != 0 && dwords <= most as usize
}

/// Under [`skips`], how long a draw or dispatch that waits for its pipeline waits for each step of it (`gpu.wait_limit_ms`),
/// 0 for as long as it takes. A pipeline one gave up on is skipped while it is made, as if nothing waited for it: a
/// driver compile stuck behind the large ones must not hold the title's thread until the title's own watchdog fires.
pub fn set_wait_limit(ms: u32) {
    WAIT_LIMIT_MS.store(ms, Ordering::Relaxed);
}

/// Under [`set_wait_limit`], how long the draws and dispatches that wait for their pipelines may wait in all between two
/// presents (`gpu.wait_budget_ms`, 8 by default), 0 for no budget. Once a frame's is spent, they are skipped like the
/// rest, their jobs still first, so a burst of new pipelines that must be waited for fills in over a few frames without
/// stalling the title.
pub fn set_wait_budget(ms: u32) {
    BUDGET.set(ms.saturating_mul(1000));
}

/// The title presented a frame: the next one has the whole wait budget.
pub fn new_frame() {
    BUDGET.renew();
}

/// The time the waits for pipelines may take between two presents. A wait reserves its share before it starts and
/// settles it when it ends, so waits on several threads at once share one frame's, and one that spans a present is
/// settled against its own frame, never the next.
struct Budget {
    /// A frame's, in microseconds; 0 for no budget.
    per_frame_us: AtomicU32,
    /// The frame (counted from presents) and what is left of its budget, in microseconds: below 0 once a wait overran.
    frame: Mutex<(u64, i64)>,
    /// Whether this frame's ran out, counted once a frame.
    spent: AtomicBool,
}

impl Budget {
    const fn new(us: u32) -> Budget {
        Budget { per_frame_us: AtomicU32::new(us), frame: Mutex::new((0, us as i64)), spent: AtomicBool::new(false) }
    }

    fn set(&self, us: u32) {
        self.per_frame_us.store(us, Ordering::Relaxed);
        self.renew();
    }

    fn renew(&self) {
        let mut f = self.frame.lock().unwrap_or_else(|e| e.into_inner());
        *f = (f.0 + 1, i64::from(self.per_frame_us.load(Ordering::Relaxed)));
        self.spent.store(false, Ordering::Relaxed);
    }

    /// What is left of it; `None` without one.
    #[cfg(test)]
    fn left(&self) -> Option<Duration> {
        (self.per_frame_us.load(Ordering::Relaxed) != 0)
            .then(|| Duration::from_micros(self.frame.lock().unwrap_or_else(|e| e.into_inner()).1.max(0) as u64))
    }

    /// Takes up to `limit` of what is left for a wait: how long it may wait and the frame it is charged to; the whole
    /// `limit` and no frame without a budget.
    fn reserve(&self, limit: Duration) -> (Duration, Option<u64>) {
        if self.per_frame_us.load(Ordering::Relaxed) == 0 {
            return (limit, None);
        }
        let mut f = self.frame.lock().unwrap_or_else(|e| e.into_inner());
        let take = (f.1.max(0) as u64).min(limit.as_micros() as u64);
        f.1 -= take as i64;
        (Duration::from_micros(take), Some(f.0))
    }

    /// A wait `reserved` for `frame` took `waited`: gives back what it didn't use, or charges what it overran, if its
    /// frame is still the current one.
    fn settle(&self, frame: Option<u64>, reserved: Duration, waited: Duration) {
        let Some(frame) = frame else { return };
        let mut f = self.frame.lock().unwrap_or_else(|e| e.into_inner());
        if f.0 == frame {
            f.1 += reserved.as_micros() as i64 - waited.as_micros() as i64;
        }
    }

    /// A wait was cut short or skipped because it is spent: counted, and the frame once.
    fn spent(&self) {
        super::activity::add(super::activity::Count::SkippedForBudget, 1);
        if !self.spent.swap(true, Ordering::Relaxed) {
            STATS.budget_spent.fetch_add(1, Ordering::Relaxed);
            super::activity::add(super::activity::Count::WaitBudgetSpent, 1);
        }
    }
}

/// How long a draw or dispatch waits for each step of its pipeline under [`set_wait_limit`]; `None` without a limit.
pub fn wait_limit() -> Option<Duration> {
    let ms = WAIT_LIMIT_MS.load(Ordering::Relaxed);
    (ms != 0).then(|| Duration::from_millis(u64::from(ms)))
}

/// Skips draws and dispatches whose pipeline is still compiling from now on, or waits for the compile.
pub fn set_skip(on: bool) {
    SKIP.store(on, Ordering::Relaxed);
}

pub fn skips() -> bool {
    SKIP.load(Ordering::Relaxed)
}

/// Compiles on the pool from now on, or in each creation call.
pub fn set_async(on: bool) {
    ASYNC.store(on, Ordering::Relaxed);
}

/// Whether compiles run on the pool.
pub fn is_async() -> bool {
    ASYNC.load(Ordering::Relaxed)
}

type Then<T> = Box<dyn FnOnce(&T) + Send>;

/// How much a job on the pool is needed now; the pool runs the most needed first.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Need {
    /// Made in a creation call, before anything binds it.
    Ahead,
    /// Bound by a draw or dispatch, skipped while it is made.
    Bound,
    /// A draw or dispatch waits for it.
    Blocking,
}

/// Where a job waits in a pool's queue: a [`Need`], or past [`Need::Blocking`] one level for each depth a call that
/// feeds the present ([`super::feeds`]) is at, the nearest highest ([`Level::feeds`]). The pool runs the highest first.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Level(u8);

/// The levels of a pool's queue.
const LEVELS: usize = Need::Blocking as usize + 2 + super::feeds::DEEPEST as usize;

impl Level {
    /// A job a draw or dispatch writing what feeds the present `depth` passes back waits for: ahead of every
    /// [`Need`], nearer first.
    pub fn feeds(depth: u8) -> Level {
        Level(Need::Blocking as u8 + 1 + super::feeds::DEEPEST - depth.min(super::feeds::DEEPEST))
    }

    /// How many passes back from the present what a job of this level's draw or dispatch writes is, where the level is
    /// one [`Level::feeds`] gives.
    pub fn depth(self) -> Option<u8> {
        (self.0 > Need::Blocking as u8).then(|| Need::Blocking as u8 + 1 + super::feeds::DEEPEST - self.0)
    }
}

impl From<Need> for Level {
    fn from(need: Need) -> Level {
        Level(need as u8)
    }
}

#[cfg(test)]
thread_local! {
    /// The waits [`Pending::get`] made on this thread: what a test reads, since the totals count every test's.
    static WAITS_HERE: std::cell::Cell<u64> = const { std::cell::Cell::new(0) };
}

/// A value made on the pool, or already made.
pub struct Pending<T>(Arc<Slot<T>>);

/// The threads a job on the pool runs on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Lane {
    /// The `gpu.compile` pool: translations and driver compiles.
    Compile,
    /// The `gpu.analyze` thread: what a bind needs found before it asks for a build.
    Analysis,
}

struct Slot<T> {
    value: OnceLock<T>,
    lane: Lane,
    then: Mutex<Vec<Then<T>>>,
    /// The most its job has been needed, as a [`Need`]: what it was submitted with, raised by [`Pending::try_get`]
    /// and [`Pending::get`] while it waits.
    need: AtomicU8,
    /// When a draw or dispatch was last skipped for it, as [`now_s`]; 0 before any was. The pool's queue reads it.
    wanted: Arc<AtomicU32>,
    /// Where its job is, as a [`Progress`]: the job reports its memory gate and driver compile through [`job_at`].
    progress: Arc<AtomicU8>,
    /// Whether a [`Pending::get_within`] ran out waiting for it: none waits for it again.
    gave_up: AtomicBool,
}

impl<T> Slot<T> {
    fn new(value: OnceLock<T>, lane: Lane, need: Level) -> Self {
        Slot {
            value,
            lane,
            then: Mutex::new(Vec::new()),
            need: AtomicU8::new(need.0),
            wanted: Arc::default(),
            progress: Arc::default(),
            gave_up: AtomicBool::new(false),
        }
    }

    /// The job's name in the pool's queue.
    fn id(self: &Arc<Self>) -> usize {
        Arc::as_ptr(self) as usize
    }
}

impl<T: Send + Sync + 'static> Pending<T> {
    pub fn ready(value: T) -> Self {
        Pending(Arc::new(Slot::new(OnceLock::from(value), Lane::Compile, Need::Blocking.into())))
    }

    /// `make`'s value, made on the pool as `need`s it, or now when compiles don't run there or the pool can't start.
    pub fn make(need: Need, make: impl FnOnce() -> T + Send + 'static) -> Self {
        Self::make_with(is_async(), need, make)
    }

    /// `make`'s value as [`Pending::make`] makes it, on the `gpu.analyze` threads under `gpu.analysis_lane`: CPU work a
    /// bind waits on before its pipeline can compile, the analysis it needs before it asks for a build and the build's
    /// translation, so neither waits behind the driver compiles. A driver compile the job comes to
    /// ([`Pending::make_gated_next`]) goes to the compile pool, first among its need.
    pub fn analyze(need: Need, make: impl FnOnce() -> T + Send + 'static) -> Self {
        let lane = if ANALYSIS_LANE.load(Ordering::Relaxed) { Lane::Analysis } else { Lane::Compile };
        Self::make_on(is_async(), lane, need, make)
    }

    pub(super) fn make_with(on_pool: bool, need: Need, make: impl FnOnce() -> T + Send + 'static) -> Self {
        Self::make_on(on_pool, Lane::Compile, need, make)
    }

    /// As [`Pending::make`], for a job whose driver compile is of `dxil` bytes: the pool starts a large one ([`LARGE_DXIL`])
    /// only while memory holds it ([`room`]), and leaves it queued meanwhile, its threads taking the jobs behind it, so a
    /// held compile never parks a thread. The job's own [`admit`] then lets it start at once.
    pub fn make_gated(need: Need, dxil: usize, make: impl FnOnce() -> T + Send + 'static) -> Self {
        Self::make_sized(is_async(), Lane::Compile, need.into(), dxil, make)
    }

    /// As [`Pending::make_gated`], for the driver compile a job on the pool comes to once it knows its DXIL (a build
    /// translated at its first bind): it takes the running job's need and when it was last wanted, and goes first among
    /// the jobs needed as much, so the compile follows its translation as it would in the same job, and a large one memory
    /// can't hold waits in the queue rather than on the thread. Outside a job, as [`Pending::make_gated`] made ahead.
    pub fn make_gated_next(dxil: usize, make: impl FnOnce() -> T + Send + 'static) -> Self {
        Self::make_gated_next_with(is_async(), dxil, make)
    }

    fn make_gated_next_with(on_pool: bool, dxil: usize, make: impl FnOnce() -> T + Send + 'static) -> Self {
        match RUNNING_JOB.with(|j| j.borrow().clone()) {
            Some(wanted) if NEED.get() != 0 => {
                Self::make_queued(on_pool, Lane::Compile, Level(need_at(NEED.get())), dxil, Some(wanted), make)
            }
            _ => Self::make_sized(on_pool, Lane::Compile, Need::Ahead.into(), dxil, make),
        }
    }

    fn make_on(on_pool: bool, lane: Lane, need: impl Into<Level>, make: impl FnOnce() -> T + Send + 'static) -> Self {
        Self::make_sized(on_pool, lane, need.into(), 0, make)
    }

    fn make_sized(on_pool: bool, lane: Lane, need: Level, dxil: usize, make: impl FnOnce() -> T + Send + 'static) -> Self {
        Self::make_queued(on_pool, lane, need, dxil, None, make)
    }

    /// `make`'s job, queued last among those needed as much, or with the `wanted` of the job it continues, first.
    fn make_queued(
        on_pool: bool,
        lane: Lane,
        need: Level,
        dxil: usize,
        wanted: Option<Arc<AtomicU32>>,
        make: impl FnOnce() -> T + Send + 'static,
    ) -> Self {
        if !on_pool {
            return Pending::ready(make());
        }
        let first = wanted.is_some();
        let mut slot = Slot::new(OnceLock::new(), lane, need);
        if let Some(wanted) = wanted {
            slot.wanted = wanted;
        }
        let slot = Arc::new(slot);
        let job: Job = {
            let slot = slot.clone();
            Box::new(move || {
                let _in_job = InJob::enter(&slot.progress);
                let _need = Needed::enter(&slot.need);
                let _running = RunningJob::enter(&slot.wanted);
                let _ = slot.value.set(make());
                let value = slot.value.get().expect("just set");
                for then in std::mem::take(&mut *slot.then.lock().unwrap_or_else(|e| e.into_inner())) {
                    then(value);
                }
            })
        };
        match pool_of(lane) {
            Some(pool) => pool.submit(slot.id(), need, dxil >= LARGE_DXIL, first, slot.wanted.clone(), job),
            None => job(),
        }
        Pending(slot)
    }

    /// Where its job is: still in the pool's queue, running, at the memory gate, or in a driver compile.
    pub fn progress(&self) -> Progress {
        match self.0.progress.load(Ordering::Relaxed) {
            0 if self.0.value.get().is_none() => Progress::Queued,
            2 => Progress::MemoryGate,
            3 => Progress::DriverCompile,
            _ => Progress::Running,
        }
    }

    /// The value, waiting for it while it's being made, its job first in the pool's queue; a wait is timed.
    pub fn get(&self) -> &T {
        if let Some(v) = self.0.value.get() {
            return v;
        }
        self.need(Need::Blocking.into());
        let started = Instant::now();
        let v = self.0.value.wait();
        STATS.waits.add(started.elapsed());
        #[cfg(test)]
        WAITS_HERE.with(|n| n.set(n.get() + 1));
        v
    }

    /// The value once it's made, without waiting or saying it is wanted.
    pub fn peek(&self) -> Option<&T> {
        self.0.value.get()
    }

    /// The value, waiting for it as [`Pending::get`] does up to `limit`, or without a limit for `None`, and no longer
    /// than what is left of the frame's wait budget ([`set_wait_budget`]). `None` while it isn't made and the wait ran
    /// out, its job first in the pool's queue all the same. Once a wait ran out its own `limit` rather than the budget,
    /// none waits for it again: from then on it answers as [`Pending::try_get`], at once. Its job is needed at `level`
    /// at least ([`Need::Blocking`], or [`Level::feeds`]), however the wait goes.
    pub fn get_within(&self, limit: Option<Duration>, level: Level) -> Option<&T> {
        self.get_within_budget(limit, level, &BUDGET)
    }

    fn get_within_budget(&self, limit: Option<Duration>, level: Level, budget: &Budget) -> Option<&T> {
        let Some(limit) = limit else {
            self.need(level);
            return Some(self.get());
        };
        if let Some(v) = self.0.value.get() {
            return Some(v);
        }
        self.need(level.max(Need::Blocking.into()));
        if self.0.gave_up.load(Ordering::Relaxed) {
            return self.try_get();
        }
        let (allowed, frame) = budget.reserve(limit);
        if allowed.is_zero() {
            budget.spent();
            return None;
        }
        let started = Instant::now();
        let value = loop {
            if let Some(v) = self.0.value.get() {
                break Some(v);
            }
            if started.elapsed() >= allowed {
                if allowed == limit {
                    if !self.0.gave_up.swap(true, Ordering::Relaxed) {
                        STATS.gave_up.fetch_add(1, Ordering::Relaxed);
                    }
                } else {
                    budget.spent();
                }
                break None;
            }
            std::thread::sleep(Duration::from_millis(1));
        };
        let waited = started.elapsed();
        budget.settle(frame, allowed, waited);
        super::activity::add(super::activity::Count::PipelineWaitUs, waited.as_micros() as u64);
        STATS.waits.add(waited);
        #[cfg(test)]
        WAITS_HERE.with(|n| n.set(n.get() + 1));
        value
    }

    /// The value once it's made, without waiting. While it isn't, its job goes ahead of the ones made ahead, and ahead
    /// of the ones no draw or dispatch was skipped for since: a draw or dispatch bound it now.
    pub fn try_get(&self) -> Option<&T> {
        let value = self.0.value.get();
        if value.is_none() {
            let now = now_s();
            if self.0.wanted.load(Ordering::Relaxed) != now {
                self.0.wanted.store(now, Ordering::Relaxed);
            }
            self.need(Need::Bound.into());
        }
        value
    }

    /// Moves the job behind the others needed as much, if it is still waiting and was needed less.
    fn need(&self, need: Level) {
        if self.0.need.fetch_max(need.0, Ordering::Relaxed) < need.0
            && let Some(pool) = pool_of(self.0.lane)
        {
            pool.promote(self.0.id(), need);
        }
    }

    /// Runs `f` on the value once it's made: now if it is.
    pub fn then(&self, f: impl FnOnce(&T) + Send + 'static) {
        let mut then = self.0.then.lock().unwrap_or_else(|e| e.into_inner());
        match self.0.value.get() {
            Some(v) => {
                drop(then);
                f(v);
            }
            None => then.push(Box::new(f)),
        }
    }
}

impl<T> Clone for Pending<T> {
    fn clone(&self) -> Self {
        Pending(self.0.clone())
    }
}

/// Values made once per key while anything holds them: a second ask for a key whose value is still held, being made
/// or made, takes that one instead of making it again. Held weakly, so a value goes once its last holder lets it go.
/// Each ask a held value answers counts in [`STATS`]`.shared`.
pub struct Shared<T> {
    /// Each key's value once its first ask has made it; an ask that comes while it is made waits for it.
    held: Mutex<HashMap<[u8; 16], Arc<Claim<T>>>>,
}

/// A key's value, set once its first ask has made it.
type Claim<T> = OnceLock<Weak<Slot<T>>>;

impl<T> Default for Shared<T> {
    fn default() -> Self {
        Shared { held: Mutex::default() }
    }
}

impl<T: Send + Sync + 'static> Shared<T> {
    /// The value held under `key`, or `make`'s, held from now on. The first ask for a key claims it before `make` runs
    /// (outside the lock, since it may make its value at once), so an ask meanwhile waits for that value, never makes
    /// another.
    pub fn share(&self, key: [u8; 16], make: impl FnOnce() -> Pending<T>) -> Pending<T> {
        let (cell, mine) = {
            let mut held = self.held.lock().unwrap_or_else(|e| e.into_inner());
            match held.get(&key) {
                Some(cell) if cell.get().is_none_or(|w| w.strong_count() > 0) => (cell.clone(), false),
                _ => {
                    if held.len() >= 64 && held.len().is_power_of_two() {
                        held.retain(|_, c| c.get().is_none_or(|w| w.strong_count() > 0));
                    }
                    let cell = Arc::new(OnceLock::new());
                    held.insert(key, cell.clone());
                    (cell, true)
                }
            }
        };
        if mine {
            let unset = Unset(&cell);
            let made = make();
            let _ = unset.0.set(Arc::downgrade(&made.0));
            return made;
        }
        match cell.wait().upgrade() {
            Some(slot) => {
                STATS.shared.fetch_add(1, Ordering::Relaxed);
                Pending(slot)
            }
            None => self.share(key, make),
        }
    }
}

/// Sets a claimed key's cell to nothing if its `make` never returned, so the asks waiting on it go on and make it.
struct Unset<'a, T>(&'a Claim<T>);

impl<T> Drop for Unset<'_, T> {
    fn drop(&mut self) {
        let _ = self.0.set(Weak::new());
    }
}

type Job = Box<dyn FnOnce() + Send>;

/// Where a job on the pool is ([`Pending::progress`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum Progress {
    Queued,
    Running,
    /// Running, waiting for the compile memory gate to let its driver compile start ([`admit`]).
    MemoryGate,
    /// Running, in a driver compile.
    DriverCompile,
}

thread_local! {
    /// The [`Slot::progress`] of the job this thread runs.
    static PROGRESS: std::cell::RefCell<Option<Arc<AtomicU8>>> = const { std::cell::RefCell::new(None) };
}

/// The job a thread runs, for [`job_at`], from when it starts until it ends.
struct InJob(Option<Arc<AtomicU8>>);

impl InJob {
    fn enter(progress: &Arc<AtomicU8>) -> InJob {
        progress.store(Progress::Running as u8, Ordering::Relaxed);
        InJob(PROGRESS.with(|s| s.replace(Some(progress.clone()))))
    }
}

impl Drop for InJob {
    fn drop(&mut self) {
        PROGRESS.with(|s| *s.borrow_mut() = self.0.take());
    }
}

thread_local! {
    /// When the job this thread runs was last wanted ([`Slot::wanted`]); none outside a job.
    static RUNNING_JOB: std::cell::RefCell<Option<Arc<AtomicU32>>> = const { std::cell::RefCell::new(None) };
}

/// The job a thread runs, for [`Pending::make_gated_next`], until this is dropped.
struct RunningJob(Option<Arc<AtomicU32>>);

impl RunningJob {
    fn enter(wanted: &Arc<AtomicU32>) -> RunningJob {
        RunningJob(RUNNING_JOB.with(|j| j.replace(Some(wanted.clone()))))
    }
}

impl Drop for RunningJob {
    fn drop(&mut self) {
        RUNNING_JOB.with(|j| *j.borrow_mut() = self.0.take());
    }
}

/// Tells the job this thread runs, if any, that it is at `now`: its memory gate or its driver compile.
pub fn job_at(now: Progress) {
    PROGRESS.with(|s| {
        if let Some(progress) = &*s.borrow() {
            progress.store(now as u8, Ordering::Relaxed);
        }
    });
}

/// Whole seconds since the first call, from 1.
fn now_s() -> u32 {
    static START: OnceLock<Instant> = OnceLock::new();
    START.get_or_init(Instant::now).elapsed().as_secs() as u32 + 1
}

/// A job waiting for a thread.
struct Queued {
    /// Its slot's id.
    id: usize,
    /// Whether its driver compile is large.
    large: bool,
    /// Its slot's [`Slot::wanted`].
    wanted: Arc<AtomicU32>,
    job: Job,
}

/// The compile threads and the jobs waiting for one.
struct Pool {
    /// Its threads' name, before each one's number.
    name: &'static str,
    queue: Mutex<Queue>,
    ready: Condvar,
    /// Threads running a job.
    busy: AtomicUsize,
    /// The threads it was last sized to.
    target: AtomicUsize,
}

#[derive(Default)]
struct Queue {
    /// The jobs waiting by [`Level`], each in the order they came.
    jobs: [VecDeque<Queued>; LEVELS],
    /// Threads running the pool, and how many should: one past it stops after its job.
    threads: usize,
    target: usize,
    /// Threads started so far, the next one's number.
    started: usize,
}

impl Queue {
    /// The most needed job that may start, and whether it is large; among those needed as much, the one wanted most
    /// recently ([`Slot::wanted`]), then the first to come. A large one starts only when `large_may_start` at its
    /// level, else the queue's large jobs stay where they are and the first pick among the rest is taken;
    /// `large_may_start` is asked only when a large job is the pick, so a draw waiting on one gets it as soon as memory
    /// holds it. It is asked once: a level lower than one it refused is refused too.
    fn next(&mut self, mut large_may_start: impl FnMut(u8) -> bool) -> Option<(Job, bool)> {
        let mut asked = None;
        for (level, jobs) in self.jobs.iter_mut().enumerate().rev() {
            let mut may = || *asked.get_or_insert_with(|| large_may_start(level as u8));
            let pick = |only_small: bool| {
                let mut best: Option<(usize, u32)> = None;
                for (i, q) in jobs.iter().enumerate() {
                    let wanted = q.wanted.load(Ordering::Relaxed);
                    if !(only_small && q.large) && best.is_none_or(|(_, w)| wanted > w) {
                        best = Some((i, wanted));
                    }
                }
                best.map(|(i, _)| i)
            };
            let Some(i) = pick(false) else { continue };
            let i = if !jobs[i].large || may() { Some(i) } else { pick(true) };
            if let Some(q) = i.and_then(|i| jobs.remove(i)) {
                return Some((q.job, q.large));
            }
        }
        None
    }

    /// How many large jobs wait.
    fn large(&self) -> usize {
        self.jobs.iter().flatten().filter(|q| q.large).count()
    }
}

impl Pool {
    fn new(name: &'static str) -> Self {
        Pool { name, queue: Mutex::new(Queue::default()), ready: Condvar::new(), busy: AtomicUsize::new(0), target: AtomicUsize::new(0) }
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, Queue> {
        self.queue.lock().unwrap_or_else(|e| e.into_inner())
    }

    fn submit(&self, id: usize, need: impl Into<Level>, large: bool, first: bool, wanted: Arc<AtomicU32>, job: Job) {
        let queued = Queued { id, large, wanted, job };
        let need = usize::from(need.into().0).min(LEVELS - 1);
        let mut q = self.lock();
        if first {
            q.jobs[need].push_front(queued);
        } else {
            q.jobs[need].push_back(queued);
        }
        drop(q);
        self.ready.notify_one();
    }

    /// Moves the job of slot `id` behind the jobs needed as much as `need`, if it is still waiting as one needed
    /// less.
    fn promote(&self, id: usize, need: impl Into<Level>) {
        let mut q = self.lock();
        let (lower, higher) = q.jobs.split_at_mut(usize::from(need.into().0).min(LEVELS - 1));
        for jobs in lower {
            if let Some(i) = jobs.iter().position(|q| q.id == id)
                && let Some(job) = jobs.remove(i)
            {
                higher[0].push_back(job);
                return;
            }
        }
    }

    fn run(&self) {
        #[cfg(windows)]
        below_normal();
        loop {
            let (job, slot) = {
                let mut q = self.lock();
                loop {
                    if q.threads > q.target {
                        q.threads -= 1;
                        return;
                    }
                    let mut slot = None;
                    let picked = q.next(|level| {
                        slot = LargeSlot::take(level);
                        slot.is_some()
                    });
                    if self.name == "gpu.compile" {
                        publish_held(&q);
                    }
                    match picked {
                        Some((job, _)) => {
                            self.busy.fetch_add(1, Ordering::Relaxed);
                            break (job, slot);
                        }
                        // Large jobs held for memory are looked at again as memory frees: when a large compile ends, or
                        // within the sampler's period.
                        None if q.large() > 0 => {
                            q = self.ready.wait_timeout(q, std::time::Duration::from_millis(100)).unwrap_or_else(|e| e.into_inner()).0
                        }
                        None => q = self.ready.wait(q).unwrap_or_else(|e| e.into_inner()),
                    }
                }
            };
            PRE_ADMITTED.set(slot.is_some());
            job();
            PRE_ADMITTED.set(false);
            drop(slot);
            self.busy.fetch_sub(1, Ordering::Relaxed);
            self.ready.notify_one();
        }
    }

    /// Starts threads, or has the extra ones stop after their job, until `target` run; how many run.
    fn resize(&'static self, target: usize) -> usize {
        let mut q = self.lock();
        q.target = target;
        self.target.store(target, Ordering::Relaxed);
        while q.threads < q.target {
            let k = q.started;
            q.started += 1;
            match spawn_with_stack(&format!("{}-{k}", self.name), Role::ShaderCompile, Some(stack_bytes()), || self.run()) {
                Ok(_) => q.threads += 1,
                Err(e) => {
                    eprintln!("xsemu-core: gpu.compile_threads: a compile thread didn't start: {e}");
                    break;
                }
            }
        }
        let threads = q.threads.min(q.target);
        drop(q);
        self.ready.notify_all();
        threads
    }
}

/// Hardware threads `gpu.compile_threads` 0 leaves to the title and the Core's other threads. Measured in a title run on
/// a 24-thread PC (`telemetry.busy_cores`): everything but the compiles kept 0.9 cores busy on average and 2.75 at the
/// 95th percentile, with loading peaks near 9 that the compile threads, below normal priority, give way to. Cold
/// compiles of 24 large pipelines on an RTX 3080 took 498 s on 4 threads, 222 s on 12, 196 s on 18 and 150 s on 24.
pub const RESERVE: usize = 4;

/// DXIL from which a pipeline's driver compile is large. Measured one compile at a time in a title run on an RTX 3080:
/// pipelines of 150 KiB of DXIL or more took 10–47 s each and held 0.6–0.8 GB more private memory at their peak, most
/// under 40 KiB held less than 150 MB.
const LARGE_DXIL: usize = 150 << 10;

/// What a large driver compile is taken to hold at its peak.
const LARGE_PEAK: u64 = 800 << 20;

/// Available physical memory the large compiles leave to the title and the rest of the PC. Available understates what
/// Windows can give: in a title run on the RTX 3080 PC, 6 GB of the Core's working set was the driver's mapped pipeline
/// cache, clean pages Windows trims under pressure, and runs carried on at 0.8 GB available. 1 GB stays above the PC
/// runs' RAM guard (0.75 GB for 10 s).
const MEMORY_FLOOR: u64 = 1 << 30;

/// The large driver compiles running and the ones waiting for memory to start, and times one waited.
static LARGE: Mutex<Large> = Mutex::new(Large { running: 0, on_own_peak: false, waiting: Vec::new() });
static LARGE_ENDED: Condvar = Condvar::new();
static HELD: AtomicUsize = AtomicUsize::new(0);

struct Large {
    running: usize,
    /// Whether one of them started for the present on its own peak alone ([`room_at`]): only one at a time may, as the
    /// sampler's reading doesn't yet show what those started since hold.
    on_own_peak: bool,
    /// Each waiting compile's [`Needed`]: the address of its job's need, 0 for one compiled where it's asked for.
    waiting: Vec<usize>,
}

thread_local! {
    /// The need of the job this thread runs ([`Needed`]), by address; 0 outside a job.
    static NEED: std::cell::Cell<usize> = const { std::cell::Cell::new(0) };
}

/// The job a thread runs, for [`admit`]: its need, as [`Pending::try_get`] and [`Pending::get`] raise it while it
/// waits.
struct Needed(usize);

impl Needed {
    /// The thread runs the job whose need is `need` until this is dropped.
    fn enter(need: &AtomicU8) -> Needed {
        Needed(NEED.replace(need as *const AtomicU8 as usize))
    }
}

impl Drop for Needed {
    fn drop(&mut self) {
        NEED.set(self.0);
    }
}

/// The need at `at`, a [`Needed`] address: as much as a blocked draw's where a compile isn't a job's.
fn need_at(at: usize) -> u8 {
    if at == 0 {
        return Need::Blocking as u8;
    }
    // SAFETY: the need of a job still running: a waiter's job runs until it leaves `Large::waiting`.
    unsafe { &*(at as *const AtomicU8) }.load(Ordering::Relaxed)
}

/// Whether a compile needed as much as `mine` goes before the `waiting` ones: none of them is needed more.
fn first(mine: u8, mut waiting: impl Iterator<Item = u8>) -> bool {
    waiting.all(|w| w <= mine)
}

/// The driver compiles running, by when each started, and how many large ones wait at the gate: told to the
/// telemetry as they change, for the verdict's background line.
static RUNNING: Mutex<Running> = Mutex::new(Running { next: 0, started: BTreeMap::new(), held: 0, queued: 0 });

struct Running {
    next: u64,
    started: BTreeMap<u64, Instant>,
    /// Large compiles waiting in [`admit`].
    held: u32,
    /// Large jobs the pool leaves queued for memory.
    queued: u32,
}

impl Running {
    fn publish(&self) {
        xsemu_telemetry::gpu::set_compiles(xsemu_telemetry::gpu::Compiles {
            running: self.started.len() as u32,
            held: self.held + self.queued,
            oldest: self.started.values().next().copied(),
        });
    }

    fn start(&mut self) -> u64 {
        let id = self.next;
        self.next += 1;
        self.started.insert(id, Instant::now());
        self.publish();
        id
    }

    fn hold(&mut self, by: i32) {
        self.held = self.held.saturating_add_signed(by);
        self.publish();
    }
}

fn running() -> std::sync::MutexGuard<'static, Running> {
    RUNNING.lock().unwrap_or_else(|e| e.into_inner())
}

/// A driver compile let start: counted running until it is dropped, and with `large`, its place among the large ones
/// given back then.
pub struct Admitted {
    large: Option<Start>,
    id: u64,
}

impl Drop for Admitted {
    fn drop(&mut self) {
        let mut running = running();
        running.started.remove(&self.id);
        running.publish();
        drop(running);
        if let Some(start) = self.large {
            LARGE.lock().unwrap_or_else(|e| e.into_inner()).end(start);
            LARGE_ENDED.notify_all();
        }
    }
}

/// Waits until a driver compile of `dxil` bytes may start: a small one at once, a large one ([`LARGE_DXIL`]) while the
/// running ones are under [`large_cap`], the PC's available memory, as the sampler last saw it, holds its peak beside
/// theirs ([`room`]) and no large one waiting is needed more ([`first`]), so a draw that comes to wait on a compile held
/// back gets it next.
pub fn admit(dxil: usize) -> Admitted {
    admit_unless(dxil, || false).expect("never gives up")
}

/// As [`admit`], giving up (`None`) once `give_up` says so while it waits for memory. A small compile waits only
/// while its own peak doesn't fit ([`small_may_start`]).
pub fn admit_unless(dxil: usize, give_up: impl Fn() -> bool) -> Option<Admitted> {
    if PRE_ADMITTED.get() {
        return Some(Admitted { large: None, id: running().start() });
    }
    if dxil < LARGE_DXIL {
        while !small_may_start(dxil) {
            if give_up() {
                return None;
            }
            HELD.fetch_add(1, Ordering::Relaxed);
            std::thread::sleep(std::time::Duration::from_millis(20));
        }
        return Some(Admitted { large: None, id: running().start() });
    }
    let me = NEED.get();
    let mut large = LARGE.lock().unwrap_or_else(|e| e.into_inner());
    large.waiting.push(me);
    running().hold(1);
    let start = loop {
        if first(need_at(me), large.waiting.iter().map(|&w| need_at(w)))
            && let Some(start) = large.may_start(need_at(me))
        {
            break start;
        }
        if give_up() {
            let at = large.waiting.iter().position(|&w| w == me).expect("waiting");
            large.waiting.swap_remove(at);
            drop(large);
            LARGE_ENDED.notify_all();
            running().hold(-1);
            return None;
        }
        HELD.fetch_add(1, Ordering::Relaxed);
        large = LARGE_ENDED.wait_timeout(large, std::time::Duration::from_millis(100)).unwrap_or_else(|e| e.into_inner()).0;
    };
    let at = large.waiting.iter().position(|&w| w == me).expect("waiting");
    large.waiting.swap_remove(at);
    large.begin(start);
    drop(large);
    LARGE_ENDED.notify_all();
    let mut running = running();
    running.hold(-1);
    Some(Admitted { large: Some(start), id: running.start() })
}

/// [`admit`] without waiting: `None` while the compile may not start, so the caller can take other work meanwhile and
/// come back to it. A large one also gives way to one waiting at the gate that is needed more ([`first`]).
pub fn try_admit(dxil: usize) -> Option<Admitted> {
    if PRE_ADMITTED.get() || dxil < LARGE_DXIL {
        let go = PRE_ADMITTED.get() || small_may_start(dxil);
        return go.then(|| Admitted { large: None, id: running().start() });
    }
    let mut large = LARGE.lock().unwrap_or_else(|e| e.into_inner());
    let mine = need_at(NEED.get());
    let start = first(mine, large.waiting.iter().map(|&w| need_at(w))).then(|| large.may_start(mine)).flatten();
    let Some(start) = start else {
        HELD.fetch_add(1, Ordering::Relaxed);
        return None;
    };
    large.begin(start);
    drop(large);
    Some(Admitted { large: Some(start), id: running().start() })
}

/// The host heap a driver compile peaks at for each byte of its DXIL: the most measured for an ordinary compile, 370 to
/// 540 bytes a DXIL byte in runs 568 to 570.
const PEAK_PER_DXIL_BYTE: u64 = 540;
/// The least host heap a compile is taken to peak at.
const PEAK_LEAST: u64 = 16 << 20;

/// The host heap a driver compile of `dxil` bytes is taken to peak at.
fn peak_of(dxil: usize) -> u64 {
    (dxil as u64).saturating_mul(PEAK_PER_DXIL_BYTE).max(PEAK_LEAST)
}

/// Whether a small compile of `dxil` bytes may start: none compiles, the PC's available memory isn't known yet, or,
/// less [`MEMORY_FLOOR`], it holds the compile's peak ([`peak_of`]). Small ones take the cores large ones leave while
/// their own peaks fit, whatever large ones wait.
fn small_may_start(dxil: usize) -> bool {
    running().started.is_empty()
        || xsemu_telemetry::sampler::try_latest()
            .is_none_or(|s| s.system.available == 0 || s.system.available.saturating_sub(MEMORY_FLOOR) >= peak_of(dxil))
}

/// How many large compiles may run at once: half the compile threads, at least one, so the rest always take ordinary
/// pipelines, however many large ones are waiting.
fn large_cap() -> usize {
    (threads() / 2).max(1)
}

/// How a large compile starts: beside the running ones' peaks ([`room`]), or for the present on its own peak alone.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) enum Start {
    Beside,
    OnOwnPeak,
}

impl Large {
    /// How one more large compile needed as much as `level` may start, if it may, with the PC's available memory as the
    /// sampler last saw it ([`room_at`]). One for a call that feeds the present may go one past [`large_cap`]; any other
    /// stays under it.
    fn may_start(&self, level: u8) -> Option<Start> {
        let feeds = level > Need::Blocking as u8;
        if self.running >= large_cap() + usize::from(feeds) {
            return None;
        }
        match xsemu_telemetry::sampler::try_latest() {
            Some(s) if s.system.available != 0 => room_at(s.system.available, self.running, feeds, self.on_own_peak),
            _ => Some(Start::Beside),
        }
    }

    fn begin(&mut self, start: Start) {
        self.running += 1;
        self.on_own_peak |= start == Start::OnOwnPeak;
    }

    fn end(&mut self, start: Start) {
        self.running -= 1;
        if start == Start::OnOwnPeak {
            self.on_own_peak = false;
        }
    }
}

/// How `available` bytes hold one more large compile beside `running` ones, if they do. Any compile but the present's
/// leaves one more peak free ([`room`] for one more), so the present's never wait behind the rest for memory; one for a
/// call that feeds the present takes [`room`] like before, or else, while no other has (`on_own_peak`), starts on its
/// own peak above [`MEMORY_FLOOR`] alone, however many run. One always runs.
fn room_at(available: u64, running: usize, feeds: bool, on_own_peak: bool) -> Option<Start> {
    let own = available.saturating_sub(MEMORY_FLOOR) >= LARGE_PEAK;
    match feeds {
        _ if running == 0 => Some(Start::Beside),
        true if room(available, running) => Some(Start::Beside),
        true if own && !on_own_peak => Some(Start::OnOwnPeak),
        false if room(available, running + 1) => Some(Start::Beside),
        _ => None,
    }
}

/// Whether the PC's available memory, read now, holds [`MEMORY_FLOOR`] and one more [`LARGE_PEAK`]: a driver that gives
/// up on a compile with that much free ran out of its own room, not the PC's.
#[cfg(windows)]
pub fn memory_ample() -> bool {
    use windows::Win32::System::SystemInformation::{GlobalMemoryStatusEx, MEMORYSTATUSEX};
    let mut m = MEMORYSTATUSEX { dwLength: size_of::<MEMORYSTATUSEX>() as u32, ..Default::default() };
    // SAFETY: dwLength is set.
    unsafe { GlobalMemoryStatusEx(&mut m) }.is_ok() && m.ullAvailPhys >= MEMORY_FLOOR + LARGE_PEAK
}

/// Whether `available` bytes, less [`MEMORY_FLOOR`], hold the peak of each of `running` large compiles and one more.
/// Part of what the running ones hold is already gone from `available`, so this errs low; one always runs.
fn room(available: u64, running: usize) -> bool {
    running == 0 || available.saturating_sub(MEMORY_FLOOR) >= (running as u64 + 1) * LARGE_PEAK
}

thread_local! {
    /// Whether the pool let this thread's job start as a large compile ([`LargeSlot`]): its [`admit`] doesn't wait.
    static PRE_ADMITTED: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

/// A large compile's place, taken by the pool as it starts a large job and given back when the job ends.
struct LargeSlot(Start);

impl LargeSlot {
    /// A place for one more large compile needed as much as `level`, if memory holds it ([`room_at`]); none waits for
    /// one.
    fn take(level: u8) -> Option<LargeSlot> {
        let mut large = LARGE.lock().unwrap_or_else(|e| e.into_inner());
        let start = large.waiting.iter().all(|&w| need_at(w) < Need::Blocking as u8).then(|| large.may_start(level)).flatten();
        let Some(start) = start else {
            HELD.fetch_add(1, Ordering::Relaxed);
            return None;
        };
        large.begin(start);
        Some(LargeSlot(start))
    }
}

impl Drop for LargeSlot {
    fn drop(&mut self) {
        LARGE.lock().unwrap_or_else(|e| e.into_inner()).end(self.0);
        LARGE_ENDED.notify_all();
        if let Some(Some(pool)) = POOL.get() {
            pool.ready.notify_all();
        }
    }
}

/// Tells the telemetry how many large jobs the compile pool's queue holds for memory.
fn publish_held(q: &Queue) {
    let mut running = running();
    let queued = q.large() as u32;
    if running.queued != queued {
        running.queued = queued;
        running.publish();
    }
}

/// Runs the calling thread below normal priority, so the title's threads take a core before a compile does.
#[cfg(windows)]
fn below_normal() {
    use windows::Win32::System::Threading::{GetCurrentThread, SetThreadPriority, THREAD_PRIORITY_BELOW_NORMAL};
    // SAFETY: the calling thread's own pseudo-handle.
    if let Err(e) = unsafe { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL) } {
        eprintln!("xsemu-core: gpu.compile_threads: a compile thread kept its priority: {e}");
    }
}

static CONFIGURED: AtomicUsize = AtomicUsize::new(0);
static STACK_MB: AtomicUsize = AtomicUsize::new(64);

/// Sets `gpu.compile_stack_mb`: the stack each compile thread started from now on reserves.
pub fn set_stack_mb(mb: usize) {
    STACK_MB.store(mb.max(2), Ordering::Relaxed);
}

/// The bytes of stack a compile thread reserves (`gpu.compile_stack_mb`), committed only as a compile touches them.
pub fn stack_bytes() -> usize {
    STACK_MB.load(Ordering::Relaxed) << 20
}

/// The bytes of stack the calling thread reserved.
#[cfg(windows)]
pub fn this_thread_stack() -> usize {
    let (mut low, mut high) = (0usize, 0usize);
    // SAFETY: two out pointers of ours.
    unsafe { windows::Win32::System::Threading::GetCurrentThreadStackLimits(&mut low, &mut high) };
    high - low
}
static POOL: OnceLock<Option<&'static Pool>> = OnceLock::new();
static ANALYSIS: OnceLock<Option<&'static Pool>> = OnceLock::new();
static ANALYSIS_CONFIGURED: AtomicUsize = AtomicUsize::new(0);

/// How many times a large compile has been held back for memory so far ([`admit`]).
pub fn held_for_memory() -> usize {
    HELD.load(Ordering::Relaxed)
}

/// The PC's hardware threads.
pub fn hardware_threads() -> usize {
    std::thread::available_parallelism().map_or(1, |n| n.get())
}

/// How many threads compile: `gpu.compile_threads`, or with it 0 the PC's hardware threads less [`RESERVE`], at least
/// one.
pub fn threads() -> usize {
    match CONFIGURED.load(Ordering::Relaxed) {
        0 => hardware_threads().saturating_sub(RESERVE).max(1),
        n => n,
    }
}

/// Sets `gpu.compile_threads` (0 for the PC's hardware threads less [`RESERVE`]), resizing the pool if it runs and
/// was sized otherwise; called each frame, it also catches a pool that started as the setting changed.
pub fn set_threads(n: usize) {
    CONFIGURED.store(n, Ordering::Relaxed);
    if let Some(Some(pool)) = POOL.get()
        && pool.target.load(Ordering::Relaxed) != threads()
    {
        pool.resize(threads());
    }
}

/// How many threads the analysis lane has: `gpu.analysis_threads`, or with it 0 as many as [`threads`] gives the
/// compile pool with `gpu.compile_threads` 0. Analysis is short CPU work at below normal priority, so a burst of first
/// binds is read in parallel and the threads wait idle otherwise.
pub fn analysis_threads() -> usize {
    match ANALYSIS_CONFIGURED.load(Ordering::Relaxed) {
        0 => hardware_threads().saturating_sub(RESERVE).max(1),
        n => n,
    }
}

/// Sets `gpu.analysis_threads` (0 for the PC's hardware threads less [`RESERVE`]), resizing the lane if it runs and was
/// sized otherwise.
pub fn set_analysis_threads(n: usize) {
    ANALYSIS_CONFIGURED.store(n, Ordering::Relaxed);
    if let Some(Some(pool)) = ANALYSIS.get()
        && pool.target.load(Ordering::Relaxed) != analysis_threads()
    {
        pool.resize(analysis_threads());
    }
}

/// The pool, its threads started the first time; `None` when none would start.
fn pool() -> Option<&'static Pool> {
    *POOL.get_or_init(|| {
        let pool: &'static Pool = Box::leak(Box::new(Pool::new("gpu.compile")));
        (pool.resize(threads()) > 0).then_some(pool)
    })
}

/// The threads of `lane`, started the first time: the analysis lane's [`analysis_threads`], else its jobs run on the
/// pool.
fn pool_of(lane: Lane) -> Option<&'static Pool> {
    match lane {
        Lane::Compile => pool(),
        Lane::Analysis => ANALYSIS
            .get_or_init(|| {
                let pool: &'static Pool = Box::leak(Box::new(Pool::new("gpu.analyze")));
                (pool.resize(analysis_threads()) > 0).then_some(pool)
            })
            .or_else(pool),
    }
}

/// The pool's threads, how many run a job, and the jobs waiting by [`Need`] (`Need as usize`), then those for calls that
/// feed the present ([`Level::feeds`]); before it starts, the threads it would start and nothing else.
pub fn load() -> (usize, usize, [usize; 4]) {
    match POOL.get() {
        Some(Some(pool)) => {
            let q = pool.lock();
            let n = q.jobs.each_ref().map(VecDeque::len);
            let feeding = n[Need::Blocking as usize + 1..].iter().sum();
            (q.threads.min(q.target), pool.busy.load(Ordering::Relaxed), [n[0], n[1], n[2], feeding])
        }
        _ => (threads(), 0, [0; 4]),
    }
}

/// The pool as the overlay and the stop notes say it: its size and where that comes from, its threads busy and the
/// jobs waiting.
pub fn describe() -> String {
    let (threads, busy, [ahead, bound, blocking, feeding]) = load();
    let size = match CONFIGURED.load(Ordering::Relaxed) {
        0 => format!("{} hardware less {RESERVE}", hardware_threads()),
        _ => "gpu.compile_threads".to_string(),
    };
    let queued = ahead + bound + blocking + feeding;
    let analysis = match ANALYSIS.get() {
        Some(Some(pool)) => {
            let q = pool.lock();
            format!(
                "; analysis lane {} threads, {} busy, {} queued",
                q.threads.min(q.target),
                pool.busy.load(Ordering::Relaxed),
                q.jobs.iter().map(VecDeque::len).sum::<usize>()
            )
        }
        _ => String::new(),
    };
    let times = HELD.load(Ordering::Relaxed);
    let times = if times > 0 { format!("; large compiles held back for memory {times} times") } else { String::new() };
    format!(
        "{threads} threads ({size}), {busy} busy; {queued} queued: {feeding} for what feeds the present, {blocking} a draw waits on, {bound} bound, {ahead} made ahead{analysis}; {}{times}",
        gate()
    )
}

/// The gate's state as the overlay says it: the driver compiles running and the longest, and the large ones it holds
/// and why.
fn gate() -> String {
    let (running, held, oldest) = {
        let r = running();
        (r.started.len(), r.held + r.queued, r.started.values().next().copied())
    };
    let longest = oldest.map_or(String::new(), |t| format!(" (longest {:.0} s)", t.elapsed().as_secs_f32()));
    let large = LARGE.lock().unwrap_or_else(|e| e.into_inner()).running;
    let available = xsemu_telemetry::sampler::try_latest().map_or(0, |s| s.system.available);
    let gb = |b: u64| b as f64 / (1u64 << 30) as f64;
    let why = match (held, available) {
        (0, _) => String::new(),
        _ if large >= large_cap() => format!(": {large} large running, as many as half the compile threads take"),
        (_, 0) => ": free RAM not known yet".to_string(),
        (_, a) if room_at(a, large, false, false).is_none() => format!(
            ": {:.1} GB free RAM, below the {:.0} GB left to the PC and {:.1} GB for each of {} large, one more and one kept \
             for the present's",
            gb(a),
            gb(MEMORY_FLOOR),
            gb(LARGE_PEAK),
            large
        ),
        (_, a) => format!(": behind ones a draw needs more ({:.1} GB free RAM)", gb(a)),
    };
    format!("{running} compiling{longest}, {large} of them large; {held} large held by the memory gate{why}")
}

/// The values `held` refers to, while every one is alive; else `again`'s, which `held` refers to from then on, so the
/// next ask takes them while anything still holds them. Values are kept only by those using them.
pub fn alive_or<K: Copy, T, E>(
    held: &Mutex<Vec<(K, Weak<T>)>>,
    again: impl FnOnce() -> Result<Vec<(K, Arc<T>)>, E>,
) -> Result<Vec<(K, Arc<T>)>, E> {
    let mut held = held.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(alive) = held.iter().map(|(k, w)| w.upgrade().map(|t| (*k, t))).collect::<Option<Vec<_>>>() {
        return Ok(alive);
    }
    let made = again()?;
    *held = made.iter().map(|(k, t)| (*k, Arc::downgrade(t))).collect();
    Ok(made)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn values_are_kept_only_while_used_and_made_again_once_for_the_next_users() {
        let first = vec![(1u8, Arc::new(vec![7u8]))];
        let held = Mutex::new(first.iter().map(|(k, t)| (*k, Arc::downgrade(t))).collect::<Vec<_>>());
        let made = AtomicU32::new(0);
        let again = || {
            made.fetch_add(1, Ordering::Relaxed);
            Ok::<_, ()>(vec![(1u8, Arc::new(vec![7u8]))])
        };
        let taken = alive_or(&held, again).unwrap();
        assert!(Arc::ptr_eq(&taken[0].1, &first[0].1), "alive, so taken, not made");
        assert_eq!(made.load(Ordering::Relaxed), 0);
        drop((first, taken));
        let recovered = alive_or(&held, again).unwrap();
        assert_eq!((made.load(Ordering::Relaxed), &recovered[0].1[..]), (1, &[7u8][..]), "let go, so made again");
        let shared = alive_or(&held, again).unwrap();
        assert!(Arc::ptr_eq(&shared[0].1, &recovered[0].1), "the made-again values are taken while they're used");
        assert_eq!(made.load(Ordering::Relaxed), 1);
        drop((recovered, shared));
        assert_eq!(alive_or(&held, || Err::<Vec<(u8, Arc<Vec<u8>>)>, _>("refused")), Err("refused"));
    }
    use std::sync::atomic::AtomicU32;
    use std::sync::mpsc;

    /// Held by each test that takes or waits for a large compile's place: they share the gate's state.
    static GATE_STATE: Mutex<()> = Mutex::new(());

    fn gate_state() -> std::sync::MutexGuard<'static, ()> {
        GATE_STATE.lock().unwrap_or_else(|e| e.into_inner())
    }

    #[cfg(windows)]
    #[test]
    fn compile_threads_reserve_the_stack_the_setting_asks_for() {
        assert_eq!(
            *Pending::make_with(true, Need::Ahead, this_thread_stack).get(),
            stack_bytes(),
            "the stack the queue looks refusals up under"
        );
        assert_eq!(stack_bytes(), 64 << 20, "64 MB unless gpu.compile_stack_mb says otherwise");
    }

    #[test]
    fn a_value_is_made_on_the_pool_waited_for_and_handed_to_what_waits_on_it() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let made = Pending::make_with(true, Need::Ahead, move || {
            gate.lock().unwrap().recv().unwrap();
            41 + 1
        });
        let seen = Arc::new(AtomicU32::new(0));
        let s = seen.clone();
        made.then(move |&v| s.store(v, Ordering::SeqCst));
        assert_eq!(seen.load(Ordering::SeqCst), 0, "not made yet");
        let waits = WAITS_HERE.with(std::cell::Cell::get);
        go.send(()).unwrap();
        assert_eq!(*made.get(), 42);
        assert!(WAITS_HERE.with(std::cell::Cell::get) <= waits + 1, "one wait at most");
        while seen.load(Ordering::SeqCst) == 0 {
            std::thread::yield_now();
        }
        assert_eq!(seen.load(Ordering::SeqCst), 42);
        let s = seen.clone();
        made.then(move |&v| s.store(v + 1, Ordering::SeqCst));
        assert_eq!(seen.load(Ordering::SeqCst), 43, "run at once once made");
        assert_eq!(*Pending::ready(7).get(), 7);
    }

    fn drain(pool: &Pool) {
        loop {
            let job = pool.lock().next(|_| true);
            match job {
                Some((job, _)) => job(),
                None => break,
            }
        }
    }

    fn queued(id: usize, large: bool, wanted: u32, job: Job) -> Queued {
        Queued { id, large, wanted: Arc::new(AtomicU32::new(wanted)), job }
    }

    #[test]
    fn among_jobs_needed_as_much_the_one_wanted_most_recently_runs_first_then_the_first_to_come() {
        let ran = Arc::new(Mutex::new(Vec::new()));
        let job = |name: &'static str| -> Job {
            let ran = ran.clone();
            Box::new(move || ran.lock().unwrap().push(name))
        };
        let mut q = Queue::default();
        q.jobs[Need::Bound as usize].push_back(queued(1, false, 3, job("bound while loading")));
        q.jobs[Need::Bound as usize].push_back(queued(2, false, 9, job("skipped now")));
        q.jobs[Need::Bound as usize].push_back(queued(3, false, 0, job("never skipped")));
        q.jobs[Need::Bound as usize].push_back(queued(4, false, 9, job("skipped now, later")));
        q.jobs[Need::Ahead as usize].push_back(queued(5, false, 0, job("ahead")));
        q.jobs[Need::Blocking as usize].push_back(queued(6, false, 0, job("blocking")));
        while let Some((job, _)) = q.next(|_| true) {
            job();
        }
        assert_eq!(
            *ran.lock().unwrap(),
            ["blocking", "skipped now", "skipped now, later", "bound while loading", "never skipped", "ahead"]
        );
    }

    #[test]
    fn a_large_job_wanted_now_waits_for_memory_at_the_front_while_the_small_ones_wanted_most_recently_run() {
        let ran = Arc::new(Mutex::new(Vec::new()));
        let job = |name: &'static str| -> Job {
            let ran = ran.clone();
            Box::new(move || ran.lock().unwrap().push(name))
        };
        let mut q = Queue::default();
        q.jobs[Need::Bound as usize].push_back(queued(1, false, 2, job("small, stale")));
        q.jobs[Need::Bound as usize].push_back(queued(2, true, 9, job("large, now")));
        q.jobs[Need::Bound as usize].push_back(queued(3, false, 8, job("small, recent")));
        let (job, large) = q.next(|_| false).expect("a small one");
        assert!(!large);
        job();
        let (job, large) = q.next(|_| true).expect("room now");
        assert!(large);
        job();
        assert_eq!(*ran.lock().unwrap(), ["small, recent", "large, now"]);
        let mut asked = false;
        let (job, _) = q
            .next(|_| {
                asked = true;
                true
            })
            .expect("the last");
        job();
        assert!(!asked, "memory is asked only for a large pick");
    }

    #[test]
    fn small_dispatches_wait_up_to_the_setting_and_0_waits_for_none() {
        assert!(waits_for_dispatch(96) && waits_for_dispatch(512) && !waits_for_dispatch(513));
        set_wait_dispatches(0);
        assert!(!waits_for_dispatch(96));
        set_wait_dispatches(512);
    }

    #[test]
    fn a_skipped_bind_marks_its_job_wanted_now() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let made = Pending::make_with(true, Need::Ahead, move || gate.lock().unwrap().recv().unwrap());
        assert_eq!(made.0.wanted.load(Ordering::Relaxed), 0, "nothing skipped for it yet");
        assert_eq!(made.try_get(), None);
        let wanted = made.0.wanted.load(Ordering::Relaxed);
        assert!(wanted >= 1 && wanted <= now_s(), "{wanted}");
        go.send(()).unwrap();
        while made.try_get().is_none() {
            std::thread::yield_now();
        }
    }

    #[test]
    fn a_compile_a_running_job_comes_to_goes_first_among_its_need_and_waits_queued_when_large() {
        let pool = Pool::new("test.next");
        let ran = Arc::new(Mutex::new(Vec::new()));
        let job = |name: &'static str| -> Job {
            let ran = ran.clone();
            Box::new(move || ran.lock().unwrap().push(name))
        };
        let build_wanted = Arc::new(AtomicU32::new(7));
        pool.submit(1, Need::Bound, false, false, Arc::new(AtomicU32::new(7)), job("other build"));
        pool.submit(2, Need::Bound, false, true, build_wanted.clone(), job("its compile"));
        pool.submit(3, Need::Bound, true, true, build_wanted.clone(), job("a large compile"));
        let mut q = pool.lock();
        while let Some((job, large)) = q.next(|_| false) {
            assert!(!large);
            job();
        }
        assert_eq!(*ran.lock().unwrap(), ["its compile", "other build"], "first among those wanted as recently");
        assert_eq!(q.large(), 1, "the large one waits in the queue, not on a thread");
    }

    #[test]
    fn a_large_job_held_for_memory_stays_queued_and_the_threads_take_the_jobs_behind_it() {
        let ran = Arc::new(Mutex::new(Vec::new()));
        let job = |name: &'static str| -> Job {
            let ran = ran.clone();
            Box::new(move || ran.lock().unwrap().push(name))
        };
        let mut q = Queue::default();
        q.jobs[Need::Ahead as usize].push_back(queued(1, true, 0, job("large ahead")));
        q.jobs[Need::Bound as usize].push_back(queued(2, true, 0, job("large bound")));
        q.jobs[Need::Ahead as usize].push_back(queued(3, false, 0, job("small ahead")));
        q.jobs[Need::Bound as usize].push_back(queued(4, false, 0, job("small bound")));
        let asked = std::cell::Cell::new(0);
        let no_room = |_| {
            asked.set(asked.get() + 1);
            false
        };
        while let Some((job, large)) = q.next(no_room) {
            assert!(!large);
            job();
        }
        assert_eq!(*ran.lock().unwrap(), ["small bound", "small ahead"], "the small ones, most needed first");
        assert_eq!(q.large(), 2, "the large ones stay queued");
        assert_eq!(asked.get(), 3, "memory asked once a pick that passes a large job");
        let (job, large) = q.next(|_| true).expect("room now");
        assert!(large);
        job();
        assert_eq!(ran.lock().unwrap().last(), Some(&"large bound"), "the most needed large one first");
    }

    #[test]
    fn a_compile_is_taken_to_peak_at_its_dxil_times_the_most_measured_and_small_ones_start_without_waiting() {
        assert_eq!(peak_of(0), PEAK_LEAST);
        assert_eq!(peak_of(100 << 10), 540 * (100 << 10));
        let _gate = gate_state();
        assert!(try_admit(LARGE_DXIL - 1).is_some_and(|a| a.large.is_none()), "no sampler in tests, so its peak fits");
    }

    #[test]
    fn large_compiles_take_at_most_half_the_compile_threads() {
        let _gate = gate_state();
        let was = CONFIGURED.swap(4, Ordering::Relaxed);
        let two = [LargeSlot::take(Need::Bound as u8), LargeSlot::take(Need::Bound as u8)];
        assert!(two.iter().all(Option::is_some), "no sampler in tests, so memory holds them");
        assert!(LargeSlot::take(Need::Bound as u8).is_none(), "a third would leave fewer than half the threads to ordinary pipelines");
        drop(two);
        CONFIGURED.store(1, Ordering::Relaxed);
        let one = LargeSlot::take(Need::Bound as u8);
        assert!(one.is_some(), "one always runs");
        assert!(LargeSlot::take(Need::Bound as u8).is_none());
        drop(one);
        CONFIGURED.store(was, Ordering::Relaxed);
        assert_eq!(LARGE.lock().unwrap().running, 0);
    }

    #[test]
    fn a_job_the_pool_starts_as_large_passes_its_own_admit_at_once() {
        let _gate = gate_state();
        let slot = LargeSlot::take(Need::Bound as u8).expect("no sampler in tests, so memory holds it");
        assert_eq!(LARGE.lock().unwrap().running, 1);
        PRE_ADMITTED.set(true);
        let admitted = admit_unless(LARGE_DXIL, || panic!("never waits"));
        assert!(admitted.as_ref().is_some_and(|a| a.large.is_none()), "its place is the pool's");
        PRE_ADMITTED.set(false);
        drop((admitted, slot));
        assert_eq!(LARGE.lock().unwrap().running, 0);
    }

    #[test]
    fn a_large_compile_starts_while_available_memory_holds_each_running_ones_peak_and_its_own() {
        assert!(room(0, 0), "one always runs");
        assert!(!room(MEMORY_FLOOR, 1));
        assert!(room(MEMORY_FLOOR + 2 * LARGE_PEAK, 1), "two peaks above the floor");
        assert!(!room(MEMORY_FLOOR + 2 * LARGE_PEAK, 2));
        assert!(!room(MEMORY_FLOOR + 10 * LARGE_PEAK - 1, 9), "below by a byte");
    }

    #[test]
    fn a_large_compile_for_the_present_needs_only_its_own_peak_and_the_rest_leave_one_free_for_it() {
        use Start::*;
        assert_eq!((room_at(0, 0, false, false), room_at(0, 0, true, true)), (Some(Beside), Some(Beside)), "one always runs");
        assert_eq!(room_at(MEMORY_FLOOR + LARGE_PEAK, 6, true, false), Some(OnOwnPeak), "one peak above the floor, however many run");
        assert_eq!(room_at(MEMORY_FLOOR + LARGE_PEAK, 6, true, true), None, "but one at a time: the reading doesn't show the first yet");
        assert_eq!(room_at(MEMORY_FLOOR + 7 * LARGE_PEAK, 6, true, true), Some(Beside), "beside them all, as before");
        assert_eq!(room_at(MEMORY_FLOOR + LARGE_PEAK - 1, 1, true, false), None, "below by a byte");
        assert_eq!(room_at(MEMORY_FLOOR + 2 * LARGE_PEAK, 1, false, false), None, "its own and the running one's, none for the present");
        assert_eq!(room_at(MEMORY_FLOOR + 3 * LARGE_PEAK, 1, false, false), Some(Beside));
    }

    #[test]
    fn only_one_large_compile_at_a_time_runs_on_its_own_peak() {
        let mut large = Large { running: 6, on_own_peak: false, waiting: Vec::new() };
        large.begin(Start::OnOwnPeak);
        assert!(large.on_own_peak);
        assert_eq!(
            room_at(MEMORY_FLOOR + LARGE_PEAK, large.running, true, large.on_own_peak),
            None,
            "the same reading lets no second one in"
        );
        large.begin(Start::Beside);
        large.end(Start::Beside);
        assert!(large.on_own_peak, "another's end leaves it");
        large.end(Start::OnOwnPeak);
        assert_eq!((large.running, large.on_own_peak), (6, false));
    }

    #[test]
    fn a_large_compile_for_the_present_may_go_one_past_the_cap() {
        let _gate = gate_state();
        let was = CONFIGURED.swap(4, Ordering::Relaxed);
        let two = [LargeSlot::take(Need::Blocking as u8), LargeSlot::take(Need::Blocking as u8)];
        assert!(two.iter().all(Option::is_some), "no sampler in tests, so memory holds them");
        assert!(LargeSlot::take(Need::Blocking as u8).is_none(), "a draw's own wait stays under the cap");
        let present = LargeSlot::take(Level::feeds(0).0);
        assert!(present.is_some(), "the present's goes one past it");
        assert!(LargeSlot::take(Level::feeds(0).0).is_none(), "and only one");
        drop((two, present));
        CONFIGURED.store(was, Ordering::Relaxed);
        assert_eq!(LARGE.lock().unwrap().running, 0);
    }

    #[test]
    fn only_a_large_compile_takes_a_place_among_the_large_ones() {
        let _gate = gate_state();
        let large = || LARGE.lock().unwrap().running;
        let small = admit(LARGE_DXIL - 1);
        assert_eq!(large(), 0);
        let big = admit(LARGE_DXIL);
        assert_eq!(large(), 1);
        drop((small, big));
        assert_eq!(large(), 0);
    }

    #[test]
    fn each_compile_admitted_counts_running_for_the_telemetry_until_it_ends() {
        let small = admit(LARGE_DXIL - 1);
        let id = small.id;
        assert!(running().started.contains_key(&id));
        let told = xsemu_telemetry::gpu::compiles();
        assert!(told.running >= 1 && told.oldest.is_some(), "told to the telemetry: {told:?}");
        assert!(gate().contains("compiling (longest"), "{}", gate());
        drop(small);
        assert!(!running().started.contains_key(&id), "and no longer once it ends");
    }

    #[test]
    fn a_large_compile_waiting_for_memory_gives_up_when_told_and_leaves_the_gate_as_it_found_it() {
        let _gate = gate_state();
        static BLOCKED: AtomicU8 = AtomicU8::new(Need::Blocking as u8);
        let ahead = AtomicU8::new(Need::Ahead as u8);
        let ahead_of_me = &BLOCKED as *const AtomicU8 as usize;
        LARGE.lock().unwrap().waiting.push(ahead_of_me);
        let _job = Needed::enter(&ahead);
        let asked = std::cell::Cell::new(0);
        let admitted = admit_unless(LARGE_DXIL, || {
            asked.set(asked.get() + 1);
            asked.get() == 2
        });
        assert!(admitted.is_none() && asked.get() == 2, "waits behind the blocked draw's compile, then gives up");
        let mut large = LARGE.lock().unwrap();
        assert_eq!(large.waiting.iter().filter(|&&w| w == ahead_of_me).count(), 1, "only its own place taken back");
        large.waiting.retain(|&w| w != ahead_of_me);
    }

    #[test]
    fn a_large_compile_waits_for_the_waiting_ones_needed_more() {
        let (ahead, bound, blocking) = (Need::Ahead as u8, Need::Bound as u8, Need::Blocking as u8);
        assert!(first(ahead, [ahead, ahead].into_iter()), "as needed as the rest: any of them");
        assert!(!first(ahead, [ahead, bound].into_iter()), "one a skipped draw bound goes first");
        assert!(first(blocking, [ahead, bound, blocking].into_iter()));
    }

    #[test]
    fn a_wait_runs_out_once_and_its_value_is_then_answered_without_waiting_until_made() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let pending = Pending::make_with(true, Need::Ahead, move || gate.lock().unwrap().recv().unwrap());
        let gave_up = STATS.gave_up.load(Ordering::Relaxed);
        let started = Instant::now();
        assert!(pending.get_within(Some(Duration::from_millis(30)), Need::Blocking.into()).is_none());
        assert!(started.elapsed() >= Duration::from_millis(30), "waited its limit");
        assert_eq!(pending.0.need.load(Ordering::Relaxed), Need::Blocking as u8, "its job still first");
        assert!(STATS.gave_up.load(Ordering::Relaxed) > gave_up, "counted");
        let again = Instant::now();
        assert!(pending.get_within(Some(Duration::from_secs(10)), Need::Blocking.into()).is_none());
        assert!(again.elapsed() < Duration::from_secs(5), "not waited for again");
        go.send(()).unwrap();
        while pending.try_get().is_none() {
            std::thread::yield_now();
        }
        assert!(pending.get_within(Some(Duration::from_millis(30)), Need::Blocking.into()).is_some(), "made: answered");
        let quick = Pending::make_with(true, Need::Ahead, || 7);
        assert_eq!(quick.get_within(Some(Duration::from_secs(10)), Need::Blocking.into()), Some(&7), "made within the limit: waited for");
    }

    #[test]
    fn a_frames_waits_stop_at_its_budget_and_the_next_frame_has_it_whole() {
        let budget = Budget::new(25_000);
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let pending = Pending::make_with(true, Need::Ahead, move || gate.lock().unwrap().recv().unwrap());
        let limit = Some(Duration::from_secs(10));
        let started = Instant::now();
        assert!(pending.get_within_budget(limit, Need::Blocking.into(), &budget).is_none());
        let waited = started.elapsed();
        assert!(waited >= Duration::from_millis(25) && waited < Duration::from_secs(5), "waited the budget, not the limit: {waited:?}");
        assert_eq!(pending.0.need.load(Ordering::Relaxed), Need::Blocking as u8, "its job first all the same");
        assert!(!pending.0.gave_up.load(Ordering::Relaxed), "a spent budget doesn't give up on the pipeline");
        assert!(budget.spent.load(Ordering::Relaxed));
        let again = Instant::now();
        assert!(pending.get_within_budget(limit, Need::Blocking.into(), &budget).is_none());
        assert!(again.elapsed() < Duration::from_millis(20), "the frame's budget is spent: skipped at once");
        budget.renew();
        assert_eq!(budget.left(), Some(Duration::from_millis(25)), "the next frame's whole");
        go.send(()).unwrap();
        assert!(pending.get_within_budget(limit, Need::Blocking.into(), &budget).is_some(), "waited for within it");
        assert!(Budget::new(0).left().is_none(), "0: no budget");
    }

    #[test]
    fn waits_at_once_share_the_frames_budget_and_one_across_a_present_is_settled_against_its_own_frame() {
        let budget = Budget::new(8_000);
        let limit = Duration::from_millis(100);
        let (first, frame) = budget.reserve(limit);
        let (second, _) = budget.reserve(limit);
        assert_eq!((first, second), (Duration::from_millis(8), Duration::ZERO), "the second waiter finds it taken");
        budget.settle(frame, first, Duration::from_millis(3));
        assert_eq!(budget.left(), Some(Duration::from_millis(5)), "what the first didn't use comes back");
        let (third, frame) = budget.reserve(limit);
        assert_eq!(third, Duration::from_millis(5));
        budget.renew();
        budget.settle(frame, third, Duration::from_millis(9));
        assert_eq!(budget.left(), Some(Duration::from_millis(8)), "a wait across a present leaves the next frame's whole");
        assert_eq!(Budget::new(0).reserve(limit), (limit, None), "no budget: the wait's own limit");
    }

    #[test]
    fn a_job_says_its_need_as_it_is_raised_and_a_compile_outside_one_counts_as_blocking() {
        assert_eq!(need_at(NEED.get()), Need::Blocking as u8);
        let (tell, told) = mpsc::channel();
        let _pending = Pending::make_with(true, Need::Ahead, move || tell.send(need_at(NEED.get())).unwrap());
        assert_eq!(told.recv().unwrap(), Need::Ahead as u8, "nothing waits on it, so it's still needed ahead");
        let need = AtomicU8::new(Need::Ahead as u8);
        let entered = Needed::enter(&need);
        assert_eq!(need_at(NEED.get()), Need::Ahead as u8);
        need.fetch_max(Need::Bound as u8, Ordering::Relaxed);
        assert_eq!(need_at(NEED.get()), Need::Bound as u8, "raised while it waits");
        drop(entered);
        assert_eq!(NEED.get(), 0, "and none once the job is done");
    }

    #[test]
    fn analysis_runs_on_its_own_thread_while_every_compile_thread_is_busy() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Arc::new(Mutex::new(gate));
        let busy: Vec<_> = (0..threads())
            .map(|_| {
                let gate = gate.clone();
                Pending::make_with(true, Need::Blocking, move || gate.lock().unwrap().recv().unwrap())
            })
            .collect();
        let found = Pending::make_on(true, Lane::Analysis, Need::Bound, || std::thread::current().name().map(str::to_owned));
        let started = Instant::now();
        while found.try_get().is_none() {
            assert!(started.elapsed().as_secs() < 10, "the analysis waited behind the compile threads");
            std::thread::yield_now();
        }
        assert!(found.get().as_deref().is_some_and(|name| name.starts_with("gpu.analyze-")), "{:?}", found.get());
        busy.iter().for_each(|_| go.send(()).unwrap());
        for b in &busy {
            b.get();
        }
    }

    #[test]
    fn a_translation_on_the_lane_runs_while_every_compile_thread_is_busy_and_its_compile_queues_on_the_pool() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Arc::new(Mutex::new(gate));
        let busy: Vec<_> = (0..threads())
            .map(|_| {
                let gate = gate.clone();
                Pending::make_with(true, Need::Blocking, move || gate.lock().unwrap().recv().unwrap())
            })
            .collect();
        let translated = Pending::make_on(true, Lane::Analysis, Need::Bound, || {
            let here = std::thread::current().name().map(str::to_owned);
            let compiled = Pending::make_gated_next_with(true, 0, || std::thread::current().name().map(str::to_owned));
            (here, compiled)
        });
        let started = Instant::now();
        while translated.try_get().is_none() {
            assert!(started.elapsed().as_secs() < 10, "the translation waited behind the compile threads");
            std::thread::yield_now();
        }
        let (here, compiled) = translated.get();
        busy.iter().for_each(|_| go.send(()).unwrap());
        assert!(here.as_deref().is_some_and(|name| name.starts_with("gpu.analyze-")), "{here:?}");
        assert!(compiled.get().as_deref().is_some_and(|name| name.starts_with("gpu.compile-")), "{:?}", compiled.get());
        for b in &busy {
            b.get();
        }
    }

    #[test]
    fn a_burst_of_analyses_runs_side_by_side_on_the_lanes_threads() {
        set_analysis_threads(3);
        let _ = pool_of(Lane::Analysis);
        set_analysis_threads(3);
        let met = Arc::new(std::sync::Barrier::new(3));
        let found: Vec<_> = (0..3)
            .map(|_| {
                let met = met.clone();
                Pending::make_on(true, Lane::Analysis, Need::Bound, move || met.wait())
            })
            .collect();
        let started = Instant::now();
        while found.iter().any(|f| f.try_get().is_none()) {
            assert!(started.elapsed().as_secs() < 10, "the analyses ran one after another");
            std::thread::yield_now();
        }
        set_analysis_threads(0);
    }

    #[test]
    fn a_promoted_job_runs_next() {
        let pool = Pool::new("gpu.test");
        let ran = Arc::new(Mutex::new(Vec::new()));
        for id in 1..=3 {
            let ran = ran.clone();
            pool.submit(id, Need::Ahead, false, false, Arc::default(), Box::new(move || ran.lock().unwrap().push(id)));
        }
        pool.promote(3, Need::Bound);
        pool.promote(9, Need::Bound);
        drain(&pool);
        assert_eq!(*ran.lock().unwrap(), [3, 1, 2]);
    }

    #[test]
    fn what_a_draw_blocks_on_runs_first_then_what_it_bound_then_what_was_made_ahead_each_in_order() {
        let pool = Pool::new("gpu.test");
        let ran = Arc::new(Mutex::new(Vec::new()));
        let needs = [(1, Need::Ahead), (2, Need::Bound), (3, Need::Ahead), (4, Need::Bound), (5, Need::Ahead), (6, Need::Blocking)];
        for (id, need) in needs {
            let ran = ran.clone();
            pool.submit(id, need, false, false, Arc::default(), Box::new(move || ran.lock().unwrap().push(id)));
        }
        pool.promote(5, Need::Bound);
        pool.promote(4, Need::Blocking);
        pool.promote(6, Need::Bound);
        drain(&pool);
        assert_eq!(*ran.lock().unwrap(), [6, 4, 2, 5, 1, 3], "a job is never moved down, and each moves behind its peers");
    }

    #[test]
    fn jobs_for_what_feeds_the_present_run_before_every_other_nearest_first_and_a_newly_marked_one_moves_up() {
        let pool = Pool::new("gpu.test");
        let ran = Arc::new(Mutex::new(Vec::new()));
        let levels = [
            (1, Level::from(Need::Blocking)),
            (2, Need::Bound.into()),
            (3, Level::feeds(2)),
            (4, Level::feeds(0)),
            (5, Need::Blocking.into()),
            (6, Need::Ahead.into()),
            (7, Level::feeds(super::super::feeds::DEEPEST + 3)),
        ];
        for (id, level) in levels {
            let ran = ran.clone();
            pool.submit(id, level, false, false, Arc::default(), Box::new(move || ran.lock().unwrap().push(id)));
        }
        pool.promote(5, Level::feeds(1));
        pool.promote(4, Need::Blocking);
        drain(&pool);
        assert_eq!(*ran.lock().unwrap(), [4, 5, 3, 7, 1, 2, 6], "nearest first, a newly marked job moved up, none moved down");
        assert!(Level::feeds(0) > Level::feeds(1) && Level::feeds(super::super::feeds::DEEPEST) > Need::Blocking.into());
    }

    #[test]
    fn a_large_job_feeding_the_present_held_for_memory_holds_back_no_small_one() {
        let ran = Arc::new(Mutex::new(Vec::new()));
        let job = |name: &'static str| -> Job {
            let ran = ran.clone();
            Box::new(move || ran.lock().unwrap().push(name))
        };
        let mut q = Queue::default();
        q.jobs[Level::feeds(0).0 as usize].push_back(queued(1, true, 0, job("large, feeds 0")));
        q.jobs[Level::feeds(1).0 as usize].push_back(queued(2, false, 0, job("small, feeds 1")));
        q.jobs[Need::Blocking as usize].push_back(queued(3, false, 0, job("small, blocking")));
        while let Some((job, large)) = q.next(|_| false) {
            assert!(!large);
            job();
        }
        assert_eq!(*ran.lock().unwrap(), ["small, feeds 1", "small, blocking"]);
        let (job, large) = q.next(|_| true).expect("room now");
        assert!(large);
        job();
        assert_eq!(ran.lock().unwrap().last(), Some(&"large, feeds 0"));
    }

    #[test]
    fn a_wait_for_a_call_that_feeds_the_present_raises_its_job_to_that_level_and_no_wait_lowers_it() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let pending = Pending::make_with(true, Need::Ahead, move || gate.lock().unwrap().recv().unwrap());
        let budget = Budget::new(0);
        assert!(pending.get_within_budget(Some(Duration::from_millis(2)), Level::feeds(1), &budget).is_none());
        assert_eq!(pending.0.need.load(Ordering::Relaxed), Level::feeds(1).0);
        assert!(pending.get_within_budget(Some(Duration::from_millis(2)), Level::feeds(0), &budget).is_none());
        assert_eq!(pending.0.need.load(Ordering::Relaxed), Level::feeds(0).0, "raised again though its wait gave up");
        assert!(pending.get_within_budget(Some(Duration::from_millis(2)), Need::Blocking.into(), &budget).is_none());
        assert_eq!(pending.try_get(), None);
        assert_eq!(pending.0.need.load(Ordering::Relaxed), Level::feeds(0).0, "never lowered");
        go.send(()).unwrap();
        while pending.try_get().is_none() {
            std::thread::yield_now();
        }
    }

    #[test]
    fn the_pool_grows_and_shrinks_between_jobs() {
        let pool: &'static Pool = Box::leak(Box::new(Pool::new("gpu.test")));
        assert_eq!(pool.resize(3), 3);
        let (go, gate) = mpsc::channel::<()>();
        let gate = Arc::new(Mutex::new(gate));
        let (done, finished) = mpsc::channel::<()>();
        for id in 0..3 {
            let (gate, done) = (gate.clone(), done.clone());
            pool.submit(
                id,
                Need::Ahead,
                false,
                false,
                Arc::default(),
                Box::new(move || {
                    gate.lock().unwrap().recv().unwrap();
                    done.send(()).unwrap();
                }),
            );
        }
        while pool.busy.load(Ordering::SeqCst) < 1 {
            std::thread::yield_now();
        }
        assert_eq!(pool.resize(1), 1, "the extra threads stop once their job is done");
        for _ in 0..3 {
            go.send(()).unwrap();
            finished.recv().unwrap();
        }
        while pool.lock().threads > 1 || pool.busy.load(Ordering::SeqCst) > 0 {
            std::thread::yield_now();
        }
        assert_eq!(pool.resize(4), 4);
        assert_eq!(pool.lock().started, 6, "each thread started has a number of its own");
    }

    #[test]
    fn the_setting_names_the_reserve() {
        let def = crate::SETTINGS.iter().find(|d| d.id == "gpu.compile_threads").expect("the setting");
        assert!(def.help.contains(&format!("less {RESERVE} ")), "{}", def.help);
    }

    #[test]
    fn a_job_reports_where_it_is_and_its_driver_compile() {
        let (step, steps) = mpsc::channel::<()>();
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let made = Pending::make_with(true, Need::Ahead, move || {
            step.send(()).unwrap();
            gate.lock().unwrap().recv().unwrap();
            job_at(Progress::DriverCompile);
            step.send(()).unwrap();
            gate.lock().unwrap().recv().unwrap();
            7
        });
        steps.recv().unwrap();
        assert_eq!(made.progress(), Progress::Running);
        go.send(()).unwrap();
        steps.recv().unwrap();
        assert_eq!(made.progress(), Progress::DriverCompile);
        go.send(()).unwrap();
        while made.try_get().is_none() {
            std::thread::yield_now();
        }
        job_at(Progress::MemoryGate);
        assert_eq!(made.progress(), Progress::DriverCompile, "a thread outside a job tells no job");
        assert_eq!(Pending::ready(1).progress(), Progress::Running, "made already");
    }

    #[test]
    fn try_get_never_waits() {
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let made = Pending::make_with(true, Need::Ahead, move || {
            gate.lock().unwrap().recv().unwrap();
            5
        });
        assert_eq!(made.try_get(), None, "still being made");
        assert_eq!(made.0.need.load(Ordering::Relaxed), Need::Bound as u8, "moved ahead of what was made ahead");
        go.send(()).unwrap();
        while made.try_get().is_none() {
            std::thread::yield_now();
        }
        assert_eq!(made.try_get(), Some(&5));
    }

    #[test]
    fn a_key_held_is_made_once_and_made_again_once_nothing_holds_it() {
        let shared = Shared::default();
        let makes = AtomicUsize::new(0);
        let make = |v: u32| {
            makes.fetch_add(1, Ordering::Relaxed);
            Pending::ready(v)
        };
        let first = shared.share([1; 16], || make(1));
        let again = shared.share([1; 16], || make(2));
        let other = shared.share([2; 16], || make(3));
        assert_eq!((first.get(), again.get(), other.get()), (&1, &1, &3));
        assert!(Arc::ptr_eq(&first.0, &again.0), "one value for one key");
        assert_eq!(makes.load(Ordering::Relaxed), 2);
        drop((first, again));
        assert_eq!(shared.share([1; 16], || make(4)).get(), &4, "nothing held it, so it is made again");
        assert_eq!(makes.load(Ordering::Relaxed), 3);
    }

    #[test]
    fn a_value_being_made_answers_the_asks_that_come_meanwhile() {
        let shared = Shared::default();
        let (go, gate) = mpsc::channel::<()>();
        let gate = Mutex::new(gate);
        let made = shared.share([7; 16], || {
            Pending::make_with(true, Need::Bound, move || {
                gate.lock().unwrap().recv().unwrap();
                9
            })
        });
        let again = shared.share([7; 16], || unreachable!("held while it is made"));
        assert_eq!(again.try_get(), None);
        go.send(()).unwrap();
        assert_eq!((made.get(), again.get()), (&9, &9));
    }

    #[test]
    fn an_ask_that_comes_while_the_first_is_still_making_its_value_waits_for_it() {
        let shared = Arc::new(Shared::default());
        let (entered, in_make) = mpsc::channel::<()>();
        let (go, gate) = mpsc::channel::<()>();
        let first = {
            let shared = shared.clone();
            std::thread::spawn(move || {
                shared.share([5; 16], move || {
                    entered.send(()).unwrap();
                    gate.recv().unwrap();
                    Pending::ready(11)
                })
            })
        };
        in_make.recv().unwrap();
        let second = {
            let shared = shared.clone();
            std::thread::spawn(move || shared.share([5; 16], || unreachable!("the first ask claimed the key")))
        };
        std::thread::sleep(std::time::Duration::from_millis(20));
        go.send(()).unwrap();
        let (first, second) = (first.join().unwrap(), second.join().unwrap());
        assert!(Arc::ptr_eq(&first.0, &second.0));
        assert_eq!(second.get(), &11);
    }

    #[test]
    fn a_make_that_never_returns_leaves_the_key_to_the_next_ask() {
        let shared = Shared::default();
        let unwound = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| shared.share([6; 16], || panic!("no value"))));
        assert!(unwound.is_err());
        assert_eq!(shared.share([6; 16], || Pending::ready(3)).get(), &3);
    }

    #[test]
    fn keys_nothing_holds_are_let_go_as_the_map_grows() {
        let shared = Shared::default();
        let kept: Vec<_> = (0..4u8).map(|k| shared.share([k; 16], || Pending::ready(k))).collect();
        for k in 4..=200u8 {
            drop(shared.share([k; 16], || Pending::ready(k)));
        }
        let held = shared.held.lock().unwrap().len();
        assert!(held < 100, "{held} keys kept for 4 values held");
        assert!(kept.iter().all(|p| shared.share([*p.get(); 16], || unreachable!()).get() == p.get()));
    }
}
