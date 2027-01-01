//! Host textures made with a castable list, so views can read them in a same-size format outside their typeless
//! family (`dxgi::host_casts`: the title's own list and the reinterpretations the console's shaders make, an
//! `R9G9B9E5_SHAREDEXP` T# over a 32-bit integer texture). Only where the host takes format-list casting
//! (`D3D12_OPTIONS12.RelaxedFormatCastingSupported`), through `ID3D12Device10`'s creation calls. The Core moves textures
//! with legacy barriers, which interop only with a texture made in the `COMMON` layout, so only a texture the Core
//! starts in `COMMON` takes its list; one starting in any other state, or where the host lacks the feature or refuses
//! the list, is made as before (logged once) and its views in those formats are null.

use windows::Win32::Foundation::E_FAIL;
use windows::Win32::Graphics::Direct3D12::*;
use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT;
use windows::core::{Interface, Result};
use xsemu_telemetry::Owner;
use xsemu_telemetry::alloc::owner_scope;

use crate::formats::dxgi::{self, Casts};

/// The host device's creation calls that take a castable list, when the host takes format-list casting; none without.
pub fn device10(gpu: &ID3D12Device) -> Option<ID3D12Device10> {
    let mut o = D3D12_FEATURE_DATA_D3D12_OPTIONS12::default();
    // SAFETY: a valid device and the feature's own structure.
    let asked = unsafe { gpu.CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, (&raw mut o).cast(), size_of_val(&o) as u32) };
    if asked.is_ok() && o.RelaxedFormatCastingSupported.as_bool() { gpu.cast().ok() } else { None }
}

const SITE_UNSUPPORTED: &str = "ID3D12Device::CreateCommittedResource/CreatePlacedResource (a texture castable to formats outside its typeless family, made without its castable list since the host lacks format-list casting: its views in those formats are null)";
const SITE_NOT_COMMON: &str = "ID3D12Device::CreateCommittedResource/CreatePlacedResource (a texture castable to formats outside its typeless family, made without its castable list since it starts in a state other than COMMON, and legacy barriers interop only with the COMMON layout: its views in those formats are null)";
const SITE_REFUSED: &str = "ID3D12Device10::CreateCommittedResource3/CreateReservedResource2 (a texture's castable list, made again without it: those views are null)";

/// How the Core makes one title texture's host resource: with its castable list where it has one and the host takes
/// it, else as the plain creation calls make it. Each call gives the resource with the formats it was made castable to.
pub struct Maker<'a> {
    pub gpu: &'a ID3D12Device,
    cast: Option<(&'a ID3D12Device10, Vec<DXGI_FORMAT>, Casts)>,
}

impl<'a> Maker<'a> {
    /// For a host resource described by `host`, whose title gave the castable list `title` (DXGI formats; empty for
    /// none). `device10` is the device's [`device10`]. Buffers and depth targets take no list.
    pub fn new(gpu: &'a ID3D12Device, device10: Option<&'a ID3D12Device10>, host: &D3D12_RESOURCE_DESC, title: &[u32]) -> Maker<'a> {
        let _scope = owner_scope(Owner::GpuObjects);
        let flags = host.Flags;
        let depth = flags.contains(D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
        let reinterpreted = flags.contains(D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) && host.SampleDesc.Count <= 1;
        let casts = if host.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER || depth {
            Casts::NONE
        } else {
            dxgi::host_casts(host.Format.0 as u32, title, reinterpreted)
        };
        if casts.is_empty() {
            return Maker { gpu, cast: None };
        }
        let Some(device10) = device10 else {
            super::failures::noted(SITE_UNSUPPORTED, || format!("{host:?}, read as {casts:?}"));
            return Maker { gpu, cast: None };
        };
        Maker { gpu, cast: Some((device10, casts.formats().map(|f| DXGI_FORMAT(f as i32)).collect(), casts)) }
    }

    /// Whether it makes the resource in `state` with a castable list (where the host doesn't refuse it): such a texture
    /// isn't placed at the small alignment, which the host sizes without the list.
    pub fn casts(&self, state: D3D12_RESOURCE_STATES) -> bool {
        self.cast.is_some() && state == D3D12_RESOURCE_STATE_COMMON
    }

    /// The list to make a resource starting in `state` with, when there is one and `state` is `COMMON`.
    fn with_list(&self, state: D3D12_RESOURCE_STATES, desc: &D3D12_RESOURCE_DESC) -> Option<(&ID3D12Device10, &[DXGI_FORMAT], Casts)> {
        let (device10, list, casts) = self.cast.as_ref()?;
        if state != D3D12_RESOURCE_STATE_COMMON {
            super::failures::noted(SITE_NOT_COMMON, || format!("{desc:?} in {state:?}, read as {casts:?}"));
            return None;
        }
        Some((device10, list, *casts))
    }

    /// The resource a creation call with the list made, or none (logged) when the host refused it.
    fn took(made: Result<()>, r: Option<ID3D12Resource>, desc: &D3D12_RESOURCE_DESC, list: &[DXGI_FORMAT]) -> Option<ID3D12Resource> {
        match made {
            Ok(()) => r,
            Err(e) => {
                super::failures::failed(e.code().0, SITE_REFUSED, || format!("{desc:?}, castable to {list:?}"));
                None
            }
        }
    }

    /// `CreateCommittedResource`.
    pub fn committed(
        &self,
        heap: &D3D12_HEAP_PROPERTIES,
        heap_flags: D3D12_HEAP_FLAGS,
        desc: &D3D12_RESOURCE_DESC,
        state: D3D12_RESOURCE_STATES,
        clear: Option<&D3D12_CLEAR_VALUE>,
    ) -> Result<(ID3D12Resource, Casts)> {
        let clear = clear.map(|c| c as *const D3D12_CLEAR_VALUE);
        if let Some((device10, list, casts)) = self.with_list(state, desc) {
            let mut r: Option<ID3D12Resource> = None;
            // SAFETY: valid descriptions, list and out pointer.
            let made = unsafe {
                device10.CreateCommittedResource3(
                    heap,
                    heap_flags,
                    &desc1(desc),
                    D3D12_BARRIER_LAYOUT_COMMON,
                    clear,
                    None,
                    Some(list),
                    &mut r,
                )
            };
            if let Some(host) = Self::took(made, r, desc, list) {
                return Ok((host, casts));
            }
        }
        let mut r: Option<ID3D12Resource> = None;
        // SAFETY: valid descriptions and out pointer.
        unsafe { self.gpu.CreateCommittedResource(heap, heap_flags, desc, state, clear, &mut r)? };
        Ok((r.ok_or_else(|| windows::core::Error::from(E_FAIL))?, Casts::NONE))
    }

    /// `CreateReservedResource`.
    pub fn reserved(&self, desc: &D3D12_RESOURCE_DESC, state: D3D12_RESOURCE_STATES) -> Result<(ID3D12Resource, Casts)> {
        if let Some((device10, list, casts)) = self.with_list(state, desc) {
            let mut r: Option<ID3D12Resource> = None;
            // SAFETY: a valid description, list and out pointer.
            let made = unsafe { device10.CreateReservedResource2(desc, D3D12_BARRIER_LAYOUT_COMMON, None, None, Some(list), &mut r) };
            if let Some(host) = Self::took(made, r, desc, list) {
                return Ok((host, casts));
            }
        }
        let mut r: Option<ID3D12Resource> = None;
        // SAFETY: a valid description and out pointer.
        unsafe { self.gpu.CreateReservedResource(desc, state, None, &mut r)? };
        Ok((r.ok_or_else(|| windows::core::Error::from(E_FAIL))?, Casts::NONE))
    }
}

fn desc1(d: &D3D12_RESOURCE_DESC) -> D3D12_RESOURCE_DESC1 {
    D3D12_RESOURCE_DESC1 {
        Dimension: d.Dimension,
        Alignment: d.Alignment,
        Width: d.Width,
        Height: d.Height,
        DepthOrArraySize: d.DepthOrArraySize,
        MipLevels: d.MipLevels,
        Format: d.Format,
        SampleDesc: d.SampleDesc,
        Layout: d.Layout,
        Flags: d.Flags,
        SamplerFeedbackMipRegion: D3D12_MIP_REGION::default(),
    }
}
