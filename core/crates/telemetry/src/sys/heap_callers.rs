//! With `XSEMU_HEAP_CENSUS` set, which host module holds the process heap's blocks: each loaded module's imports of
//! the heap's allocate, reallocate and free functions are pointed at counters of their own, one slot per module, that
//! call the host's functions and count the live bytes by `HeapSize`. Blocks a module allocated before it was counted
//! and frees afterwards are subtracted without having been added, so a module's live figure can run low.

use std::ffi::c_void;
use std::sync::Mutex;
use std::sync::atomic::{AtomicI64, AtomicUsize, Ordering::Relaxed};

use windows::Win32::Foundation::{HANDLE, HMODULE};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::System::Memory::{PAGE_PROTECTION_FLAGS, PAGE_READWRITE, VirtualProtect};
use windows::Win32::System::ProcessStatus::{EnumProcessModules, GetModuleBaseNameW};
use windows::Win32::System::Threading::GetCurrentProcess;

const SLOTS: usize = 64;
const LARGE: usize = 512 << 10;

type Alloc = unsafe extern "system" fn(HANDLE, u32, usize) -> *mut c_void;
type Realloc = unsafe extern "system" fn(HANDLE, u32, *mut c_void, usize) -> *mut c_void;
type FreeBool = unsafe extern "system" fn(HANDLE, u32, *mut c_void) -> i32;
type FreeByte = unsafe extern "system" fn(HANDLE, u32, *mut c_void) -> u8;
type Size = unsafe extern "system" fn(HANDLE, u32, *const c_void) -> usize;

struct Slot {
    alloc: AtomicUsize,
    realloc: AtomicUsize,
    free_bool: AtomicUsize,
    free_byte: AtomicUsize,
    live: AtomicI64,
    large_live: AtomicI64,
    large: AtomicI64,
    total: AtomicI64,
}

#[allow(clippy::declare_interior_mutable_const, reason = "the array's initializer")]
const SLOT: Slot = Slot {
    alloc: AtomicUsize::new(0),
    realloc: AtomicUsize::new(0),
    free_bool: AtomicUsize::new(0),
    free_byte: AtomicUsize::new(0),
    live: AtomicI64::new(0),
    large_live: AtomicI64::new(0),
    large: AtomicI64::new(0),
    total: AtomicI64::new(0),
};

static TABLE: [Slot; SLOTS] = [SLOT; SLOTS];
/// The modules counted, by slot: their bases and names.
static MODULES: Mutex<Vec<(usize, String)>> = Mutex::new(Vec::new());
static SIZE: AtomicUsize = AtomicUsize::new(0);

thread_local! {
    /// The heap bytes the counted modules hold that this thread allocated, less those it freed, and their most since
    /// the last [`mark`].
    static HERE: std::cell::Cell<(i64, i64)> = const { std::cell::Cell::new((0, 0)) };
}

fn here(delta: i64) {
    let _ = HERE.try_with(|h| {
        let (live, peak) = h.get();
        let live = live + delta;
        h.set((live, peak.max(live)));
    });
}

/// This thread's counted heap bytes now, the start of a span whose most [`peak_since`] gives; `None` until the
/// modules are counted.
pub(crate) fn mark() -> Option<i64> {
    if MODULES.lock().unwrap_or_else(|e| e.into_inner()).is_empty() {
        return None;
    }
    HERE.try_with(|h| {
        let (live, _) = h.get();
        h.set((live, live));
        live
    })
    .ok()
}

/// The most this thread's counted heap bytes rose above `start` since its [`mark`].
pub(crate) fn peak_since(start: i64) -> u64 {
    HERE.try_with(|h| (h.get().1 - start).max(0) as u64).unwrap_or(0)
}

/// How far this thread's counted heap bytes are above `start` now: what it kept.
pub(crate) fn kept_since(start: i64) -> i64 {
    HERE.try_with(|h| h.get().0 - start).unwrap_or(0)
}

fn size(heap: HANDLE, p: *const c_void) -> usize {
    let f = SIZE.load(Relaxed);
    if p.is_null() || f == 0 {
        return 0;
    }
    // SAFETY: the host's HeapSize, on a live block of `heap`.
    let n = unsafe { std::mem::transmute::<usize, Size>(f)(heap, 0, p) };
    if n == usize::MAX { 0 } else { n }
}

impl Slot {
    fn add(&self, n: usize) {
        here(n as i64);
        self.live.fetch_add(n as i64, Relaxed);
        self.total.fetch_add(n as i64, Relaxed);
        if n >= LARGE {
            self.large_live.fetch_add(n as i64, Relaxed);
            self.large.fetch_add(1, Relaxed);
        }
    }

    fn sub(&self, n: usize) {
        here(-(n as i64));
        self.live.fetch_sub(n as i64, Relaxed);
        if n >= LARGE {
            self.large_live.fetch_sub(n as i64, Relaxed);
            self.large.fetch_sub(1, Relaxed);
        }
    }
}

unsafe extern "system" fn alloc<const I: usize>(heap: HANDLE, flags: u32, n: usize) -> *mut c_void {
    // SAFETY: the host's function this slot replaced.
    let p = unsafe { std::mem::transmute::<usize, Alloc>(TABLE[I].alloc.load(Relaxed))(heap, flags, n) };
    TABLE[I].add(size(heap, p));
    p
}

unsafe extern "system" fn realloc<const I: usize>(heap: HANDLE, flags: u32, p: *mut c_void, n: usize) -> *mut c_void {
    let before = size(heap, p);
    // SAFETY: the host's function this slot replaced.
    let r = unsafe { std::mem::transmute::<usize, Realloc>(TABLE[I].realloc.load(Relaxed))(heap, flags, p, n) };
    if !r.is_null() {
        TABLE[I].sub(before);
        TABLE[I].add(size(heap, r));
    }
    r
}

unsafe extern "system" fn free_bool<const I: usize>(heap: HANDLE, flags: u32, p: *mut c_void) -> i32 {
    let before = size(heap, p);
    // SAFETY: the host's function this slot replaced.
    let ok = unsafe { std::mem::transmute::<usize, FreeBool>(TABLE[I].free_bool.load(Relaxed))(heap, flags, p) };
    if ok != 0 {
        TABLE[I].sub(before);
    }
    ok
}

unsafe extern "system" fn free_byte<const I: usize>(heap: HANDLE, flags: u32, p: *mut c_void) -> u8 {
    let before = size(heap, p);
    // SAFETY: the host's function this slot replaced.
    let ok = unsafe { std::mem::transmute::<usize, FreeByte>(TABLE[I].free_byte.load(Relaxed))(heap, flags, p) };
    if ok != 0 {
        TABLE[I].sub(before);
    }
    ok
}

macro_rules! table {
    ($f:ident, $t:ty; $($i:literal)*) => { [$($f::<$i> as $t as usize),*] };
}
fn wrappers(slot: usize) -> [usize; 4] {
    let a: [usize; SLOTS] = table!(alloc, Alloc; 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60 61 62 63);
    let r: [usize; SLOTS] = table!(realloc, Realloc; 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60 61 62 63);
    let fb: [usize; SLOTS] = table!(free_bool, FreeBool; 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60 61 62 63);
    let fy: [usize; SLOTS] = table!(free_byte, FreeByte; 0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40 41 42 43 44 45 46 47 48 49 50 51 52 53 54 55 56 57 58 59 60 61 62 63);
    [a[slot], r[slot], fb[slot], fy[slot]]
}

/// What an import of this name is: allocate, reallocate, free returning BOOL, or free returning BOOLEAN.
fn kind(name: &[u8]) -> Option<usize> {
    match name {
        b"HeapAlloc" | b"RtlAllocateHeap" => Some(0),
        b"HeapReAlloc" | b"RtlReAllocateHeap" => Some(1),
        b"HeapFree" => Some(2),
        b"RtlFreeHeap" => Some(3),
        _ => None,
    }
}

/// Reads a `T` at `base + off`.
///
/// # Safety
/// The bytes are inside a loaded image.
unsafe fn at<T: Copy>(base: usize, off: usize) -> T {
    // SAFETY: as the caller says.
    unsafe { ((base + off) as *const T).read_unaligned() }
}

/// Points the heap imports of the image at `base` at `slot`'s counters; how many it pointed.
///
/// # Safety
/// `base` is a loaded image's base.
unsafe fn redirect(base: usize, slot: usize) -> usize {
    let mine = wrappers(slot);
    let mut pointed = 0;
    // SAFETY: the image's headers and its import directory, as the loader laid them out.
    unsafe {
        let nt = base + at::<u32>(base, 0x3c) as usize;
        if at::<u32>(nt, 0) != 0x4550 || at::<u16>(nt, 0x18) != 0x20b {
            return 0;
        }
        let (rva, len) = (at::<u32>(nt, 0x18 + 112 + 8) as usize, at::<u32>(nt, 0x18 + 112 + 12) as usize);
        if rva == 0 || len == 0 {
            return 0;
        }
        let mut d = base + rva;
        loop {
            let (names, iat) = (at::<u32>(d, 0) as usize, at::<u32>(d, 16) as usize);
            if at::<u32>(d, 12) == 0 || iat == 0 {
                break;
            }
            let (mut n, mut slotp) = (base + if names != 0 { names } else { iat }, base + iat);
            loop {
                let entry = at::<u64>(n, 0);
                if entry == 0 {
                    break;
                }
                if entry >> 63 == 0 {
                    let name = std::ffi::CStr::from_ptr((base + (entry as usize & 0x7fff_ffff) + 2) as *const i8).to_bytes();
                    if let Some(k) = kind(name) {
                        let current = at::<usize>(slotp, 0);
                        if !mine.contains(&current) {
                            let cell = [&TABLE[slot].alloc, &TABLE[slot].realloc, &TABLE[slot].free_bool, &TABLE[slot].free_byte][k];
                            cell.store(current, Relaxed);
                            let mut old = PAGE_PROTECTION_FLAGS::default();
                            if VirtualProtect(slotp as *const c_void, 8, PAGE_READWRITE, &mut old).is_ok() {
                                (slotp as *mut usize).write(mine[k]);
                                let _ = VirtualProtect(slotp as *const c_void, 8, old, &mut old);
                                pointed += 1;
                            }
                        }
                    }
                }
                n += 8;
                slotp += 8;
            }
            d += 20;
        }
    }
    pointed
}

/// Counts the modules loaded since the last call, then the counts by module as one line, the most held first.
pub(crate) fn line() -> String {
    const MB: f64 = 1024.0 * 1024.0;
    if SIZE.load(Relaxed) == 0 {
        // SAFETY: plain lookups of the host's own exports.
        let size = unsafe { GetModuleHandleW(windows::core::w!("kernel32.dll")) }
            .ok()
            .and_then(|k| unsafe { windows::Win32::System::LibraryLoader::GetProcAddress(k, windows::core::s!("HeapSize")) });
        SIZE.store(size.map_or(0, |f| f as usize), Relaxed);
    }
    let mut modules = MODULES.lock().unwrap_or_else(|e| e.into_inner());
    let mut handles = vec![HMODULE::default(); 1024];
    let mut needed = 0u32;
    // SAFETY: fills at most the buffer's bytes.
    if unsafe { EnumProcessModules(GetCurrentProcess(), handles.as_mut_ptr(), (handles.len() * size_of::<HMODULE>()) as u32, &mut needed) }
        .is_ok()
    {
        handles.truncate((needed as usize / size_of::<HMODULE>()).min(handles.len()));
        // SAFETY: a plain query.
        let exe = unsafe { GetModuleHandleW(None) }.map_or(0, |m| m.0 as usize);
        for h in handles {
            let base = h.0 as usize;
            if base == exe || modules.iter().any(|&(b, _)| b == base) || modules.len() >= SLOTS {
                continue;
            }
            let mut name = [0u16; 260];
            // SAFETY: fills at most the buffer.
            let n = unsafe { GetModuleBaseNameW(GetCurrentProcess(), Some(h), &mut name) } as usize;
            let name = String::from_utf16_lossy(&name[..n]).to_ascii_lowercase();
            if matches!(name.as_str(), "ntdll.dll" | "kernel32.dll" | "kernelbase.dll") {
                continue;
            }
            let slot = modules.len();
            // SAFETY: a loaded module's base.
            if unsafe { redirect(base, slot) } > 0 {
                modules.push((base, name));
            }
        }
    }
    let mut rows: Vec<(i64, String)> = modules
        .iter()
        .enumerate()
        .map(|(i, (_, name))| {
            let s = &TABLE[i];
            let live = s.live.load(Relaxed);
            (
                live,
                format!(
                    "{name} {:.0} MB live ({:.0} MB in {} large), {:.0} MB in all",
                    live as f64 / MB,
                    s.large_live.load(Relaxed) as f64 / MB,
                    s.large.load(Relaxed),
                    s.total.load(Relaxed) as f64 / MB
                ),
            )
        })
        .collect();
    rows.sort_unstable_by_key(|a| std::cmp::Reverse(a.0));
    let top: Vec<String> = rows.into_iter().take(8).map(|r| r.1).collect();
    format!("heap callers ({} modules counted): {}", modules.len(), if top.is_empty() { "none yet".into() } else { top.join("; ") })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_block_the_ucrt_allocates_is_counted_under_it() {
        type Malloc = unsafe extern "C" fn(usize) -> *mut c_void;
        type Free = unsafe extern "C" fn(*mut c_void);
        // SAFETY: plain lookups of the UCRT's exports, loaded in every MSVC Rust program.
        let (malloc, free) = unsafe {
            let ucrt = GetModuleHandleW(windows::core::w!("ucrtbase.dll")).unwrap();
            let get = windows::Win32::System::LibraryLoader::GetProcAddress;
            (
                std::mem::transmute::<unsafe extern "system" fn() -> isize, Malloc>(get(ucrt, windows::core::s!("malloc")).unwrap()),
                std::mem::transmute::<unsafe extern "system" fn() -> isize, Free>(get(ucrt, windows::core::s!("free")).unwrap()),
            )
        };
        let mb = |l: &str| -> f64 {
            let at = l.find("ucrtbase.dll ").expect("the UCRT counted") + "ucrtbase.dll ".len();
            l[at..].split(' ').next().unwrap().parse().unwrap()
        };
        let before = mb(&line());
        // SAFETY: the UCRT's malloc and free, in turn.
        unsafe {
            let p = malloc(8 << 20);
            let during = line();
            assert!(mb(&during) >= before + 7.0, "{before} -> {during}");
            free(p);
        }
    }
}
