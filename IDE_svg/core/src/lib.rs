use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};

use resvg::tiny_skia;
use usvg::{ImageHrefResolver, ImageKind, Node, Options, Resolvers, Size, Tree};

const CORE_VERSION: u32 = 0x0001_0000; // 1.0.0

const MAX_INPUT_BYTES: usize = 16 * 1024 * 1024;
const MAX_DIM: u64 = 16_384;
const MAX_PIXELS: u64 = 48_000_000;

const DEFAULT_W: f32 = 1280.0;
const DEFAULT_H: f32 = 640.0;

const MAX_XML_DEPTH: usize = 256;
const MAX_XML_ELEMENTS: usize = 200_000;
const MAX_TREE_NODES: usize = 500_000;
const MAX_PATH_COMMANDS: usize = 1_000_000;

const MAX_EMBED_COUNT: u32 = 32;
const MAX_EMBED_SIDE: u64 = 8_192;
const MAX_EMBED_TOTAL_PIXELS: u64 = 16_000_000;

const ERR_INVALID: i32 = -1;
const ERR_PARSE: i32 = -2;
const ERR_RENDER: i32 = -3;
const ERR_CANCELLED: i32 = -120;
const ERR_LIMIT: i32 = -1004;

// Newest render wins: starting a new svg_render bumps the epoch, and any
// earlier render sees the mismatch at the next node boundary and bails out.
static RENDER_EPOCH: AtomicU64 = AtomicU64::new(0);

fn render_stale(epoch: u64, cancel_addr: usize) -> bool {
    if RENDER_EPOCH.load(Ordering::Relaxed) != epoch {
        return true;
    }
    if cancel_addr != 0 && unsafe { std::ptr::read_volatile(cancel_addr as *const i32) } != 0 {
        return true;
    }
    false
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum EmbedFormat {
    Png,
    Jpeg,
    Gif,
    Webp,
}

#[derive(Default)]
struct ImageBudget {
    count: u32,
    total_pixels: u64,
    exceeded: bool,
}

struct XmlLimits {
    elements: usize,
    depth: usize,
}

struct Counts {
    nodes: usize,
    path_commands: usize,
}

struct SvgDoc {
    tree: Tree,
    out_w: u32,
    out_h: u32,
}

#[repr(C)]
struct SvgPixmap {
    pixmap: tiny_skia::Pixmap,
    width: u32,
    height: u32,
    premultiplied: u8,
}

fn version() -> u32 {
    CORE_VERSION
}

fn font_resolver() -> &'static usvg::FontdbResolver {
    static FONT: OnceLock<usvg::FontdbResolver> = OnceLock::new();
    FONT.get_or_init(usvg::FontdbResolver::system)
}

fn starts_with_ci(haystack: &[u8], needle: &[u8]) -> bool {
    haystack.len() >= needle.len()
        && haystack[..needle.len()]
            .iter()
            .zip(needle.iter())
            .all(|(a, b)| a.eq_ignore_ascii_case(b))
}

/// Allow a plain external DOCTYPE (for example the standard SVG 1.1 one
/// emitted by Illustrator) but reject internal subsets and nested
/// declarations, so entity expansion remains disabled.
fn skip_plain_doctype(data: &[u8], start: usize) -> Option<usize> {
    let prefix = b"<!doctype";
    if !starts_with_ci(&data[start..], prefix) {
        return None;
    }
    let mut quote = 0u8;
    let mut i = start + prefix.len();
    while i < data.len() {
        let b = data[i];
        if quote != 0 {
            if b == quote {
                quote = 0;
            }
        } else if b == b'"' || b == b'\'' {
            quote = b;
        } else if b == b'[' || b == b'<' {
            return None;
        } else if b == b'>' {
            return Some(i + 1);
        }
        i += 1;
    }
    None
}

fn scan_xml_limits(data: &[u8]) -> Result<XmlLimits, i32> {
    let len = data.len();
    let mut i = 0usize;
    let mut depth = 0usize;
    let mut elements = 0usize;

    while i < len {
        if data[i] != b'<' {
            i += 1;
            continue;
        }

        if data[i..].starts_with(b"<!--") {
            match data[i + 4..].windows(3).position(|w| w == b"-->") {
                Some(pos) => {
                    i = i + 4 + pos + 3;
                    continue;
                }
                None => break,
            }
        }
        if data[i..].starts_with(b"<![CDATA[") {
            match data[i + 9..].windows(3).position(|w| w == b"]]>") {
                Some(pos) => {
                    i = i + 9 + pos + 3;
                    continue;
                }
                None => break,
            }
        }
        if data[i..].starts_with(b"<?") {
            match data[i + 2..].windows(2).position(|w| w == b"?>") {
                Some(pos) => {
                    i = i + 2 + pos + 2;
                    continue;
                }
                None => break,
            }
        }
        if data[i..].starts_with(b"<!") {
            match skip_plain_doctype(data, i) {
                Some(next) => {
                    i = next;
                    continue;
                }
                None => return Err(ERR_PARSE),
            }
        }
        if data[i..].starts_with(b"</") {
            match data[i + 2..].iter().position(|&b| b == b'>') {
                Some(pos) => {
                    depth = depth.saturating_sub(1);
                    i = i + 2 + pos + 1;
                    continue;
                }
                None => break,
            }
        }

        // Opening tag: find its closing '>', respecting quotes.
        let mut j = i + 1;
        let mut quote = 0u8;
        while j < len {
            let b = data[j];
            if quote != 0 {
                if b == quote {
                    quote = 0;
                }
            } else if b == b'"' || b == b'\'' {
                quote = b;
            } else if b == b'>' {
                break;
            }
            j += 1;
        }
        if j >= len {
            break;
        }

        let mut name_end = i + 1;
        while name_end < j
            && !matches!(
                data[name_end],
                b' ' | b'\t' | b'\r' | b'\n' | b'/' | b'>'
            )
        {
            name_end += 1;
        }
        let name = &data[i + 1..name_end];
        if name.eq_ignore_ascii_case(b"script") {
            return Err(ERR_PARSE);
        }

        let mut k = j;
        while k > i + 1 && matches!(data[k - 1], b' ' | b'\t' | b'\r' | b'\n') {
            k -= 1;
        }
        let self_closing = k > i + 1 && data[k - 1] == b'/';

        elements += 1;
        if elements > MAX_XML_ELEMENTS {
            return Err(ERR_LIMIT);
        }
        depth += 1;
        if depth > MAX_XML_DEPTH {
            return Err(ERR_LIMIT);
        }
        if self_closing {
            depth -= 1;
        }

        i = j + 1;
    }

    Ok(XmlLimits { elements, depth })
}

fn magic_format(data: &[u8]) -> Option<EmbedFormat> {
    match imagesize::image_type(data).ok()? {
        imagesize::ImageType::Png => Some(EmbedFormat::Png),
        imagesize::ImageType::Jpeg => Some(EmbedFormat::Jpeg),
        imagesize::ImageType::Gif => Some(EmbedFormat::Gif),
        imagesize::ImageType::Webp => Some(EmbedFormat::Webp),
        _ => None,
    }
}

fn mime_format(mime: &str) -> Option<EmbedFormat> {
    match mime {
        "image/png" => Some(EmbedFormat::Png),
        "image/jpeg" | "image/jpg" => Some(EmbedFormat::Jpeg),
        "image/gif" => Some(EmbedFormat::Gif),
        "image/webp" => Some(EmbedFormat::Webp),
        _ => None,
    }
}

fn walk_group(group: &usvg::Group, counts: &mut Counts) -> bool {
    for node in group.children() {
        counts.nodes += 1;
        if counts.nodes > MAX_TREE_NODES {
            return false;
        }
        match node {
            Node::Group(g) => {
                if !walk_group(g, counts) {
                    return false;
                }
            }
            Node::Path(p) => {
                counts.path_commands = counts.path_commands.saturating_add(p.data().segments().count());
                if counts.path_commands > MAX_PATH_COMMANDS {
                    return false;
                }
            }
            _ => {}
        }
    }
    true
}

fn fit_dimensions(w: u64, h: u64) -> (u32, u32) {
    let w = w.max(1);
    let h = h.max(1);
    if w <= MAX_DIM && h <= MAX_DIM && w.saturating_mul(h) <= MAX_PIXELS {
        return (w as u32, h as u32);
    }

    let scale = (MAX_DIM as f64 / w as f64)
        .min(MAX_DIM as f64 / h as f64)
        .min((MAX_PIXELS as f64 / (w as f64 * h as f64)).sqrt());

    let mut nw = ((w as f64) * scale).floor().max(1.0) as u64;
    let mut nh = ((h as f64) * scale).floor().max(1.0) as u64;

    // Guard against floating point rounding.
    while nw > MAX_DIM {
        nw -= 1;
    }
    while nh > MAX_DIM {
        nh -= 1;
    }
    while nw.saturating_mul(nh) > MAX_PIXELS {
        if nw >= nh && nw > 1 {
            nw -= 1;
        } else if nh > 1 {
            nh -= 1;
        } else {
            break;
        }
    }
    (nw.max(1) as u32, nh.max(1) as u32)
}

fn trim_ascii(mut s: &[u8]) -> &[u8] {
    while let Some((&b, rest)) = s.split_first() {
        if b.is_ascii_whitespace() {
            s = rest;
        } else {
            break;
        }
    }
    while let Some((&b, rest)) = s.split_last() {
        if b.is_ascii_whitespace() {
            s = rest;
        } else {
            break;
        }
    }
    s
}

fn parse_percent(v: &[u8]) -> Option<f64> {
    let t = trim_ascii(v);
    let body = t.strip_suffix(b"%")?;
    let body = trim_ascii(body);
    let s = std::str::from_utf8(body).ok()?;
    s.parse::<f64>().ok()
}

fn fmt_num(v: f64) -> String {
    let mut s = format!("{:.4}", v.max(0.0));
    while s.ends_with('0') {
        s.pop();
    }
    if s.ends_with('.') {
        s.pop();
    }
    if s.is_empty() {
        "0".to_string()
    } else {
        s
    }
}

/// usvg 0.51 resolves explicit root width/height percentages against its
/// default view_box (100x100) instead of Options.default_size when there is no
/// viewBox. Rewrite only that case to the agreed 1280x640 fallback before
/// parsing, so measure and render paths stay consistent.
fn rewrite_root_percentages(data: &[u8]) -> Option<Vec<u8>> {
    let len = data.len();
    let mut i = 0usize;
    if data.starts_with(&[0xEF, 0xBB, 0xBF]) {
        i = 3;
    }

    // Find the first element start tag, skipping XML declarations/comments.
    let root_start = loop {
        while i < len && data[i].is_ascii_whitespace() {
            i += 1;
        }
        if i >= len {
            return None;
        }
        if data[i] != b'<' {
            return None;
        }
        if data[i..].starts_with(b"<?") {
            i = i + 2 + data[i + 2..].windows(2).position(|w| w == b"?>")? + 2;
            continue;
        }
        if data[i..].starts_with(b"<!--") {
            i = i + 4 + data[i + 4..].windows(3).position(|w| w == b"-->")? + 3;
            continue;
        }
        if data[i..].starts_with(b"<!") {
            i = skip_plain_doctype(data, i)?;
            continue;
        }
        break i;
    };

    let mut j = root_start + 1;
    let mut quote = 0u8;
    while j < len {
        let b = data[j];
        if quote != 0 {
            if b == quote {
                quote = 0;
            }
        } else if b == b'"' || b == b'\'' {
            quote = b;
        } else if b == b'>' {
            break;
        }
        j += 1;
    }
    if j >= len {
        return None;
    }
    let tag_end = j;

    let name_start = root_start + 1;
    let mut name_end = name_start;
    while name_end < tag_end
        && !matches!(data[name_end], b' ' | b'\t' | b'\r' | b'\n' | b'/' | b'>')
    {
        name_end += 1;
    }
    let raw_name = &data[name_start..name_end];
    let local_name = match raw_name.iter().rposition(|&b| b == b':') {
        Some(pos) => &raw_name[pos + 1..],
        None => raw_name,
    };
    if !local_name.eq_ignore_ascii_case(b"svg") {
        return None;
    }

    struct Attr {
        name_start: usize,
        name_end: usize,
        val_start: usize,
        val_end: usize,
    }
    let mut attrs = Vec::new();
    let mut p = name_end;
    while p < tag_end {
        while p < tag_end && data[p].is_ascii_whitespace() {
            p += 1;
        }
        if p >= tag_end || data[p] == b'/' {
            break;
        }
        let ns = p;
        while p < tag_end && !data[p].is_ascii_whitespace() && data[p] != b'=' {
            p += 1;
        }
        let ne = p;
        while p < tag_end && data[p].is_ascii_whitespace() {
            p += 1;
        }
        if p >= tag_end || data[p] != b'=' {
            continue;
        }
        p += 1;
        while p < tag_end && data[p].is_ascii_whitespace() {
            p += 1;
        }
        if p >= tag_end || (data[p] != b'"' && data[p] != b'\'') {
            while p < tag_end && !data[p].is_ascii_whitespace() {
                p += 1;
            }
            continue;
        }
        let q = data[p];
        p += 1;
        let vs = p;
        while p < tag_end && data[p] != q {
            p += 1;
        }
        let ve = p;
        if p < tag_end {
            p += 1;
        }
        attrs.push(Attr {
            name_start: ns,
            name_end: ne,
            val_start: vs,
            val_end: ve,
        });
    }

    if attrs.iter().any(|a| {
        let n = &data[a.name_start..a.name_end];
        n.eq_ignore_ascii_case(b"viewBox") || n.eq_ignore_ascii_case(b"viewbox")
    }) {
        return None;
    }

    let mut replacements: Vec<(usize, usize, f64, f64)> = Vec::new();
    for a in &attrs {
        let n = &data[a.name_start..a.name_end];
        let dim = if n.eq_ignore_ascii_case(b"width") {
            DEFAULT_W as f64
        } else if n.eq_ignore_ascii_case(b"height") {
            DEFAULT_H as f64
        } else {
            continue;
        };
        if let Some(pct) = parse_percent(&data[a.val_start..a.val_end]) {
            if pct.is_finite() && pct >= 0.0 {
                replacements.push((a.val_start, a.val_end, dim, pct));
            }
        }
    }
    if replacements.is_empty() {
        return None;
    }
    replacements.sort_by_key(|r| r.0);

    let mut out = Vec::with_capacity(data.len() + 32);
    let mut cur = 0usize;
    for (vs, ve, dim, pct) in replacements {
        if vs < cur {
            continue;
        }
        out.extend_from_slice(&data[cur..vs]);
        out.extend_from_slice(fmt_num(dim * pct / 100.0).as_bytes());
        cur = ve;
    }
    out.extend_from_slice(&data[cur..]);
    Some(out)
}

fn parse_svg(data: &[u8]) -> Result<SvgDoc, i32> {
    if data.is_empty() || data.len() > MAX_INPUT_BYTES {
        return Err(ERR_LIMIT);
    }

    let _ = scan_xml_limits(data)?;
    let rewritten = rewrite_root_percentages(data);
    let parse_data = rewritten.as_deref().unwrap_or(data);

    let budget = Arc::new(Mutex::new(ImageBudget::default()));
    let budget_data = budget.clone();

    let resolve_data: usvg::ImageHrefDataResolverFn<'static> =
        Box::new(move |mime, data, _opts, _resolvers| {
            let mut b = match budget_data.lock() {
                Ok(g) => g,
                Err(_) => return None,
            };
            if b.exceeded {
                return None;
            }
            let expected = match mime_format(mime) {
                Some(f) => f,
                None => {
                    b.exceeded = true;
                    return None;
                }
            };
            let actual = match magic_format(data.as_slice()) {
                Some(f) => f,
                None => {
                    b.exceeded = true;
                    return None;
                }
            };
            if expected != actual {
                b.exceeded = true;
                return None;
            }
            let size = match imagesize::blob_size(data.as_slice()) {
                Ok(s) => s,
                Err(_) => {
                    b.exceeded = true;
                    return None;
                }
            };
            if size.width == 0
                || size.height == 0
                || (size.width as u64) > MAX_EMBED_SIDE
                || (size.height as u64) > MAX_EMBED_SIDE
            {
                b.exceeded = true;
                return None;
            }
            b.count = b.count.saturating_add(1);
            if b.count > MAX_EMBED_COUNT {
                b.exceeded = true;
                return None;
            }
            b.total_pixels = b
                .total_pixels
                .saturating_add((size.width as u64).saturating_mul(size.height as u64));
            if b.total_pixels > MAX_EMBED_TOTAL_PIXELS {
                b.exceeded = true;
                return None;
            }

            Some(match actual {
                EmbedFormat::Png => ImageKind::PNG(data),
                EmbedFormat::Jpeg => ImageKind::JPEG(data),
                EmbedFormat::Gif => ImageKind::GIF(data),
                EmbedFormat::Webp => ImageKind::WEBP(data),
            })
        });

    let resolve_string: usvg::ImageHrefStringResolverFn<'static> =
        Box::new(|_href, _opts, _resolvers| None);

    let resolvers = Resolvers {
        image_href: ImageHrefResolver {
            resolve_data,
            resolve_string,
        },
        font: font_resolver(),
    };

    let mut options = Options::default();
    options.dpi = 96.0;
    options.default_size = Size::from_wh(DEFAULT_W, DEFAULT_H).unwrap();
    options.max_depth = MAX_XML_DEPTH as u32;
    options.font_family = "Arial".to_string();
    options.languages = vec!["zh-CN".to_string(), "en".to_string()];

    let tree = Tree::from_data(parse_data, &options, &resolvers).map_err(|_| ERR_PARSE)?;

    if budget.lock().map(|b| b.exceeded).unwrap_or(true) {
        return Err(ERR_LIMIT);
    }

    let mut counts = Counts {
        nodes: 0,
        path_commands: 0,
    };
    if !walk_group(tree.root(), &mut counts) {
        return Err(ERR_LIMIT);
    }

    let size = tree.size();
    let wf = size.width();
    let hf = size.height();
    if !wf.is_finite() || !hf.is_finite() || wf <= 0.0 || hf <= 0.0 {
        return Err(ERR_PARSE);
    }

    let raw_w = wf.ceil().max(1.0) as u64;
    let raw_h = hf.ceil().max(1.0) as u64;
    let (out_w, out_h) = fit_dimensions(raw_w, raw_h);

    Ok(SvgDoc {
        tree,
        out_w,
        out_h,
    })
}

fn measure_svg(data: &[u8], out_w: *mut u32, out_h: *mut u32) -> i32 {
    if out_w.is_null() || out_h.is_null() {
        return ERR_INVALID;
    }
    unsafe {
        *out_w = 0;
        *out_h = 0;
    }
    match parse_svg(data) {
        Ok(doc) => {
            unsafe {
                *out_w = doc.out_w;
                *out_h = doc.out_h;
            }
            0
        }
        Err(e) => e,
    }
}

fn parse_doc(data: &[u8], out_doc: *mut *mut SvgDoc) -> i32 {
    if out_doc.is_null() {
        return ERR_INVALID;
    }
    unsafe {
        *out_doc = std::ptr::null_mut();
    }
    match parse_svg(data) {
        Ok(doc) => {
            unsafe {
                *out_doc = Box::into_raw(Box::new(doc));
            }
            0
        }
        Err(e) => e,
    }
}

fn render_parallel(tree: &Tree, width: u32, height: u32, sx: f32, sy: f32, epoch: u64, cancel: *const i32) -> Result<Option<tiny_skia::Pixmap>, ()> {
    let cancel_addr = cancel as usize;
    if render_stale(epoch, cancel_addr) {
        return Err(());
    }
    let children = tree.root().children();
    if children.len() < 4 {
        return Ok(None);
    }
    // Bucket-parallel compositing keeps every node on the full canvas, so tiny-skia
    // clips paths exactly like the single-threaded path. That is only valid when
    // root children blend normally (source-over) and never blend against siblings.
    for node in children {
        if let usvg::Node::Group(g) = node {
            if g.blend_mode() != usvg::BlendMode::Normal {
                return Ok(None);
            }
        }
    }

    let pixels = width as u64 * height as u64;
    if pixels < 300_000 {
        return Ok(None);
    }
    let bytes_per_layer = pixels.saturating_mul(4);
    let budget = 96u64 * 1024 * 1024;
    let max_by_mem = (budget / bytes_per_layer.max(1)).max(1) as usize;
    let env_cap = std::env::var("SVG_THREADS")
        .ok()
        .and_then(|s| s.parse::<usize>().ok())
        .filter(|&n| n > 0)
        .unwrap_or(usize::MAX);
    let threads = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(1)
        .min(8)
        .min(max_by_mem)
        .min(env_cap)
        .min(children.len() / 2);
    if threads < 2 {
        return Ok(None);
    }

    let mut weights = Vec::with_capacity(children.len());
    for node in children {
        let w = match node.abs_layer_bounding_box() {
            Some(b) => {
                let x0 = (b.x() * sx).clamp(0.0, width as f32);
                let y0 = (b.y() * sy).clamp(0.0, height as f32);
                let x1 = (b.right() * sx).clamp(0.0, width as f32);
                let y1 = (b.bottom() * sy).clamp(0.0, height as f32);
                ((x1 - x0).max(0.0) * (y1 - y0).max(0.0)).max(1.0) as f64
            }
            None => 0.5,
        };
        weights.push(w);
    }
    let total: f64 = weights.iter().sum();
    let mut ranges: Vec<(usize, usize)> = Vec::with_capacity(threads);
    let mut start = 0usize;
    let mut acc = 0.0f64;
    for t in 1..threads {
        let target = total * t as f64 / threads as f64;
        let mut end = start;
        while end < children.len() && acc + weights[end] * 0.5 < target {
            acc += weights[end];
            end += 1;
        }
        if end > start && (children.len() - end) >= (threads - t) {
            ranges.push((start, end));
            start = end;
        }
    }
    if start < children.len() {
        ranges.push((start, children.len()));
    }
    if ranges.len() < 2 {
        return Ok(None);
    }
    if render_stale(epoch, cancel_addr) {
        return Err(());
    }

    let results: Vec<Option<tiny_skia::Pixmap>> = std::thread::scope(|scope| {
        let handles: Vec<_> = ranges
            .iter()
            .map(|&(start, end)| {
                scope.spawn(move || {
                    if render_stale(epoch, cancel_addr) {
                        return None;
                    }
                    let mut pix = tiny_skia::Pixmap::new(width, height)?;
                    for node in &children[start..end] {
                        if render_stale(epoch, cancel_addr) {
                            return None;
                        }
                        let bbox = match node.abs_layer_bounding_box() {
                            Some(b) => b,
                            None => continue,
                        };
                        let transform = tiny_skia::Transform::from_scale(sx, sy)
                            .post_translate(sx * bbox.x(), sy * bbox.y());
                        resvg::render_node(node, transform, &mut pix.as_mut())?;
                    }
                    if render_stale(epoch, cancel_addr) {
                        return None;
                    }
                    Some(pix)
                })
            })
            .collect();
        handles
            .into_iter()
            .map(|h| h.join().ok().flatten())
            .collect()
    });
    if render_stale(epoch, cancel_addr) {
        return Err(());
    }

    let mut buckets: Vec<tiny_skia::Pixmap> = Vec::with_capacity(results.len());
    for r in results {
        buckets.push(match r {
            Some(p) => p,
            None => return Ok(None),
        });
    }
    let mut out = buckets.remove(0);
    let paint = tiny_skia::PixmapPaint {
        opacity: 1.0,
        blend_mode: tiny_skia::BlendMode::SourceOver,
        quality: tiny_skia::FilterQuality::Nearest,
    };
    for bucket in &buckets {
        if render_stale(epoch, cancel_addr) {
            return Err(());
        }
        out.as_mut().draw_pixmap(
            0,
            0,
            bucket.as_ref(),
            &paint,
            tiny_skia::Transform::identity(),
            None,
        );
    }
    Ok(Some(out))
}

fn render_doc(doc: *mut SvgDoc, width: u32, height: u32, out_pix: *mut *mut SvgPixmap, cancel: *const i32) -> i32 {
    let cancel_addr = cancel as usize;
    if doc.is_null() || out_pix.is_null() || width == 0 || height == 0 {
        return ERR_INVALID;
    }
    unsafe {
        *out_pix = std::ptr::null_mut();
        let d = &*doc;
        if width != d.out_w || height != d.out_h {
            return ERR_INVALID;
        }
        let size = d.tree.size();
        if size.width() <= 0.0 || size.height() <= 0.0 {
            return ERR_RENDER;
        }
        let sx = width as f32 / size.width();
        let sy = height as f32 / size.height();
        let epoch = RENDER_EPOCH.fetch_add(1, Ordering::SeqCst) + 1;
        let pixmap = match render_parallel(&d.tree, width, height, sx, sy, epoch, cancel) {
            Ok(Some(p)) => p,
            Err(()) => return ERR_CANCELLED,
            Ok(None) => {
                if render_stale(epoch, cancel_addr) {
                    return ERR_CANCELLED;
                }
                let mut pixmap = match tiny_skia::Pixmap::new(width, height) {
                    Some(p) => p,
                    None => return ERR_RENDER,
                };
                let transform = tiny_skia::Transform::from_scale(sx, sy);
                resvg::render(&d.tree, transform, &mut pixmap.as_mut());
                if render_stale(epoch, cancel_addr) {
                    return ERR_CANCELLED;
                }
                pixmap
            }
        };
        let p = Box::new(SvgPixmap {
            pixmap,
            width,
            height,
            premultiplied: 1,
        });
        *out_pix = Box::into_raw(p);
        0
    }
}

#[no_mangle]
pub extern "C" fn svg_core_version() -> u32 {
    version()
}

#[no_mangle]
pub extern "C" fn svg_measure(
    data: *const u8,
    len: usize,
    out_w: *mut u32,
    out_h: *mut u32,
) -> i32 {
    let r = catch_unwind(AssertUnwindSafe(|| {
        if data.is_null() || len == 0 {
            return ERR_INVALID;
        }
        let slice = unsafe { std::slice::from_raw_parts(data, len) };
        measure_svg(slice, out_w, out_h)
    }));
    r.unwrap_or(ERR_RENDER)
}

#[no_mangle]
pub extern "C" fn svg_parse(
    data: *const u8,
    len: usize,
    out_doc: *mut *mut SvgDoc,
) -> i32 {
    let r = catch_unwind(AssertUnwindSafe(|| {
        if data.is_null() || len == 0 {
            return ERR_INVALID;
        }
        let slice = unsafe { std::slice::from_raw_parts(data, len) };
        parse_doc(slice, out_doc)
    }));
    r.unwrap_or(ERR_RENDER)
}

#[no_mangle]
pub extern "C" fn svg_cancel_render() {
    RENDER_EPOCH.fetch_add(1, Ordering::SeqCst);
}

#[no_mangle]
pub extern "C" fn svg_render(
    doc: *mut SvgDoc,
    width: u32,
    height: u32,
    out_pix: *mut *mut SvgPixmap,
) -> i32 {
    let r = catch_unwind(AssertUnwindSafe(|| render_doc(doc, width, height, out_pix, std::ptr::null())));
    r.unwrap_or(ERR_RENDER)
}

#[no_mangle]
pub extern "C" fn svg_render_cancellable(
    doc: *mut SvgDoc,
    width: u32,
    height: u32,
    out_pix: *mut *mut SvgPixmap,
    cancel_flag: *const i32,
) -> i32 {
    let r = catch_unwind(AssertUnwindSafe(|| render_doc(doc, width, height, out_pix, cancel_flag)));
    r.unwrap_or(ERR_RENDER)
}

#[no_mangle]
pub extern "C" fn svg_pixmap_data(p: *const SvgPixmap) -> *const u8 {
    if p.is_null() {
        return std::ptr::null();
    }
    unsafe { (*p).pixmap.data().as_ptr() }
}

#[no_mangle]
pub extern "C" fn svg_pixmap_width(p: *const SvgPixmap) -> u32 {
    if p.is_null() {
        return 0;
    }
    unsafe { (*p).width }
}

#[no_mangle]
pub extern "C" fn svg_pixmap_height(p: *const SvgPixmap) -> u32 {
    if p.is_null() {
        return 0;
    }
    unsafe { (*p).height }
}

#[no_mangle]
pub extern "C" fn svg_pixmap_stride(p: *const SvgPixmap) -> usize {
    if p.is_null() {
        return 0;
    }
    unsafe { (*p).width as usize * 4 }
}

#[no_mangle]
pub extern "C" fn svg_pixmap_is_premultiplied(p: *const SvgPixmap) -> u32 {
    if p.is_null() {
        return 0;
    }
    unsafe { (*p).premultiplied as u32 }
}

#[no_mangle]
pub extern "C" fn svg_pixmap_free(p: *mut SvgPixmap) {
    if p.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
        drop(Box::from_raw(p));
    }));
}

#[no_mangle]
pub extern "C" fn svg_doc_free(doc: *mut SvgDoc) {
    if doc.is_null() {
        return;
    }
    let _ = catch_unwind(AssertUnwindSafe(|| unsafe {
        drop(Box::from_raw(doc));
    }));
}