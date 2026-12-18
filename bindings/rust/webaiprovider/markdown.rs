//! Bounded, non-recursive scanning of inline references in assembled output.
use std::borrow::Cow;

fn escaped(s: &[u8], i: usize) -> bool {
    s.get(i) == Some(&b'\\') && s.get(i + 1).is_some_and(u8::is_ascii_punctuation)
}

fn unescape(s: &str) -> Cow<'_, str> {
    if !s.contains('\\') {
        return Cow::Borrowed(s);
    }
    let mut text = String::with_capacity(s.len());
    let mut chars = s.chars().peekable();
    while let Some(ch) = chars.next() {
        if ch == '\\' && chars.peek().is_some_and(char::is_ascii_punctuation) {
            text.push(chars.next().unwrap());
        } else {
            text.push(ch);
        }
    }
    Cow::Owned(text)
}

fn destination(line: &str, mut i: usize) -> Option<(Cow<'_, str>, usize)> {
    let b = line.as_bytes();
    let space = |i: &mut usize| {
        while matches!(b.get(*i), Some(b' ' | b'\t')) {
            *i += 1;
        }
    };
    space(&mut i);
    let angle = b.get(i) == Some(&b'<');
    i += usize::from(angle);
    let start = i;
    let mut depth = 0;
    while i - start <= 8192 {
        let c = *b.get(i)?;
        if escaped(b, i) {
            i += 2;
            continue;
        }
        if (angle && c == b'>')
            || (!angle && ((depth == 0 && c == b')') || c.is_ascii_whitespace()))
        {
            break;
        }
        match c {
            b'<' | b'>' => return None,
            b'(' if !angle => {
                depth += 1;
                if depth > 16 {
                    return None;
                }
            }
            b')' if !angle => depth -= 1,
            _ => {}
        }
        i += 1;
    }
    if depth != 0 || i == start || i - start > 8192 {
        return None;
    }
    let url = unescape(&line[start..i]);
    if url
        .chars()
        .any(|c| c.is_control() || c.is_whitespace() || c == '\\')
    {
        return None;
    }
    i += usize::from(angle);
    let stop = i;
    space(&mut i);
    if i > stop && matches!(b.get(i), Some(b'"' | b'\'' | b'(')) {
        let close = if b[i] == b'(' { b')' } else { b[i] };
        i += 1;
        let title = i;
        while *b.get(i)? != close {
            if i - title >= 1024 {
                return None;
            }
            i += if escaped(b, i) { 2 } else { 1 };
        }
        if i - title > 1024 {
            return None;
        }
        i += 1;
        space(&mut i);
    }
    (b.get(i) == Some(&b')')).then_some((url, i + 1))
}

pub(crate) fn links(text: &str, mut consume: impl FnMut(&str, &str) -> bool) {
    let mut fence = None;
    let mut labels = Vec::new();
    for line in text.lines() {
        let trimmed = line.trim_start_matches(' ');
        let marker = trimmed.as_bytes().first().copied();
        if line.len() - trimmed.len() <= 3 && matches!(marker, Some(b'`' | b'~')) {
            let width = trimmed.bytes().take_while(|c| Some(*c) == marker).count();
            if width >= 3 {
                match fence {
                    None => fence = Some((marker, width)),
                    Some((ch, len))
                        if ch == marker && width >= len && trimmed[width..].trim().is_empty() =>
                    {
                        fence = None
                    }
                    _ => {}
                }
                continue;
            }
        }
        if fence.is_some() || !line.contains("](") {
            continue;
        }
        labels.clear();
        let b = line.as_bytes();
        let mut i = 0;
        while i < b.len() {
            if escaped(b, i) {
                i += 2;
                continue;
            }
            let c = b[i];
            i += 1;
            match c {
                b'`' => {
                    let start = i - 1;
                    while b.get(i) == Some(&c) {
                        i += 1;
                    }
                    let ticks = &line[start..i];
                    let Some(end) = line[i..].find(ticks) else {
                        break;
                    };
                    i += end + ticks.len();
                }
                b'[' => {
                    if labels.len() == 16 {
                        labels.clear();
                    }
                    labels.push(i);
                }
                b']' => {
                    let Some(from) = labels.pop() else {
                        continue;
                    };
                    if b.get(i) != Some(&b'(') || i - from > 1025 {
                        continue;
                    }
                    if let Some((url, end)) = destination(line, i + 1) {
                        if !consume(&unescape(&line[from..i - 1]), &url) {
                            return;
                        }
                        i = end;
                        labels.clear();
                    }
                }
                _ => {}
            }
        }
    }
}
