use crate::error::{Result, ZoteroMcpError};
use serde::{Deserialize, Serialize};
use std::path::Path;

pub const DEFAULT_CONTEXT_CHARS: usize = 160;
pub const DEFAULT_MAX_SNIPPETS: usize = 10;

/// How page numbers were determined for verbatim snippet extraction.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum PageAnchorKind {
    /// Exact 1-based pages from `pdftotext` form-feed (`\x0c`) breaks on the local PDF.
    PdftotextFormFeed,
    /// Exact 1-based pages from form-feed (`\x0c`) breaks already present in full text.
    FulltextFormFeed,
    /// Proportional page estimate from character offset and reported `total_pages`.
    Estimated,
    /// No page breaks or multi-page count available; treated as page 1.
    SinglePage,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct PageAnchoredSnippet {
    /// 1-based page number.
    pub page: u32,
    /// 0-based Unicode scalar offset of the match within the page text.
    pub page_char_offset: usize,
    /// Verbatim matched substring as it appears in the document.
    pub matched_text: String,
    /// Verbatim excerpt surrounding the match (bounded to the page).
    pub snippet: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct PaperSnippetResult {
    pub item_key: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub paper_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub attachment_key: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub query: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub page_filter: Option<u32>,
    pub total_pages: u32,
    pub page_anchor_kind: PageAnchorKind,
    pub total_matches: usize,
    pub returned_matches: usize,
    pub snippets: Vec<PageAnchoredSnippet>,
}

#[derive(Debug, Clone)]
pub struct SnippetQueryOptions {
    pub query: Option<String>,
    pub page: Option<u32>,
    pub context_chars: usize,
    pub max_snippets: usize,
    pub case_sensitive: bool,
}

impl Default for SnippetQueryOptions {
    fn default() -> Self {
        Self {
            query: None,
            page: None,
            context_chars: DEFAULT_CONTEXT_CHARS,
            max_snippets: DEFAULT_MAX_SNIPPETS,
            case_sensitive: false,
        }
    }
}

/// Split raw text into `(pages, PageAnchorKind)` using form-feeds when present,
/// or proportional slicing when `reported_total_pages > 1`.
pub fn split_into_pages(
    content: &str,
    reported_total_pages: Option<u32>,
    from_pdftotext: bool,
) -> (Vec<String>, PageAnchorKind) {
    if content.contains('\u{000c}') {
        let mut pages: Vec<String> = content.split('\u{000c}').map(ToOwned::to_owned).collect();
        // `pdftotext` usually emits a trailing form-feed after the last page.
        if pages.len() > 1 && pages.last().is_some_and(|p| p.trim().is_empty()) {
            pages.pop();
        }
        let kind = if from_pdftotext {
            PageAnchorKind::PdftotextFormFeed
        } else {
            PageAnchorKind::FulltextFormFeed
        };
        return (pages, kind);
    }

    if let Some(total) = reported_total_pages
        && total > 1
        && !content.is_empty()
    {
        let total_usize = total as usize;
        let chars: Vec<(usize, char)> = content.char_indices().collect();
        let total_chars = chars.len();
        let mut pages = Vec::with_capacity(total_usize);
        for p in 0..total_usize {
            let start_idx = (p * total_chars) / total_usize;
            let end_idx = ((p + 1) * total_chars) / total_usize;
            let start_byte = chars.get(start_idx).map_or(content.len(), |(b, _)| *b);
            let end_byte = chars.get(end_idx).map_or(content.len(), |(b, _)| *b);
            pages.push(content[start_byte..end_byte].to_string());
        }
        return (pages, PageAnchorKind::Estimated);
    }

    (vec![content.to_string()], PageAnchorKind::SinglePage)
}

/// Run `pdftotext -enc UTF-8 <pdf> -` preserving raw `\x0c` page breaks.
pub async fn extract_raw_pdftotext_pages(pdf_path: &Path) -> Option<String> {
    let output = tokio::time::timeout(
        std::time::Duration::from_secs(30),
        tokio::process::Command::new("pdftotext")
            .args(["-enc", "UTF-8"])
            .arg(pdf_path)
            .arg("-")
            .stdin(std::process::Stdio::null())
            .stderr(std::process::Stdio::null())
            .kill_on_drop(true)
            .output(),
    )
    .await
    .ok()?
    .ok()?;
    if !output.status.success() {
        return None;
    }
    let text = String::from_utf8(output.stdout).ok()?;
    if text.trim().is_empty() {
        return None;
    }
    Some(text)
}

/// Extract page-anchored verbatim snippets from pre-split pages.
pub fn extract_snippets(
    item_key: &str,
    paper_id: Option<String>,
    attachment_key: Option<String>,
    pages: &[String],
    page_anchor_kind: PageAnchorKind,
    opts: &SnippetQueryOptions,
) -> Result<PaperSnippetResult> {
    let total_pages = pages.len().max(1) as u32;

    if let Some(page_num) = opts.page
        && (page_num == 0 || page_num > total_pages)
    {
        return Err(ZoteroMcpError::InvalidInput(format!(
            "page {page_num} is out of range for item '{item_key}' (valid pages: 1..={total_pages}).\nTry:\n  paperbridge papers query --key {item_key} --page 1"
        )));
    }

    let query = opts
        .query
        .as_deref()
        .map(str::trim)
        .filter(|q| !q.is_empty());

    // Page-only mode: return verbatim text of the requested page.
    if query.is_none() {
        let Some(page_num) = opts.page else {
            return Err(ZoteroMcpError::InvalidInput(
                "specify --selector, --snippet <TEXT>, or --page <N>.\nTry:\n  paperbridge papers query --key <KEY> --snippet \"method\""
                    .to_string(),
            ));
        };
        let page_text = pages
            .get((page_num - 1) as usize)
            .map(String::as_str)
            .unwrap_or("");
        let snippets = if page_text.trim().is_empty() {
            Vec::new()
        } else {
            vec![PageAnchoredSnippet {
                page: page_num,
                page_char_offset: 0,
                matched_text: String::new(),
                snippet: page_text.to_string(),
            }]
        };
        let count = snippets.len();
        return Ok(PaperSnippetResult {
            item_key: item_key.to_string(),
            paper_id,
            attachment_key,
            query: None,
            page_filter: Some(page_num),
            total_pages,
            page_anchor_kind,
            total_matches: count,
            returned_matches: count,
            snippets,
        });
    }

    let needle = query.unwrap();
    let max_snippets = opts.max_snippets.max(1);
    let mut total_matches = 0usize;
    let mut snippets = Vec::new();

    for (idx, page_text) in pages.iter().enumerate() {
        let page_num = (idx + 1) as u32;
        if let Some(filter) = opts.page
            && filter != page_num
        {
            continue;
        }
        let matches = find_verbatim_matches(page_text, needle, opts.case_sensitive);
        for (start_byte, end_byte) in matches {
            total_matches += 1;
            if snippets.len() >= max_snippets {
                continue;
            }
            let page_char_offset = page_text[..start_byte].chars().count();
            let matched_text = page_text[start_byte..end_byte].to_string();
            let snippet =
                slice_verbatim_context(page_text, start_byte, end_byte, opts.context_chars);
            snippets.push(PageAnchoredSnippet {
                page: page_num,
                page_char_offset,
                matched_text,
                snippet,
            });
        }
    }

    Ok(PaperSnippetResult {
        item_key: item_key.to_string(),
        paper_id,
        attachment_key,
        query: Some(needle.to_string()),
        page_filter: opts.page,
        total_pages,
        page_anchor_kind,
        total_matches,
        returned_matches: snippets.len(),
        snippets,
    })
}

/// Find non-overlapping `(start_byte, end_byte)` spans in `haystack` matching `needle`.
/// Preserves exact byte indices in `haystack` even for case-insensitive Unicode matches.
fn find_verbatim_matches(
    haystack: &str,
    needle: &str,
    case_sensitive: bool,
) -> Vec<(usize, usize)> {
    if needle.is_empty() || haystack.is_empty() {
        return Vec::new();
    }

    if case_sensitive {
        return haystack
            .match_indices(needle)
            .map(|(start, m)| (start, start + m.len()))
            .collect();
    }

    // Build a lowercase string with a byte-offset map back into `haystack`
    // so Unicode case folding (which can change UTF-8 byte lengths) never panics
    // or shifts byte offsets.
    let mut lower_haystack = String::with_capacity(haystack.len());
    let mut byte_map: Vec<usize> = Vec::with_capacity(haystack.len() + 1);
    for (orig_byte, ch) in haystack.char_indices() {
        for lc in ch.to_lowercase() {
            let mut buf = [0u8; 4];
            let encoded = lc.encode_utf8(&mut buf);
            for _ in encoded.as_bytes() {
                byte_map.push(orig_byte);
            }
            lower_haystack.push(lc);
        }
    }
    byte_map.push(haystack.len());

    let lower_needle = needle.to_lowercase();
    let mut out = Vec::new();
    let mut search_from = 0usize;
    while let Some(rel) = lower_haystack[search_from..].find(&lower_needle) {
        let low_start = search_from + rel;
        let low_end = low_start + lower_needle.len();
        let orig_start = byte_map[low_start];
        let orig_end = byte_map[low_end];
        if orig_start < orig_end
            && haystack.is_char_boundary(orig_start)
            && haystack.is_char_boundary(orig_end)
        {
            out.push((orig_start, orig_end));
        }
        search_from = low_end;
    }
    out
}

fn slice_verbatim_context(
    text: &str,
    match_start: usize,
    match_end: usize,
    context_chars: usize,
) -> String {
    let prefix = &text[..match_start];
    let suffix = &text[match_end..];

    let start_byte = if context_chars == 0 {
        match_start
    } else {
        prefix
            .char_indices()
            .rev()
            .nth(context_chars.saturating_sub(1))
            .map_or(0, |(idx, _)| idx)
    };

    let end_byte = suffix
        .char_indices()
        .take(context_chars)
        .last()
        .map_or(match_end, |(idx, ch)| match_end + idx + ch.len_utf8());

    text[start_byte..end_byte].to_string()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn form_feed_pages_anchor_verbatim_snippets_to_exact_pages() {
        let raw = "Page one intro text.\n\u{000c}Page two discusses Constant-Time execution in detail.\n\u{000c}Page three repeats constant-time verification.\n\u{000c}";
        let (pages, kind) = split_into_pages(raw, Some(3), true);
        assert_eq!(kind, PageAnchorKind::PdftotextFormFeed);
        assert_eq!(pages.len(), 3);

        let result = extract_snippets(
            "ITEM1",
            None,
            Some("ATT1".to_string()),
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("constant-time".to_string()),
                page: None,
                context_chars: 40,
                max_snippets: 10,
                case_sensitive: false,
            },
        )
        .unwrap();

        assert_eq!(result.total_pages, 3);
        assert_eq!(result.total_matches, 2);
        assert_eq!(result.returned_matches, 2);
        assert_eq!(result.snippets[0].page, 2);
        assert_eq!(result.snippets[0].matched_text, "Constant-Time");
        assert!(
            result.snippets[0]
                .snippet
                .contains("Constant-Time execution")
        );
        assert_eq!(result.snippets[1].page, 3);
        assert_eq!(result.snippets[1].matched_text, "constant-time");
    }

    #[test]
    fn page_filter_and_page_only_mode_work() {
        let raw = "  First page body.\n\u{000c}Second page target phrase.\u{000c}Third page target phrase.";
        let (pages, kind) = split_into_pages(raw, None, false);
        assert_eq!(kind, PageAnchorKind::FulltextFormFeed);

        let filtered = extract_snippets(
            "ITEM2",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("target phrase".to_string()),
                page: Some(3),
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(filtered.total_matches, 1);
        assert_eq!(filtered.snippets[0].page, 3);

        let page_only = extract_snippets(
            "ITEM2",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: None,
                page: Some(1),
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(page_only.snippets.len(), 1);
        assert_eq!(page_only.snippets[0].page, 1);
        assert_eq!(page_only.snippets[0].snippet, "  First page body.\n");
    }

    #[test]
    fn context_chars_bounds_and_preserves_verbatim_whitespace() {
        let page = "  abMATCHcd  ";
        let (pages, kind) = split_into_pages(page, None, false);

        let zero = extract_snippets(
            "ITEM",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("MATCH".to_string()),
                context_chars: 0,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(zero.snippets[0].snippet, "MATCH");

        let one = extract_snippets(
            "ITEM",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("MATCH".to_string()),
                context_chars: 1,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(one.snippets[0].snippet, "bMATCHc");

        let four = extract_snippets(
            "ITEM",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("MATCH".to_string()),
                context_chars: 4,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(four.snippets[0].snippet, "  abMATCHcd  ");
    }

    #[test]
    fn out_of_range_page_returns_actionable_error() {
        let (pages, kind) = split_into_pages("Only one page", None, false);
        let err = extract_snippets(
            "ITEM3",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("one".to_string()),
                page: Some(5),
                ..Default::default()
            },
        )
        .unwrap_err()
        .to_string();
        assert!(err.contains("valid pages: 1..=1"));
        assert!(err.contains("--page 1"));
    }

    #[test]
    fn estimated_pages_when_no_form_feeds_present() {
        let text = format!("{}{}", "a".repeat(100), "needle in second half");
        let (pages, kind) = split_into_pages(&text, Some(2), false);
        assert_eq!(kind, PageAnchorKind::Estimated);
        assert_eq!(pages.len(), 2);

        let result = extract_snippets(
            "ITEM4",
            None,
            None,
            &pages,
            kind,
            &SnippetQueryOptions {
                query: Some("needle".to_string()),
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(result.snippets.len(), 1);
        assert_eq!(result.snippets[0].page, 2);
        assert_eq!(result.page_anchor_kind, PageAnchorKind::Estimated);
    }
}
