use crate::error::{Result, ZoteroMcpError};
use crate::external::SearchOptions;
use crate::models::{
    MatchKind, PaperHit, PaperSource, SearchCacheMode, SearchDiagnostics, SearchPapersResult,
};
use serde::{Deserialize, Serialize};
use std::fs::OpenOptions;
use std::io::Write;
use std::path::Path;
use std::process::{Command, Stdio};
use std::time::{SystemTime, UNIX_EPOCH};

/// One reproducible JSONL audit record for a `papers search` execution.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct SearchAuditRecord {
    pub schema_version: u32,
    pub timestamp_unix_ms: u64,
    pub query: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub sources_requested: Option<Vec<PaperSource>>,
    pub cache_mode: SearchCacheMode,
    pub limit_per_source: u32,
    pub offset: u32,
    pub limit: u32,
    pub total_count: u32,
    pub returned_count: usize,
    pub has_more: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub diagnostics: Option<SearchDiagnostics>,
    pub hits: Vec<SearchAuditHit>,
}

/// Compact per-hit entry recorded in a search-audit JSONL line.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct SearchAuditHit {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub hit_id: Option<String>,
    pub source: PaperSource,
    pub title: String,
    pub authors: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub arxiv_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub venue: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub match_kind: Option<MatchKind>,
}

impl From<&PaperHit> for SearchAuditHit {
    fn from(hit: &PaperHit) -> Self {
        let doi = hit
            .doi
            .clone()
            .or_else(|| hit.ids.as_ref().and_then(|ids| ids.doi.clone()));
        let arxiv_id = hit
            .arxiv_id
            .clone()
            .or_else(|| hit.ids.as_ref().and_then(|ids| ids.arxiv.clone()));
        let match_kind = hit.match_info.as_ref().map(|m| m.kind);
        Self {
            hit_id: hit.hit_id.clone(),
            source: hit.source,
            title: hit.title.clone(),
            authors: hit.authors.clone(),
            year: hit.year.clone(),
            doi,
            arxiv_id,
            url: hit.url.clone(),
            venue: hit.venue.clone(),
            match_kind,
        }
    }
}

pub fn build_search_audit_record(
    opts: &SearchOptions,
    result: &SearchPapersResult,
) -> SearchAuditRecord {
    let timestamp_unix_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);

    SearchAuditRecord {
        schema_version: 1,
        timestamp_unix_ms,
        query: result.query.clone(),
        sources_requested: opts.sources.clone(),
        cache_mode: opts.cache_mode,
        limit_per_source: opts.source_fetch_limit(),
        offset: result.offset,
        limit: result.limit,
        total_count: result.total_count,
        returned_count: result.hits.len(),
        has_more: result.has_more,
        diagnostics: result.diagnostics.clone(),
        hits: result.hits.iter().map(SearchAuditHit::from).collect(),
    }
}

pub fn serialize_audit_jsonl(record: &SearchAuditRecord) -> Result<String> {
    let mut line =
        serde_json::to_string(record).map_err(|e| ZoteroMcpError::Serde(e.to_string()))?;
    line.push('\n');
    Ok(line)
}

/// Append a single JSONL search-audit line to `path`, creating parent
/// directories if needed.
pub fn append_audit_jsonl(path: &Path, record: &SearchAuditRecord) -> Result<()> {
    if let Some(parent) = path.parent()
        && !parent.as_os_str().is_empty()
    {
        std::fs::create_dir_all(parent).map_err(|e| {
            ZoteroMcpError::InvalidInput(format!(
                "failed to create audit log directory '{}': {e}",
                parent.display()
            ))
        })?;
    }

    let line = serialize_audit_jsonl(record)?;
    let mut file = OpenOptions::new()
        .create(true)
        .append(true)
        .open(path)
        .map_err(|e| {
            ZoteroMcpError::InvalidInput(format!(
                "failed to open audit log '{}': {e}",
                path.display()
            ))
        })?;
    file.write_all(line.as_bytes()).map_err(|e| {
        ZoteroMcpError::InvalidInput(format!(
            "failed to write audit log '{}': {e}",
            path.display()
        ))
    })?;
    Ok(())
}

/// Log a search-audit JSONL record into the local YAMS store.
pub fn log_audit_to_yams(record: &SearchAuditRecord) -> Result<String> {
    let detected = paperseed::yams::YamsConfig::auto_detect();
    let binary = detected
        .binary
        .to_str()
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .unwrap_or("yams");
    log_audit_to_yams_with_binary(binary, record)
}

pub fn log_audit_to_yams_with_binary(binary: &str, record: &SearchAuditRecord) -> Result<String> {
    let payload = serialize_audit_jsonl(record)?;
    let slug = sanitize_slug(&record.query);
    let doc_name = format!(
        "paperbridge/search-audit/{}-{}.jsonl",
        record.timestamp_unix_ms, slug
    );
    let query_meta = sanitize_meta_value(&record.query);

    let mut child = Command::new(binary)
        .args([
            "add",
            "-",
            "--name",
            &doc_name,
            "-t",
            "paperbridge,search-audit",
            "-m",
            &format!("query={query_meta}"),
            "-m",
            &format!("total_count={}", record.total_count),
            "-m",
            &format!("returned_count={}", record.returned_count),
            "--mime-type",
            "application/x-ndjson",
        ])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .map_err(|e| {
            ZoteroMcpError::InvalidInput(format!(
                "failed to invoke '{binary}' for --log-yams: {e}.\nTry:\n  yams doctor\n  paperbridge papers search --query {:?} --audit-jsonl search-audit.jsonl",
                record.query
            ))
        })?;

    if let Some(mut stdin) = child.stdin.take() {
        stdin.write_all(payload.as_bytes()).map_err(|e| {
            ZoteroMcpError::InvalidInput(format!("failed to write audit JSONL to '{binary}': {e}"))
        })?;
    }

    let output = child
        .wait_with_output()
        .map_err(|e| ZoteroMcpError::InvalidInput(format!("failed waiting for '{binary}': {e}")))?;

    if !output.status.success() {
        let stderr = String::from_utf8_lossy(&output.stderr).trim().to_string();
        return Err(ZoteroMcpError::InvalidInput(format!(
            "'{binary} add' failed for --log-yams (exit {}): {}.\nTry:\n  yams doctor\n  paperbridge papers search --query {:?} --audit-jsonl search-audit.jsonl",
            output.status,
            if stderr.is_empty() {
                "<no stderr>"
            } else {
                &stderr
            },
            record.query
        )));
    }

    Ok(String::from_utf8_lossy(&output.stdout).trim().to_string())
}

fn sanitize_slug(input: &str) -> String {
    let mut slug = String::new();
    let mut last_dash = false;
    for ch in input.chars() {
        if ch.is_ascii_alphanumeric() {
            slug.push(ch.to_ascii_lowercase());
            last_dash = false;
        } else if !last_dash && !slug.is_empty() {
            slug.push('-');
            last_dash = true;
        }
        if slug.len() >= 48 {
            break;
        }
    }
    let trimmed = slug.trim_matches('-');
    if trimmed.is_empty() {
        "query".to_string()
    } else {
        trimmed.to_string()
    }
}

fn sanitize_meta_value(input: &str) -> String {
    input
        .chars()
        .map(|c| {
            if c.is_control() || matches!(c, ',' | '=') {
                ' '
            } else {
                c
            }
        })
        .collect::<String>()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
        .chars()
        .take(200)
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::models::{CountKind, MatchInfo, PaperIds};

    fn sample_result() -> SearchPapersResult {
        SearchPapersResult {
            query: "attention is all you need".to_string(),
            total_count: 2,
            count_kind: CountKind::CandidateWindow,
            offset: 0,
            limit: 10,
            has_more: false,
            next_offset: None,
            detail: None,
            hits: vec![PaperHit {
                hit_id: Some("arxiv:1706.03762".to_string()),
                truncation: None,
                source: PaperSource::Arxiv,
                title: "Attention Is All You Need".to_string(),
                authors: vec!["Ashish Vaswani".to_string()],
                year: Some("2017".to_string()),
                doi: Some("10.48550/arXiv.1706.03762".to_string()),
                arxiv_id: Some("1706.03762".to_string()),
                pmid: None,
                abstract_note: None,
                url: Some("https://arxiv.org/abs/1706.03762".to_string()),
                pdf_url: None,
                oa_pdf_url: None,
                venue: Some("NeurIPS".to_string()),
                citation_count: None,
                cache: None,
                relevance_score: None,
                ids: Some(PaperIds {
                    doi: Some("10.48550/arXiv.1706.03762".to_string()),
                    arxiv: Some("1706.03762".to_string()),
                    ..PaperIds::default()
                }),
                match_info: Some(MatchInfo {
                    kind: MatchKind::ExactTitle,
                    score: Some(0.99),
                }),
                access: None,
                work_type: None,
                isbn: None,
                next: Vec::new(),
            }],
            diagnostics: Some(SearchDiagnostics {
                sources_ok: vec!["arxiv".to_string()],
                sources_skipped: Vec::new(),
                sources_failed: Vec::new(),
            }),
        }
    }

    #[test]
    fn append_audit_jsonl_writes_parseable_lines() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("nested").join("audit.jsonl");
        let opts = SearchOptions::new("attention is all you need");
        let result = sample_result();

        let rec1 = build_search_audit_record(&opts, &result);
        let rec2 = build_search_audit_record(&opts, &result);
        append_audit_jsonl(&path, &rec1).unwrap();
        append_audit_jsonl(&path, &rec2).unwrap();

        let content = std::fs::read_to_string(&path).unwrap();
        let lines: Vec<&str> = content.lines().collect();
        assert_eq!(lines.len(), 2);

        let parsed: SearchAuditRecord = serde_json::from_str(lines[0]).unwrap();
        assert_eq!(parsed.schema_version, 1);
        assert_eq!(parsed.query, "attention is all you need");
        assert_eq!(parsed.returned_count, 1);
        assert_eq!(parsed.hits[0].hit_id.as_deref(), Some("arxiv:1706.03762"));
        assert_eq!(parsed.hits[0].match_kind, Some(MatchKind::ExactTitle));
    }

    #[test]
    fn log_audit_to_yams_reports_actionable_error_when_binary_missing() {
        let opts = SearchOptions::new("transformers");
        let rec = build_search_audit_record(&opts, &sample_result());
        let err = log_audit_to_yams_with_binary("paperbridge-nonexistent-yams-bin", &rec)
            .unwrap_err()
            .to_string();
        assert!(err.contains("--log-yams"));
        assert!(err.contains("--audit-jsonl"));
    }

    #[test]
    fn sanitize_meta_value_strips_all_control_characters() {
        let cleaned = sanitize_meta_value("foo\tbar\x00baz\x1b=1,2\n3");
        assert_eq!(cleaned, "foo bar baz 1 2 3");
        assert!(!cleaned.chars().any(char::is_control));
    }
}
