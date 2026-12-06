//! With `XSEMU_HEAP_CENSUS` set, the title's heap calls, the UCRT's and Win32's, are answered by the host's functions as
//! without it, through counters of the bytes the title holds in them: the title's share of `host.heaps`. A block the
//! host allocated for the title (a UCRT string copy, a system message) and the title frees is subtracted without having
//! been added, so the live figures can run a little low.

use std::ffi::c_void;
use std::sync::OnceLock;
use std::sync::atomic::{AtomicI64, Ordering::Relaxed};

use crate::{Export, Name, host};

const SWITCH: &str = "XSEMU_HEAP_CENSUS";
/// Blocks this large are each an allocation of their own in the host's heap.
const LARGE: usize = 512 << 10;

struct Host {
    malloc: unsafe extern "C" fn(usize) -> *mut c_void,
    calloc: unsafe extern "C" fn(usize, usize) -> *mut c_void,
    realloc: unsafe extern "C" fn(*mut c_void, usize) -> *mut c_void,
    free: unsafe extern "C" fn(*mut c_void),
    msize: unsafe extern "C" fn(*mut c_void) -> usize,
    aligned_malloc: unsafe extern "C" fn(usize, usize) -> *mut c_void,
    aligned_offset_malloc: unsafe extern "C" fn(usize, usize, usize) -> *mut c_void,
    aligned_free: unsafe extern "C" fn(*mut c_void),
    heap_alloc: unsafe extern "system" fn(isize, u32, usize) -> *mut c_void,
    heap_realloc: unsafe extern "system" fn(isize, u32, *mut c_void, usize) -> *mut c_void,
    heap_free: unsafe extern "system" fn(isize, u32, *mut c_void) -> i32,
    heap_size: unsafe extern "system" fn(isize, u32, *const c_void) -> usize,
    local_alloc: unsafe extern "system" fn(u32, usize) -> isize,
    local_free: unsafe extern "system" fn(isize) -> isize,
    local_size: unsafe extern "system" fn(isize) -> usize,
}

static HOST: OnceLock<Option<Host>> = OnceLock::new();

fn host() -> &'static Host {
    HOST.get().and_then(Option::as_ref).expect("bound only once the host's functions are found")
}

#[allow(clippy::missing_transmute_annotations, reason = "each field states the signature")]
fn find() -> Option<Host> {
    let ucrt = |name| host::lookup("ucrtbase.dll", Name::Name(name)).map(|a| a as usize);
    let base = |name| host::lookup("kernelbase.dll", Name::Name(name)).map(|a| a as usize);
    // SAFETY: each address is the host's export of that name, whose signature the field states.
    unsafe {
        use std::mem::transmute as t;
        Some(Host {
            malloc: t(ucrt("malloc")?),
            calloc: t(ucrt("calloc")?),
            realloc: t(ucrt("realloc")?),
            free: t(ucrt("free")?),
            msize: t(ucrt("_msize")?),
            aligned_malloc: t(ucrt("_aligned_malloc")?),
            aligned_offset_malloc: t(ucrt("_aligned_offset_malloc")?),
            aligned_free: t(ucrt("_aligned_free")?),
            heap_alloc: t(base("HeapAlloc")?),
            heap_realloc: t(base("HeapReAlloc")?),
            heap_free: t(base("HeapFree")?),
            heap_size: t(base("HeapSize")?),
            local_alloc: t(base("LocalAlloc")?),
            local_free: t(base("LocalFree")?),
            local_size: t(base("LocalSize")?),
        })
    }
}

/// Live bytes and blocks, and the large blocks among them.
struct Count {
    bytes: AtomicI64,
    large_bytes: AtomicI64,
    large: AtomicI64,
    total: AtomicI64,
}

impl Count {
    const fn new() -> Count {
        Count { bytes: AtomicI64::new(0), large_bytes: AtomicI64::new(0), large: AtomicI64::new(0), total: AtomicI64::new(0) }
    }

    fn add(&self, size: usize) {
        let n = size as i64;
        self.bytes.fetch_add(n, Relaxed);
        self.total.fetch_add(n, Relaxed);
        if size >= LARGE {
            self.large_bytes.fetch_add(n, Relaxed);
            self.large.fetch_add(1, Relaxed);
        }
    }

    fn sub(&self, size: usize) {
        let n = size as i64;
        self.bytes.fetch_sub(n, Relaxed);
        if size >= LARGE {
            self.large_bytes.fetch_sub(n, Relaxed);
            self.large.fetch_sub(1, Relaxed);
        }
    }

    fn line(&self, name: &str) -> String {
        const MB: f64 = 1024.0 * 1024.0;
        format!(
            "{name} {:.0} MB live ({:.0} MB in {} blocks of 512 KiB or more), {:.0} MB allocated in all",
            self.bytes.load(Relaxed) as f64 / MB,
            self.large_bytes.load(Relaxed) as f64 / MB,
            self.large.load(Relaxed),
            self.total.load(Relaxed) as f64 / MB
        )
    }
}

static CRT: Count = Count::new();
static HEAP: Count = Count::new();
static LOCAL: Count = Count::new();

/// The heap functions, counted, when the switch is set and the host has them all.
pub fn exports() -> Vec<Export> {
    if std::env::var_os(SWITCH).is_none() || HOST.get_or_init(find).is_none() {
        return Vec::new();
    }
    let crt: [(&'static str, u64); 10] = [
        ("malloc", malloc as *const () as u64),
        ("calloc", calloc as *const () as u64),
        ("_calloc_base", calloc as *const () as u64),
        ("realloc", realloc as *const () as u64),
        ("free", free as *const () as u64),
        ("_free_base", free as *const () as u64),
        ("_aligned_malloc", aligned_malloc as *const () as u64),
        ("_aligned_offset_malloc", aligned_offset_malloc as *const () as u64),
        ("_aligned_free", aligned_free as *const () as u64),
        ("_msize", msize as *const () as u64),
    ];
    let win32: [(&'static str, u64); 5] = [
        ("HeapAlloc", heap_alloc as *const () as u64),
        ("HeapReAlloc", heap_realloc as *const () as u64),
        ("HeapFree", heap_free as *const () as u64),
        ("LocalAlloc", local_alloc as *const () as u64),
        ("LocalFree", local_free as *const () as u64),
    ];
    let mut all = Vec::new();
    for family in ["api-ms-win-crt-heap", "ucrtbase"] {
        all.extend(crt.iter().map(|&(name, address)| Export { family, name, address }));
    }
    for family in ["api-ms-win-core-heap", "kernel32", "kernelbase"] {
        all.extend(win32.iter().map(|&(name, address)| Export { family, name, address }));
    }
    all
}

/// The counts as a log line, with the switch set.
pub fn status() -> Option<String> {
    HOST.get().and_then(Option::as_ref)?;
    Some(format!("title heap calls: {}; {}; {}", CRT.line("the UCRT's"), HEAP.line("HeapAlloc's"), LOCAL.line("LocalAlloc's")))
}

/// The UCRT block an aligned block was carved from: the UCRT keeps its pointer in the word before the aligned one.
///
/// # Safety
/// `p` is a live block from `_aligned_malloc` or `_aligned_offset_malloc`.
unsafe fn aligned_base(p: *mut c_void) -> *mut c_void {
    // SAFETY: as the UCRT's `_aligned_free` reads it.
    unsafe { *(((p as usize & !(size_of::<usize>() - 1)) - size_of::<usize>()) as *const *mut c_void) }
}

fn crt_size(p: *mut c_void) -> usize {
    // SAFETY: a live UCRT block.
    if p.is_null() { 0 } else { unsafe { (host().msize)(p) } }
}

unsafe extern "C" fn malloc(n: usize) -> *mut c_void {
    // SAFETY: the host's.
    let p = unsafe { (host().malloc)(n) };
    CRT.add(crt_size(p));
    p
}

unsafe extern "C" fn calloc(count: usize, n: usize) -> *mut c_void {
    // SAFETY: the host's.
    let p = unsafe { (host().calloc)(count, n) };
    CRT.add(crt_size(p));
    p
}

unsafe extern "C" fn realloc(p: *mut c_void, n: usize) -> *mut c_void {
    let before = crt_size(p);
    // SAFETY: the host's.
    let r = unsafe { (host().realloc)(p, n) };
    if !r.is_null() {
        CRT.sub(before);
        CRT.add(crt_size(r));
    } else if n == 0 {
        CRT.sub(before);
    }
    r
}

unsafe extern "C" fn free(p: *mut c_void) {
    CRT.sub(crt_size(p));
    // SAFETY: the host's.
    unsafe { (host().free)(p) }
}

unsafe extern "C" fn msize(p: *mut c_void) -> usize {
    // SAFETY: the host's.
    unsafe { (host().msize)(p) }
}

unsafe extern "C" fn aligned_malloc(n: usize, align: usize) -> *mut c_void {
    // SAFETY: the host's.
    let p = unsafe { (host().aligned_malloc)(n, align) };
    if !p.is_null() {
        // SAFETY: just allocated.
        CRT.add(crt_size(unsafe { aligned_base(p) }));
    }
    p
}

unsafe extern "C" fn aligned_offset_malloc(n: usize, align: usize, offset: usize) -> *mut c_void {
    // SAFETY: the host's.
    let p = unsafe { (host().aligned_offset_malloc)(n, align, offset) };
    if !p.is_null() {
        // SAFETY: just allocated.
        CRT.add(crt_size(unsafe { aligned_base(p) }));
    }
    p
}

unsafe extern "C" fn aligned_free(p: *mut c_void) {
    if !p.is_null() {
        // SAFETY: the title's live aligned block.
        CRT.sub(crt_size(unsafe { aligned_base(p) }));
    }
    // SAFETY: the host's.
    unsafe { (host().aligned_free)(p) }
}

fn heap_size(heap: isize, p: *const c_void) -> usize {
    if p.is_null() {
        return 0;
    }
    // SAFETY: a live block of `heap`.
    let n = unsafe { (host().heap_size)(heap, 0, p) };
    if n == usize::MAX { 0 } else { n }
}

unsafe extern "system" fn heap_alloc(heap: isize, flags: u32, n: usize) -> *mut c_void {
    // SAFETY: the host's.
    let p = unsafe { (host().heap_alloc)(heap, flags, n) };
    HEAP.add(heap_size(heap, p));
    p
}

unsafe extern "system" fn heap_realloc(heap: isize, flags: u32, p: *mut c_void, n: usize) -> *mut c_void {
    let before = heap_size(heap, p);
    // SAFETY: the host's.
    let r = unsafe { (host().heap_realloc)(heap, flags, p, n) };
    if !r.is_null() {
        HEAP.sub(before);
        HEAP.add(heap_size(heap, r));
    }
    r
}

unsafe extern "system" fn heap_free(heap: isize, flags: u32, p: *mut c_void) -> i32 {
    let before = heap_size(heap, p);
    // SAFETY: the host's.
    let ok = unsafe { (host().heap_free)(heap, flags, p) };
    if ok != 0 {
        HEAP.sub(before);
    }
    ok
}

fn local_size(h: isize) -> usize {
    // SAFETY: a live local block or handle.
    if h == 0 { 0 } else { unsafe { (host().local_size)(h) } }
}

unsafe extern "system" fn local_alloc(flags: u32, n: usize) -> isize {
    // SAFETY: the host's.
    let h = unsafe { (host().local_alloc)(flags, n) };
    LOCAL.add(local_size(h));
    h
}

unsafe extern "system" fn local_free(h: isize) -> isize {
    let before = local_size(h);
    // SAFETY: the host's.
    let r = unsafe { (host().local_free)(h) };
    if r == 0 {
        LOCAL.sub(before);
    }
    r
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_counted_calls_count_what_the_title_holds() {
        if HOST.get_or_init(find).is_none() {
            return;
        }
        let before = CRT.bytes.load(Relaxed);
        // SAFETY: the counted UCRT calls, freed in turn.
        unsafe {
            let a = malloc(1 << 20);
            let b = aligned_malloc(100, 256);
            assert_eq!(b as usize % 256, 0);
            assert!(CRT.bytes.load(Relaxed) >= before + (1 << 20) + 100);
            let a = realloc(a, 2 << 20);
            assert!(CRT.bytes.load(Relaxed) >= before + (2 << 20));
            free(a);
            aligned_free(b);
        }
        assert_eq!(CRT.bytes.load(Relaxed), before, "back where it started");
        // SAFETY: a plain query.
        let process = unsafe { windows::Win32::System::Memory::GetProcessHeap() }.unwrap().0 as isize;
        let before = HEAP.bytes.load(Relaxed);
        // SAFETY: the counted Win32 calls on the process heap, freed in turn.
        unsafe {
            let p = heap_alloc(process, 0, 4096);
            assert!(HEAP.bytes.load(Relaxed) >= before + 4096);
            assert_ne!(heap_free(process, 0, p), 0);
        }
        assert_eq!(HEAP.bytes.load(Relaxed), before);
    }
}
