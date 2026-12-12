//! NVIDIA's driver profile for the Core's executable, through NvAPI's settings API (DRS): the shader heap,
//! the VA space the driver keeps every compiled pipeline's code in (setting 0x001ABC0F, 512 MiB unless a profile
//! says otherwise). A title that makes pipelines by the thousand fills the default heap, and the driver then
//! refuses pipelines (E_OUTOFMEMORY) or removes the device. A run reads the setting at start, read only
//! (`at_start`); `xsemu-core nvprofile` writes it (`apply`, `remove`), which takes administrator rights.
//!
//! The layouts and calls are NVIDIA's open NvAPI headers' (github.com/NVIDIA/nvapi: nvapi.h, nvapi_interface.h),
//! reached through `nvapi_QueryInterface` by each function's id.

/// The shader heap's setting: its VA space in bytes, a DWORD; 0 or absent is the driver's default.
pub const SHADER_HEAP: u32 = 0x001A_BC0F;
/// The heap the driver gives an executable no profile raises.
pub const DRIVER_DEFAULT: u64 = 512 << 20;
/// The heap `nvprofile` sets unless told otherwise.
pub const DEFAULT_MB: u32 = 2048;
/// The profile `nvprofile` makes for the Core's executable when no profile names it.
pub const PROFILE: &str = "XSEmu Core (shader heap)";

/// The heap a value of the setting gives.
pub fn heap_bytes(value: u32) -> u64 {
    if value == 0 { DRIVER_DEFAULT } else { u64::from(value) }
}

/// The setting's value for a heap of `mb` MiB: above the default and below 4 GiB, as a DWORD of bytes holds.
pub fn value_for(mb: u32) -> Result<u32, String> {
    match mb {
        513..=4095 => Ok(mb << 20),
        _ => Err(format!("--mb {mb}: the shader heap is set above the driver's 512 MiB and below 4096 MiB")),
    }
}

/// Where the driver finds the Core's executable among its profiles.
#[derive(Clone, Debug, PartialEq)]
pub enum Holder {
    /// No profile names it.
    None,
    /// A profile names it by its own name (one `nvprofile` made, or one the player did).
    Named { profile: String },
    /// A profile's entry for something else matches it (NVIDIA's predefined profiles hold wildcard entries).
    Claimed { profile: String, entry: String },
}

impl Holder {
    /// What the profile entry `entry` that matched the executable named `exe` makes of it.
    pub fn of(exe: &str, profile: String, entry: &str) -> Holder {
        if entry.eq_ignore_ascii_case(exe) { Holder::Named { profile } } else { Holder::Claimed { profile, entry: entry.into() } }
    }
}

/// The shader heap the driver gives the Core's executable, and why.
#[derive(Clone, Debug, PartialEq)]
pub struct Heap {
    pub holder: Holder,
    /// The setting's value where it's set: in the profile holding the executable, else in the global profile.
    pub value: Option<u32>,
    /// That value came from the global profile.
    pub global: bool,
}

impl Heap {
    pub fn bytes(&self) -> u64 {
        heap_bytes(self.value.unwrap_or(0))
    }

    /// More than the driver's default.
    pub fn raised(&self) -> bool {
        self.bytes() > DRIVER_DEFAULT
    }

    pub fn describe(&self) -> String {
        let source = match (self.value, self.global, &self.holder) {
            (None | Some(0), _, _) => "the driver's default".to_string(),
            (Some(_), true, _) => "the global profile".to_string(),
            (Some(_), false, Holder::Named { profile } | Holder::Claimed { profile, .. }) => format!("profile '{profile}'"),
            (Some(_), false, Holder::None) => "a profile".to_string(),
        };
        let held = match &self.holder {
            Holder::None => "in no profile".to_string(),
            Holder::Named { profile } => format!("in profile '{profile}'"),
            Holder::Claimed { profile, entry } => format!("matched by '{entry}' in profile '{profile}'"),
        };
        format!("{} MiB from {source} (the executable is {held})", self.bytes() >> 20)
    }
}

static STARTED: std::sync::OnceLock<Option<Heap>> = std::sync::OnceLock::new();

/// What the run read at its start (`at_start`): None before it, off NVIDIA's driver, or off Windows.
pub fn started() -> Option<&'static Heap> {
    STARTED.get().and_then(Option::as_ref)
}

/// How `nvprofile` ends, as its exit code: larp's codes, which the launcher's runner setup reads.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    /// The setting is there (set now, or already).
    Done = 0,
    Failed = 1,
    /// Writing the driver's settings needs administrator rights: run it again elevated.
    NeedsAdmin = 2,
    /// Nothing applies: no NVIDIA driver, or nothing to undo.
    NothingToDo = 3,
}

/// What `nvprofile` does, given where the executable is and what heap it gets.
#[derive(Clone, Debug, PartialEq)]
pub enum Plan {
    /// Its own profile already gives at least that heap: write nothing.
    Keep,
    /// Set it in the profile that names the executable.
    SetIn(String),
    /// Make [`PROFILE`] with the executable in it, and set it there.
    Create,
    /// Another profile's entry claims the executable: the driver refuses it a profile of its own while that entry
    /// is there, and that profile is another program's, so nothing is changed.
    Refuse { profile: String, entry: String },
}

pub fn plan(heap: &Heap, want: u32) -> Plan {
    let own = !heap.global && heap.value.is_some_and(|v| v != 0);
    match &heap.holder {
        Holder::Named { .. } if own && heap.bytes() >= heap_bytes(want) => Plan::Keep,
        Holder::Named { profile } => Plan::SetIn(profile.clone()),
        Holder::None => Plan::Create,
        Holder::Claimed { profile, entry } => Plan::Refuse { profile: profile.clone(), entry: entry.clone() },
    }
}

const STRING: usize = 2048;

/// NVDRS_SETTING_V1: each of its two value unions is 4100 bytes at 4-byte alignment (the header packs it to 4).
#[repr(C)]
pub struct Setting {
    pub version: u32,
    pub name: [u16; STRING],
    pub id: u32,
    pub kind: u32,
    pub location: u32,
    pub is_current_predefined: u32,
    pub is_predefined_valid: u32,
    pub predefined: [u32; 1025],
    pub current: [u32; 1025],
}

/// NVDRS_APPLICATION_V4.
#[repr(C)]
pub struct Application {
    pub version: u32,
    pub is_predefined: u32,
    pub name: [u16; STRING],
    pub friendly_name: [u16; STRING],
    pub launcher: [u16; STRING],
    pub file_in_folder: [u16; STRING],
    pub flags: u32,
    pub command_line: [u16; STRING],
}

/// NVDRS_PROFILE_V1.
#[repr(C)]
pub struct Profile {
    pub version: u32,
    pub name: [u16; STRING],
    pub gpu_support: u32,
    pub is_predefined: u32,
    pub apps: u32,
    pub settings: u32,
}

#[cfg_attr(not(windows), allow(dead_code))]
/// NvAPI's version word for a structure: its size, and its version above.
const fn version<T>(v: u32) -> u32 {
    std::mem::size_of::<T>() as u32 | v << 16
}

#[cfg_attr(not(windows), allow(dead_code))]
/// One of the structures above, zeroed, with its version word set.
trait Versioned: Sized {
    const VERSION: u32;
    fn blank() -> Box<Self> {
        // SAFETY: the structures are plain integers, for which all zeros is a value.
        let mut b: Box<Self> = Box::new(unsafe { std::mem::zeroed() });
        // SAFETY: each starts with its u32 version word.
        unsafe { *(b.as_mut() as *mut Self).cast::<u32>() = version::<Self>(Self::VERSION) };
        b
    }
}

impl Versioned for Setting {
    const VERSION: u32 = 1;
}
impl Versioned for Application {
    const VERSION: u32 = 4;
}
impl Versioned for Profile {
    const VERSION: u32 = 1;
}

#[cfg_attr(not(windows), allow(dead_code))]
fn wide(s: &str) -> [u16; STRING] {
    let mut w = [0u16; STRING];
    for (d, c) in w.iter_mut().zip(s.encode_utf16().take(STRING - 1)) {
        *d = c;
    }
    w
}

#[cfg_attr(not(windows), allow(dead_code))]
fn text(w: &[u16; STRING]) -> String {
    String::from_utf16_lossy(&w[..w.iter().position(|&c| c == 0).unwrap_or(STRING)])
}

#[cfg_attr(not(windows), allow(dead_code))]
/// NvAPI's status codes this file answers (nvapi_lite_common.h).
mod status {
    pub const NO_IMPLEMENTATION: i32 = -3;
    pub const NVIDIA_DEVICE_NOT_FOUND: i32 = -6;
    pub const INVALID_USER_PRIVILEGE: i32 = -137;
    pub const SETTING_NOT_FOUND: i32 = -160;
    pub const PROFILE_NOT_FOUND: i32 = -163;
    pub const EXECUTABLE_NOT_FOUND: i32 = -166;
}

/// A failed NvAPI call: which, and its status.
#[derive(Debug)]
pub struct Error {
    pub call: &'static str,
    pub status: i32,
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self.status {
            status::INVALID_USER_PRIVILEGE => write!(f, "{} needs administrator rights (NvAPI {})", self.call, self.status),
            s => write!(f, "{} failed (NvAPI {s})", self.call),
        }
    }
}

impl Error {
    pub fn outcome(&self) -> Outcome {
        match self.status {
            status::INVALID_USER_PRIVILEGE => Outcome::NeedsAdmin,
            status::NVIDIA_DEVICE_NOT_FOUND => Outcome::NothingToDo,
            _ => Outcome::Failed,
        }
    }
}

#[cfg(windows)]
pub use drs::{apply, at_start, read, remove};

#[cfg(windows)]
mod drs {
    use std::ffi::c_void;

    use windows::Win32::System::LibraryLoader::{GetProcAddress, LoadLibraryW};
    use windows::core::{PCSTR, w};

    use super::*;

    type Handle = *mut c_void;
    type QueryInterface = unsafe extern "C" fn(u32) -> *const c_void;

    /// nvapi_interface.h's ids.
    mod id {
        pub const INITIALIZE: u32 = 0x0150_E828;
        pub const UNLOAD: u32 = 0xD22B_DD7E;
        pub const CREATE_SESSION: u32 = 0x0694_D52E;
        pub const DESTROY_SESSION: u32 = 0xDAD9_CFF8;
        pub const LOAD_SETTINGS: u32 = 0x375D_BD6B;
        pub const SAVE_SETTINGS: u32 = 0xFCBC_7E14;
        pub const FIND_APPLICATION_BY_NAME: u32 = 0xEEE5_66B2;
        pub const FIND_PROFILE_BY_NAME: u32 = 0x7E4A_9A0B;
        pub const GET_PROFILE_INFO: u32 = 0x61CD_6FD6;
        pub const GET_CURRENT_GLOBAL_PROFILE: u32 = 0x617B_FF9F;
        pub const CREATE_PROFILE: u32 = 0xCC17_6068;
        pub const DELETE_PROFILE: u32 = 0x1709_3206;
        pub const CREATE_APPLICATION: u32 = 0x4347_A9DE;
        pub const GET_SETTING: u32 = 0x73BF_8338;
        pub const SET_SETTING: u32 = 0x577D_D202;
    }

    /// NvAPI with a settings session loaded; the session and NvAPI go at drop.
    struct Drs {
        query: QueryInterface,
        session: Handle,
        initialized: bool,
    }

    fn ok(call: &'static str, status: i32) -> Result<(), Error> {
        if status == 0 { Ok(()) } else { Err(Error { call, status }) }
    }

    /// Calls NvAPI's function `$id`, of type `$ty`, with `$args`, giving its status.
    macro_rules! nv {
        ($drs:expr, $id:expr, $name:literal, $ty:ty, $($arg:expr),*) => {{
            let f: $ty = $drs.function($id, $name)?;
            // SAFETY: `$ty` is the function's signature in nvapi.h, and the arguments are what it takes: the
            // session, its profile handles, terminated wide strings and versioned structures.
            unsafe { f($($arg),*) }
        }};
    }

    impl Drs {
        /// None where there's no NvAPI: not NVIDIA's driver.
        fn open() -> Result<Option<Drs>, Error> {
            // SAFETY: loading NVIDIA's NvAPI library by name, as its SDK does.
            let Ok(module) = (unsafe { LoadLibraryW(w!("nvapi64.dll")) }) else { return Ok(None) };
            // SAFETY: a loaded module and a terminated name.
            let Some(query) = (unsafe { GetProcAddress(module, PCSTR(c"nvapi_QueryInterface".as_ptr().cast())) }) else {
                return Ok(None);
            };
            // SAFETY: nvapi_QueryInterface's signature in NvAPI's SDK.
            let query: QueryInterface = unsafe { std::mem::transmute::<unsafe extern "system" fn() -> isize, QueryInterface>(query) };
            let mut drs = Drs { query, session: std::ptr::null_mut(), initialized: false };
            match nv!(drs, id::INITIALIZE, "NvAPI_Initialize", unsafe extern "C" fn() -> i32,) {
                status::NVIDIA_DEVICE_NOT_FOUND => return Ok(None),
                s => ok("NvAPI_Initialize", s)?,
            }
            drs.initialized = true;
            let mut session = std::ptr::null_mut();
            let s = nv!(drs, id::CREATE_SESSION, "NvAPI_DRS_CreateSession", unsafe extern "C" fn(*mut Handle) -> i32, &mut session);
            ok("NvAPI_DRS_CreateSession", s)?;
            drs.session = session;
            ok(
                "NvAPI_DRS_LoadSettings",
                nv!(drs, id::LOAD_SETTINGS, "NvAPI_DRS_LoadSettings", unsafe extern "C" fn(Handle) -> i32, session),
            )?;
            Ok(Some(drs))
        }

        /// The function with NvAPI id `id`, as `F`, which the caller names as its signature.
        fn function<F: Copy>(&self, id: u32, name: &'static str) -> Result<F, Error> {
            const { assert!(std::mem::size_of::<F>() == std::mem::size_of::<*const c_void>()) };
            // SAFETY: NvAPI's QueryInterface takes any id, answering null for one it lacks.
            let p = unsafe { (self.query)(id) };
            if p.is_null() {
                return Err(Error { call: name, status: status::NO_IMPLEMENTATION });
            }
            // SAFETY: a function pointer the size of `p`; the call through it is checked at `nv!`.
            Ok(unsafe { std::mem::transmute_copy::<*const c_void, F>(&p) })
        }

        fn save(&self) -> Result<(), Error> {
            ok(
                "NvAPI_DRS_SaveSettings",
                nv!(self, id::SAVE_SETTINGS, "NvAPI_DRS_SaveSettings", unsafe extern "C" fn(Handle) -> i32, self.session),
            )
        }

        /// The profile the driver applies to `exe` (a name, or a full path for the profile it applies there), and
        /// the entry in it that matched.
        fn application(&self, exe: &str) -> Result<Option<(Handle, String)>, Error> {
            let name = wide(exe);
            let mut app = Application::blank();
            let mut profile = std::ptr::null_mut();
            let s = nv!(
                self,
                id::FIND_APPLICATION_BY_NAME,
                "NvAPI_DRS_FindApplicationByName",
                unsafe extern "C" fn(Handle, *const u16, *mut Handle, *mut Application) -> i32,
                self.session,
                name.as_ptr(),
                &mut profile,
                app.as_mut()
            );
            match s {
                status::EXECUTABLE_NOT_FOUND | status::PROFILE_NOT_FOUND => Ok(None),
                s => ok("NvAPI_DRS_FindApplicationByName", s).map(|()| Some((profile, text(&app.name)))),
            }
        }

        fn profile_named(&self, name: &str) -> Result<Option<Handle>, Error> {
            let name = wide(name);
            let mut profile = std::ptr::null_mut();
            let s = nv!(
                self,
                id::FIND_PROFILE_BY_NAME,
                "NvAPI_DRS_FindProfileByName",
                unsafe extern "C" fn(Handle, *const u16, *mut Handle) -> i32,
                self.session,
                name.as_ptr(),
                &mut profile
            );
            match s {
                status::PROFILE_NOT_FOUND => Ok(None),
                s => ok("NvAPI_DRS_FindProfileByName", s).map(|()| Some(profile)),
            }
        }

        fn global(&self) -> Result<Handle, Error> {
            let mut profile = std::ptr::null_mut();
            let s = nv!(
                self,
                id::GET_CURRENT_GLOBAL_PROFILE,
                "NvAPI_DRS_GetCurrentGlobalProfile",
                unsafe extern "C" fn(Handle, *mut Handle) -> i32,
                self.session,
                &mut profile
            );
            ok("NvAPI_DRS_GetCurrentGlobalProfile", s).map(|()| profile)
        }

        fn name(&self, profile: Handle) -> Result<String, Error> {
            let mut info = Profile::blank();
            let s = nv!(
                self,
                id::GET_PROFILE_INFO,
                "NvAPI_DRS_GetProfileInfo",
                unsafe extern "C" fn(Handle, Handle, *mut Profile) -> i32,
                self.session,
                profile,
                info.as_mut()
            );
            ok("NvAPI_DRS_GetProfileInfo", s).map(|()| text(&info.name))
        }

        /// The shader heap's value in `profile`, None where it isn't set there.
        fn heap(&self, profile: Handle) -> Result<Option<u32>, Error> {
            let mut setting = Setting::blank();
            let s = nv!(
                self,
                id::GET_SETTING,
                "NvAPI_DRS_GetSetting",
                unsafe extern "C" fn(Handle, Handle, u32, *mut Setting) -> i32,
                self.session,
                profile,
                SHADER_HEAP,
                setting.as_mut()
            );
            match s {
                status::SETTING_NOT_FOUND => Ok(None),
                s => ok("NvAPI_DRS_GetSetting", s).map(|()| Some(setting.current[0])),
            }
        }

        fn set_heap(&self, profile: Handle, value: u32) -> Result<(), Error> {
            let mut setting = Setting::blank();
            setting.id = SHADER_HEAP;
            setting.current[0] = value;
            let s = nv!(
                self,
                id::SET_SETTING,
                "NvAPI_DRS_SetSetting",
                unsafe extern "C" fn(Handle, Handle, *mut Setting) -> i32,
                self.session,
                profile,
                setting.as_mut()
            );
            ok("NvAPI_DRS_SetSetting", s)
        }

        fn create_profile(&self, name: &str) -> Result<Handle, Error> {
            let mut info = Profile::blank();
            info.name = wide(name);
            let mut profile = std::ptr::null_mut();
            let s = nv!(
                self,
                id::CREATE_PROFILE,
                "NvAPI_DRS_CreateProfile",
                unsafe extern "C" fn(Handle, *mut Profile, *mut Handle) -> i32,
                self.session,
                info.as_mut(),
                &mut profile
            );
            ok("NvAPI_DRS_CreateProfile", s).map(|()| profile)
        }

        fn delete_profile(&self, profile: Handle) -> Result<(), Error> {
            let s = nv!(
                self,
                id::DELETE_PROFILE,
                "NvAPI_DRS_DeleteProfile",
                unsafe extern "C" fn(Handle, Handle) -> i32,
                self.session,
                profile
            );
            ok("NvAPI_DRS_DeleteProfile", s)
        }

        fn add_application(&self, profile: Handle, exe: &str) -> Result<(), Error> {
            let mut app = Application::blank();
            app.name = wide(exe);
            let s = nv!(
                self,
                id::CREATE_APPLICATION,
                "NvAPI_DRS_CreateApplication",
                unsafe extern "C" fn(Handle, Handle, *mut Application) -> i32,
                self.session,
                profile,
                app.as_mut()
            );
            ok("NvAPI_DRS_CreateApplication", s)
        }

        /// Where the executable at `path`, named `name`, stands, the heap it gets, and the profile holding it.
        fn heap_of(&self, path: &str, name: &str) -> Result<(Heap, Option<Handle>), Error> {
            let (holder, profile, value) = match self.application(path)? {
                Some((profile, entry)) => (Holder::of(name, self.name(profile)?, &entry), Some(profile), self.heap(profile)?),
                None => (Holder::None, None, None),
            };
            let (value, global) = match value {
                Some(v) => (Some(v), false),
                None => (self.heap(self.global()?)?, true),
            };
            Ok((Heap { holder, global: global && value.is_some(), value }, profile))
        }
    }

    impl Drop for Drs {
        fn drop(&mut self) {
            if !self.session.is_null()
                && let Ok(f) = self.function::<unsafe extern "C" fn(Handle) -> i32>(id::DESTROY_SESSION, "NvAPI_DRS_DestroySession")
            {
                // SAFETY: the session this made.
                unsafe { f(self.session) };
            }
            if self.initialized
                && let Ok(f) = self.function::<unsafe extern "C" fn() -> i32>(id::UNLOAD, "NvAPI_Unload")
            {
                // SAFETY: NvAPI_Unload after this one's NvAPI_Initialize.
                unsafe { f() };
            }
        }
    }

    /// This executable: its path, as the driver matches a running process, and its file name.
    fn this_exe() -> (String, String) {
        let path = std::env::current_exe().unwrap_or_else(|_| "xsemu-core.exe".into());
        let name = path.file_name().map_or_else(|| "xsemu-core.exe".into(), |n| n.to_string_lossy().into_owned());
        (path.to_string_lossy().into_owned(), name)
    }

    /// The heap the driver gives this executable; None without NVIDIA's driver. Reads only.
    pub fn read() -> Result<Option<Heap>, Error> {
        let Some(drs) = Drs::open()? else { return Ok(None) };
        let (path, name) = this_exe();
        drs.heap_of(&path, &name).map(|(heap, _)| Some(heap))
    }

    /// At a run's start on an NVIDIA adapter: reads the heap, says it in the log, and keeps it for the overlay
    /// ([`started`]).
    pub fn at_start() {
        let heap = read().unwrap_or_else(|e| {
            eprintln!("xsemu-core: gpu: NVIDIA's shader heap couldn't be read: {e}");
            None
        });
        match &heap {
            Some(heap) if heap.raised() => eprintln!("xsemu-core: gpu: NVIDIA shader heap {}", heap.describe()),
            Some(heap) => eprintln!(
                "xsemu-core: gpu: NVIDIA shader heap {}: a title that makes many pipelines fills it, and the driver then refuses \
                 pipelines or removes the device; `xsemu-core nvprofile`, as administrator, raises it to {DEFAULT_MB} MiB",
                heap.describe()
            ),
            None => {}
        }
        let _ = STARTED.set(heap);
    }

    /// `nvprofile`: puts a heap of `mb` MiB in the profile naming this executable, or in [`PROFILE`] made for it,
    /// and reads it back from a new session.
    pub fn apply(mb: u32) -> (Outcome, String) {
        let value = match value_for(mb) {
            Ok(v) => v,
            Err(e) => return (Outcome::Failed, e),
        };
        let run = || -> Result<(Outcome, String), Error> {
            let Some(drs) = Drs::open()? else { return Ok((Outcome::NothingToDo, "no NVIDIA driver: nothing to set".into())) };
            let (path, name) = this_exe();
            let (heap, profile) = drs.heap_of(&path, &name)?;
            let target = match (plan(&heap, value), profile) {
                (Plan::Keep, _) => return Ok((Outcome::Done, format!("shader heap {}: nothing to change", heap.describe()))),
                (Plan::Refuse { profile, entry }, _) => {
                    return Ok((
                        Outcome::Failed,
                        format!(
                            "{name} is matched by '{entry}' in profile '{profile}', another program's, so the driver gives it no profile \
                             of its own and nothing was changed; with that entry removed from '{profile}' (NVIDIA Profile Inspector), \
                             nvprofile sets it"
                        ),
                    ));
                }
                (Plan::SetIn(_), Some(p)) => p,
                (Plan::SetIn(_) | Plan::Create, _) => {
                    let p = match drs.profile_named(PROFILE)? {
                        Some(p) => p,
                        None => drs.create_profile(PROFILE)?,
                    };
                    drs.add_application(p, &name)?;
                    p
                }
            };
            drs.set_heap(target, value)?;
            drs.save()?;
            drop(drs);
            let Some(again) = Drs::open()? else { return Ok((Outcome::Failed, "NvAPI went away after the save".into())) };
            let (after, _) = again.heap_of(&path, &name)?;
            Ok(if after.bytes() == heap_bytes(value) && !after.global {
                (Outcome::Done, format!("shader heap {}", after.describe()))
            } else {
                (Outcome::Failed, format!("set {mb} MiB, but the driver reads back {}", after.describe()))
            })
        };
        run().unwrap_or_else(|e| (e.outcome(), e.to_string()))
    }

    /// `nvprofile --remove`: deletes [`PROFILE`], the profile `nvprofile` makes; a profile the player made stays.
    pub fn remove() -> (Outcome, String) {
        let run = || -> Result<(Outcome, String), Error> {
            let Some(drs) = Drs::open()? else { return Ok((Outcome::NothingToDo, "no NVIDIA driver: nothing to remove".into())) };
            let Some(p) = drs.profile_named(PROFILE)? else {
                return Ok((Outcome::NothingToDo, format!("no profile '{PROFILE}': nothing to remove")));
            };
            drs.delete_profile(p)?;
            drs.save()?;
            let (path, name) = this_exe();
            let (after, _) = drs.heap_of(&path, &name)?;
            Ok((Outcome::Done, format!("removed profile '{PROFILE}'; shader heap now {}", after.describe())))
        };
        run().unwrap_or_else(|e| (e.outcome(), e.to_string()))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[cfg(windows)]
    fn reading_the_heap_answers_with_or_without_nvidias_driver() {
        if let Err(e) = read() {
            panic!("{e}");
        }
    }

    #[test]
    fn the_structures_are_the_sizes_nvapi_versions_them_by() {
        assert_eq!(std::mem::size_of::<Setting>(), 12320);
        assert_eq!(std::mem::size_of::<Application>(), 20492);
        assert_eq!(std::mem::size_of::<Profile>(), 4116);
        assert_eq!(std::mem::offset_of!(Setting, id), 4100);
        assert_eq!(std::mem::offset_of!(Setting, current), 8220);
        assert_eq!(std::mem::offset_of!(Application, file_in_folder), 12296);
        assert_eq!(Setting::blank().version, 12320 | 1 << 16);
        assert_eq!(Application::blank().version, 20492 | 4 << 16);
        assert_eq!(Profile::blank().version, 4116 | 1 << 16);
        assert_eq!(text(&wide("xsemu-core.exe")), "xsemu-core.exe");
    }

    #[test]
    fn the_setting_is_bytes_with_zero_the_drivers_default() {
        assert_eq!(heap_bytes(0), 512 << 20);
        assert_eq!(heap_bytes(0x8000_0000), 2048 << 20);
        assert_eq!(value_for(2048), Ok(0x8000_0000));
        assert_eq!(value_for(1024), Ok(0x4000_0000));
        assert!(value_for(512).is_err() && value_for(4096).is_err());
    }

    fn heap(holder: Holder, value: Option<u32>, global: bool) -> Heap {
        Heap { holder, value, global }
    }

    #[test]
    fn a_wildcard_entry_is_a_claim_and_the_exes_own_name_a_profile_of_its_own() {
        assert_eq!(Holder::of("xsemu-core.exe", "P".into(), "XSEmu-Core.exe"), Holder::Named { profile: "P".into() });
        assert_eq!(
            Holder::of("xsemu-core.exe", "Metrologic".into(), "x*metrolog.exe"),
            Holder::Claimed { profile: "Metrologic".into(), entry: "x*metrolog.exe".into() }
        );
    }

    #[test]
    fn nvprofile_sets_where_the_exe_is_named_makes_its_own_profile_otherwise_and_never_edits_a_claim() {
        let want = value_for(2048).unwrap();
        let named = || Holder::Named { profile: "Mine".into() };
        assert_eq!(plan(&heap(named(), Some(want), false), want), Plan::Keep);
        assert_eq!(plan(&heap(named(), Some(0x4000_0000), false), want), Plan::SetIn("Mine".into()));
        assert_eq!(
            plan(&heap(named(), Some(want), true), want),
            Plan::SetIn("Mine".into()),
            "the global profile's heap is every program's"
        );
        assert_eq!(plan(&heap(Holder::None, None, false), want), Plan::Create);
        let claimed = Holder::Claimed { profile: "Metrologic".into(), entry: "x*metrolog.exe".into() };
        assert_eq!(plan(&heap(claimed, None, false), want), Plan::Refuse { profile: "Metrologic".into(), entry: "x*metrolog.exe".into() });
    }

    #[test]
    fn the_heap_says_where_it_comes_from() {
        assert!(!heap(Holder::None, None, false).raised());
        assert_eq!(heap(Holder::None, None, false).describe(), "512 MiB from the driver's default (the executable is in no profile)");
        let mine = heap(Holder::Named { profile: PROFILE.into() }, Some(0x8000_0000), false);
        assert!(mine.raised());
        assert_eq!(mine.describe(), format!("2048 MiB from profile '{PROFILE}' (the executable is in profile '{PROFILE}')"));
        let claimed = heap(Holder::Claimed { profile: "Metrologic".into(), entry: "x*metrolog.exe".into() }, None, false);
        assert_eq!(
            claimed.describe(),
            "512 MiB from the driver's default (the executable is matched by 'x*metrolog.exe' in profile 'Metrologic')"
        );
    }
}
