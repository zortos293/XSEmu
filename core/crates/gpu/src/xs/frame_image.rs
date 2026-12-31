//! `gpu.frame_diag`'s pictures, plain Rust: a texture's bytes read back from the host, in its copy footprint's
//! format, summed up per channel (min, max, mean, NaNs) and shrunk to a thumbnail, written as a PNG. A float or
//! integer picture is scaled by its own largest colour value so a dark or HDR one still shows; a depth picture is
//! stretched between its own min and max. Every format the frame's targets use in practice is read; any other is
//! named and left out.

/// How a footprint format's texels read: the channels each holds and how each channel's bits become a number.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Layout {
    /// `n` channels of `bits` each, as unsigned normalized values.
    Unorm { n: u8, bits: u8 },
    /// `n` channels of `bits` each, as unsigned integers.
    Uint { n: u8, bits: u8 },
    /// `n` IEEE channels, 16 or 32 bits each.
    Float { n: u8, bits: u8 },
    /// R10G10B10A2.
    Rgb10A2 { uint: bool },
    /// R11G11B10 floats.
    Rg11B10,
    /// R9G9B9E5's shared exponent.
    Rgb9E5,
    /// A 24-bit depth in a 32-bit texel's low bits (D24S8's depth plane).
    Depth24,
    /// B8G8R8A8 or B8G8R8X8: R and B swapped.
    Bgra8,
}

impl Layout {
    /// The layout of a DXGI format, typeless ones read the way their family is mostly used.
    pub fn of(format: u32) -> Option<Layout> {
        use Layout::*;
        Some(match format {
            1 | 2 => Float { n: 4, bits: 32 },
            3 => Uint { n: 4, bits: 32 },
            5 | 6 => Float { n: 3, bits: 32 },
            9 | 10 => Float { n: 4, bits: 16 },
            11 => Unorm { n: 4, bits: 16 },
            12 => Uint { n: 4, bits: 16 },
            15 | 16 => Float { n: 2, bits: 32 },
            17 => Uint { n: 2, bits: 32 },
            19..=21 => Float { n: 1, bits: 32 },
            23 | 24 => Rgb10A2 { uint: false },
            25 => Rgb10A2 { uint: true },
            26 => Rg11B10,
            27..=29 => Unorm { n: 4, bits: 8 },
            30 => Uint { n: 4, bits: 8 },
            33 | 34 => Float { n: 2, bits: 16 },
            35 => Unorm { n: 2, bits: 16 },
            36 => Uint { n: 2, bits: 16 },
            39..=41 => Float { n: 1, bits: 32 },
            42 => Uint { n: 1, bits: 32 },
            44..=46 => Depth24,
            48 | 49 => Unorm { n: 2, bits: 8 },
            50 => Uint { n: 2, bits: 8 },
            53 | 54 => Float { n: 1, bits: 16 },
            55 | 56 => Unorm { n: 1, bits: 16 },
            57 => Uint { n: 1, bits: 16 },
            60 | 61 | 65 => Unorm { n: 1, bits: 8 },
            62 => Uint { n: 1, bits: 8 },
            67 => Rgb9E5,
            87..=93 => Bgra8,
            _ => return None,
        })
    }

    pub fn bytes(self) -> usize {
        match self {
            Layout::Unorm { n, bits } | Layout::Uint { n, bits } | Layout::Float { n, bits } => usize::from(n) * usize::from(bits) / 8,
            _ => 4,
        }
    }

    fn channels(self) -> usize {
        match self {
            Layout::Unorm { n, .. } | Layout::Uint { n, .. } | Layout::Float { n, .. } => usize::from(n),
            Layout::Rg11B10 | Layout::Rgb9E5 => 3,
            Layout::Depth24 => 1,
            _ => 4,
        }
    }

    fn is_unorm(self) -> bool {
        matches!(self, Layout::Unorm { .. } | Layout::Rgb10A2 { uint: false } | Layout::Bgra8 | Layout::Depth24)
    }

    /// One texel's channels (missing ones 0, alpha 1).
    fn read(self, t: &[u8]) -> [f32; 4] {
        let mut out = [0.0, 0.0, 0.0, 1.0];
        let word = |k: usize| u32::from_le_bytes([t[4 * k], t[4 * k + 1], t[4 * k + 2], t[4 * k + 3]]);
        match self {
            Layout::Unorm { n, bits } | Layout::Uint { n, bits } => {
                let unorm = matches!(self, Layout::Unorm { .. });
                let max = ((1u64 << bits) - 1) as f32;
                for (k, o) in out.iter_mut().enumerate().take(usize::from(n)) {
                    let v = match bits {
                        8 => u32::from(t[k]),
                        16 => u32::from(u16::from_le_bytes([t[2 * k], t[2 * k + 1]])),
                        _ => word(k),
                    } as f32;
                    *o = if unorm { v / max } else { v };
                }
            }
            Layout::Float { n, bits } => {
                for (k, o) in out.iter_mut().enumerate().take(usize::from(n)) {
                    *o = if bits == 16 { half(u16::from_le_bytes([t[2 * k], t[2 * k + 1]])) } else { f32::from_bits(word(k)) };
                }
            }
            Layout::Rgb10A2 { uint } => {
                let w = word(0);
                let (s, a) = if uint { (1.0, 1.0) } else { (1023.0, 3.0) };
                out = [(w & 1023) as f32 / s, ((w >> 10) & 1023) as f32 / s, ((w >> 20) & 1023) as f32 / s, (w >> 30) as f32 / a];
            }
            Layout::Rg11B10 => {
                let w = word(0);
                out[0] = small_float(w & 0x7ff, 6);
                out[1] = small_float((w >> 11) & 0x7ff, 6);
                out[2] = small_float(w >> 22, 5);
            }
            Layout::Rgb9E5 => {
                let w = word(0);
                let scale = 2f32.powi((w >> 27) as i32 - 15 - 9);
                out[0] = (w & 511) as f32 * scale;
                out[1] = ((w >> 9) & 511) as f32 * scale;
                out[2] = ((w >> 18) & 511) as f32 * scale;
            }
            Layout::Depth24 => out[0] = (word(0) & 0xff_ffff) as f32 / 16_777_215.0,
            Layout::Bgra8 => out = [t[2], t[1], t[0], t[3]].map(|b| f32::from(b) / 255.0),
        }
        out
    }
}

/// An IEEE half as an f32.
pub fn half(h: u16) -> f32 {
    let sign = if h & 0x8000 != 0 { -1.0 } else { 1.0 };
    let e = i32::from((h >> 10) & 31);
    let m = f32::from(h & 1023);
    sign * match e {
        0 => m * 2f32.powi(-24),
        31 if m == 0.0 => f32::INFINITY,
        31 => f32::NAN,
        _ => (1.0 + m / 1024.0) * 2f32.powi(e - 15),
    }
}

/// An unsigned float of 5 exponent bits and `mantissa` bits (R11G11B10's).
fn small_float(v: u32, mantissa: u32) -> f32 {
    let e = (v >> mantissa) as i32;
    let m = (v & ((1 << mantissa) - 1)) as f32 / (1u32 << mantissa) as f32;
    match e {
        0 => m * 2f32.powi(-14),
        31 if m == 0.0 => f32::INFINITY,
        31 => f32::NAN,
        _ => (1.0 + m) * 2f32.powi(e - 15),
    }
}

/// What a picture holds.
#[derive(Clone, Debug, PartialEq)]
pub struct Summary {
    pub channels: usize,
    pub min: [f32; 4],
    pub max: [f32; 4],
    pub mean: [f32; 4],
    /// Texels with a NaN or infinite channel, left out of the sums.
    pub not_finite: u64,
    /// Texels whose colour channels are all zero.
    pub zero: u64,
    pub texels: u64,
}

impl Summary {
    /// One line: `min/max/mean` of each channel the format has, zero and NaN counts.
    pub fn line(&self) -> String {
        let names = ["r", "g", "b", "a"];
        let mut s = String::new();
        for (k, name) in names.iter().enumerate().take(self.channels) {
            s += &format!("{name} {:.4}/{:.4}/{:.4} ", self.min[k], self.max[k], self.mean[k]);
        }
        let zero = if self.texels == 0 { 0.0 } else { self.zero as f64 * 100.0 / self.texels as f64 };
        s + &format!("(min/max/mean); {zero:.1}% zero, {} not finite, {} texels", self.not_finite, self.texels)
    }

    /// Whether the picture is black: every colour channel at most `1/255`.
    pub fn black(&self) -> bool {
        self.max.iter().take(self.channels.min(3)).all(|&v| v <= 1.0 / 255.0)
    }
}

/// A picture read back: `rows` rows of `width` texels, each row `pitch` bytes apart.
pub struct Picture<'a> {
    pub layout: Layout,
    pub bytes: &'a [u8],
    pub pitch: usize,
    pub width: u32,
    pub height: u32,
    /// Depth: stretched between its own min and max in the thumbnail.
    pub depth: bool,
}

impl Picture<'_> {
    fn texel(&self, x: u32, y: u32) -> Option<[f32; 4]> {
        let at = y as usize * self.pitch + x as usize * self.layout.bytes();
        self.bytes.get(at..at + self.layout.bytes()).map(|t| self.layout.read(t))
    }

    /// The summary over every texel, none when the bytes are short of `height` rows.
    pub fn summary(&self) -> Option<Summary> {
        let row = self.width as usize * self.layout.bytes();
        if self.height == 0 || self.width == 0 || self.bytes.len() < (self.height as usize - 1) * self.pitch + row {
            return None;
        }
        let channels = self.layout.channels();
        let (mut min, mut max, mut sum) = ([f32::INFINITY; 4], [f32::NEG_INFINITY; 4], [0f64; 4]);
        let (mut not_finite, mut zero, mut counted) = (0u64, 0u64, 0u64);
        for y in 0..self.height {
            for x in 0..self.width {
                let Some(t) = self.texel(x, y) else { continue };
                if t.iter().any(|v| !v.is_finite()) {
                    not_finite += 1;
                    continue;
                }
                if t.iter().take(channels.min(3)).all(|&v| v == 0.0) {
                    zero += 1;
                }
                for k in 0..4 {
                    min[k] = min[k].min(t[k]);
                    max[k] = max[k].max(t[k]);
                    sum[k] += f64::from(t[k]);
                }
                counted += 1;
            }
        }
        let n = counted.max(1) as f64;
        if counted == 0 {
            (min, max) = ([0.0; 4], [0.0; 4]);
        }
        Some(Summary {
            channels,
            min,
            max,
            mean: sum.map(|s| (s / n) as f32),
            not_finite,
            zero,
            texels: u64::from(self.width) * u64::from(self.height),
        })
    }

    /// An RGBA8 thumbnail at most `largest` texels on its longer side, sampled nearest, with its size.
    pub fn thumbnail(&self, summary: &Summary, largest: u32) -> (u32, u32, Vec<u8>) {
        let step = self.width.max(self.height).div_ceil(largest.max(1)).max(1);
        let (w, h) = (self.width.div_ceil(step), self.height.div_ceil(step));
        let colour = summary.channels.min(3);
        let peak = summary.max.iter().take(colour).fold(0f32, |a, &b| a.max(b));
        let scale = if self.layout.is_unorm() || peak <= 0.0 { 1.0 } else { 1.0 / peak };
        let (lo, span) = (summary.min[0], (summary.max[0] - summary.min[0]).max(f32::MIN_POSITIVE));
        let mut out = Vec::with_capacity((w * h * 4) as usize);
        for ty in 0..h {
            for tx in 0..w {
                let t = self.texel(tx * step, ty * step).unwrap_or([0.0; 4]);
                let rgb: [f32; 3] = if self.depth || colour == 1 {
                    let v = if self.depth { (t[0] - lo) / span } else { t[0] * scale };
                    [v; 3]
                } else {
                    [t[0] * scale, t[1] * scale, if colour > 2 { t[2] * scale } else { 0.0 }]
                };
                let byte = |v: f32| if v.is_finite() { (v.clamp(0.0, 1.0).sqrt() * 255.0 + 0.5) as u8 } else { 255 };
                out.extend([byte(rgb[0]), byte(rgb[1]), byte(rgb[2]), 255]);
            }
        }
        (w, h, out)
    }
}

/// An 8-bit RGB PNG of RGBA rows, none when `rgba` isn't `width` × `height` pixels.
pub fn png(width: u32, height: u32, rgba: &[u8]) -> Option<Vec<u8>> {
    let row = width as usize * 4;
    if width == 0 || height == 0 || rgba.len() != row * height as usize {
        return None;
    }
    let mut raw = Vec::with_capacity((width as usize * 3 + 1) * height as usize);
    for line in rgba.chunks_exact(row) {
        raw.push(0);
        for px in line.as_chunks::<4>().0 {
            raw.extend(&px[..3]);
        }
    }
    let mut out = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut header = Vec::with_capacity(13);
    header.extend(width.to_be_bytes());
    header.extend(height.to_be_bytes());
    header.extend([8, 2, 0, 0, 0]);
    chunk(&mut out, b"IHDR", &header);
    chunk(&mut out, b"IDAT", &miniz_oxide::deflate::compress_to_vec_zlib(&raw, 1));
    chunk(&mut out, b"IEND", &[]);
    Some(out)
}

fn chunk(out: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]) {
    out.extend((data.len() as u32).to_be_bytes());
    let start = out.len();
    out.extend(kind);
    out.extend(data);
    let crc =
        !out[start..].iter().fold(!0u32, |c, &b| (0..8).fold(c ^ u32::from(b), |c, _| (c >> 1) ^ (0xedb8_8320 & (c & 1).wrapping_neg())));
    out.extend(crc.to_be_bytes());
}

/// The printable text in a PIX event's payload: its ASCII or UTF-16 runs of 3 or more characters, joined.
pub fn pix_text(payload: &[u8]) -> String {
    let mut runs: Vec<String> = Vec::new();
    let mut cur = String::new();
    let flush = |cur: &mut String, runs: &mut Vec<String>| {
        if cur.chars().count() >= 3 {
            runs.push(std::mem::take(cur));
        }
        cur.clear();
    };
    let mut k = 0;
    while k < payload.len() {
        let b = payload[k];
        let printable = (0x20..0x7f).contains(&b);
        if printable {
            cur.push(b as char);
            k += if payload.get(k + 1) == Some(&0) && payload.get(k + 2).is_some_and(|c| (0x20..0x7f).contains(c)) { 2 } else { 1 };
        } else {
            flush(&mut cur, &mut runs);
            k += 1;
        }
    }
    flush(&mut cur, &mut runs);
    runs.join(" ")
}

/// Whether a texture of `width` by `height` is under `min_size` on both sides (`gpu.frame_diag_min_size`).
pub fn too_small(width: u64, height: u32, min_size: u32) -> bool {
    width < u64::from(min_size) && height < min_size
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_texture_is_too_small_only_when_both_sides_are_under_the_size() {
        assert!(!too_small(128, 128, 0), "0 copies every texture");
        assert!(too_small(512, 512, 960));
        assert!(!too_small(1920, 64, 960), "a wide strip is large");
        assert!(!too_small(64, 1080, 960), "a tall strip is large");
        assert!(!too_small(960, 540, 960), "the size itself is large enough");
        assert!(!too_small(u64::from(u32::MAX) + 1, 1, 960), "a buffer-wide width");
    }

    #[test]
    fn halves_read_as_ieee() {
        assert_eq!(half(0x3c00), 1.0);
        assert_eq!(half(0xc000), -2.0);
        assert_eq!(half(0), 0.0);
        assert!(half(0x7e00).is_nan());
        assert_eq!(half(0x0001), 2f32.powi(-24));
    }

    #[test]
    fn eleven_bit_floats_and_shared_exponents_read() {
        assert_eq!(Layout::Rg11B10.read(&(15u32 << 6).to_le_bytes())[0], 1.0);
        assert_eq!(Layout::Rg11B10.read(&((15u32 << 5) << 22).to_le_bytes())[2], 1.0);
        let one = (256u32) | (16 << 27);
        assert_eq!(Layout::Rgb9E5.read(&one.to_le_bytes())[0], 1.0);
    }

    #[test]
    fn a_black_target_summarizes_as_black_and_a_lit_one_does_not() {
        let black = vec![0u8; 4 * 4 * 4];
        let p = Picture { layout: Layout::of(28).unwrap(), bytes: &black, pitch: 16, width: 4, height: 4, depth: false };
        let s = p.summary().unwrap();
        assert!(s.black());
        assert_eq!(s.zero, 16);
        let mut lit = black.clone();
        lit[0] = 255;
        let p = Picture { bytes: &lit, ..p };
        let s = p.summary().unwrap();
        assert!(!s.black());
        assert_eq!(s.max[0], 1.0);
        assert!((s.mean[0] - 1.0 / 16.0).abs() < 1e-6);
    }

    #[test]
    fn bgra_swaps_red_and_blue() {
        assert_eq!(Layout::of(87).unwrap().read(&[10, 20, 255, 255])[0], 1.0);
    }

    #[test]
    fn hdr_pictures_are_scaled_by_their_peak_in_the_thumbnail() {
        let mut bytes = Vec::new();
        for v in [8.0f32, 4.0, 0.0, 1.0] {
            bytes.extend(v.to_le_bytes());
        }
        let p = Picture { layout: Layout::of(2).unwrap(), bytes: &bytes, pitch: 16, width: 1, height: 1, depth: false };
        let s = p.summary().unwrap();
        let (w, h, rgba) = p.thumbnail(&s, 64);
        assert_eq!((w, h), (1, 1));
        assert_eq!(rgba[0], 255);
        assert_eq!(rgba[1], (0.5f32.sqrt() * 255.0 + 0.5) as u8);
    }

    #[test]
    fn rows_short_of_the_height_give_no_summary() {
        let p = Picture { layout: Layout::of(28).unwrap(), bytes: &[0; 20], pitch: 16, width: 4, height: 2, depth: false };
        assert!(p.summary().is_none());
    }

    #[test]
    fn thumbnails_keep_the_aspect_and_fit() {
        let bytes = vec![0u8; 100 * 50 * 4];
        let p = Picture { layout: Layout::of(28).unwrap(), bytes: &bytes, pitch: 400, width: 100, height: 50, depth: false };
        let s = p.summary().unwrap();
        let (w, h, rgba) = p.thumbnail(&s, 32);
        assert_eq!((w, h), (25, 13));
        assert_eq!(rgba.len(), 25 * 13 * 4);
        assert!(png(w, h, &rgba).is_some_and(|b| b.starts_with(b"\x89PNG")));
    }

    #[test]
    fn pix_payloads_give_their_text() {
        let mut p = vec![1, 0, 0, 0, 0, 0, 0, 0];
        p.extend(b"Shadows");
        p.extend([0, 0, 9]);
        p.extend("GBuffer".encode_utf16().flat_map(u16::to_le_bytes));
        assert_eq!(pix_text(&p), "Shadows GBuffer");
    }
}
