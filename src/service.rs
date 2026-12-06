use crate::access::{HoldingsStatus, InstitutionAccess, SourceAccessResolution};
use crate::backend::{BackendCapabilities, BackendMode, LibraryBackend};
use crate::config::InstitutionAccessMode;
use crate::crossref::CrossrefClient;
use crate::error::{Result, ZoteroMcpError};
use crate::external::{
    OpenAlexClient, PaperSearch, PaperSearchOutcome, SearchOptions, UnpaywallClient,
};
use crate::hit_enrich::{apply_detail, enrich_hit_identity};
use crate::models::{
    BackendInfo, CachedPaperDetail, CachedPaperSummary, CollectionListResult, CollectionSummary,
    CollectionUpdateRequest, CollectionWriteRequest, ContentState, CrossrefWork,
    DeleteCollectionRequest, DeleteItemRequest, FulltextContent, FulltextPage, ItemDetail,
    ItemListResult, ItemSummary, ItemUpdateRequest, ItemVoxPayload, ItemWriteRequest,
    ListCollectionsQuery, PaperHit, PaperSource, PaperStructure, SearchCacheMode,
    SearchDiagnostics, SearchItemsQuery, SearchPapersResult, SearchVoxPayload, SkillPayload,
    SourceDiagnostic, ValidationIssue, ValidationIssueLevel, ValidationReport, VoxTextPayload,
};
use crate::paper;
use crate::paper::docker::DEFAULT_PORT as GROBID_DEFAULT_PORT;
use crate::paper::grobid::GrobidClient;
use crate::paper::tei;
use crate::paperseed_api::PaperseedApi;
use crate::pdf;
use crate::validation;
use std::collections::HashMap;
use std::ops::Not;
use std::sync::Arc;
use tokio::sync::Mutex;
use tracing::debug;

pub const DEFAULT_CHUNK_SIZE: usize = 1200;
pub const DEFAULT_PIPELINE_SEARCH_LIMIT: u32 = 5;

#[derive(Debug, Clone)]
pub struct PrepareVoxTextRequest {
    pub text: Option<String>,
    pub attachment_key: Option<String>,
    pub source_label: Option<String>,
    pub max_chars_per_chunk: Option<usize>,
}

#[derive(Debug, Clone)]
pub struct PrepareItemForVoxRequest {
    pub item_key: String,
    pub attachment_key: Option<String>,
    pub max_chars_per_chunk: Option<usize>,
}

#[derive(Debug, Clone)]
pub struct PrepareSearchResultForVoxRequest {
    pub q: String,
    pub qmode: Option<String>,
    pub item_type: Option<String>,
    pub tag: Option<String>,
    pub result_index: Option<usize>,
    pub search_limit: Option<u32>,
    pub max_chars_per_chunk: Option<usize>,
}

#[derive(Debug, Clone, Default)]
pub struct OpenPaperRequest {
    pub hit_id: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub isbn: Option<String>,
    pub chapter: Option<u32>,
    pub item_key: Option<String>,
    pub paper_id: Option<String>,
    pub attachment_key: Option<String>,
    pub url: Option<String>,
    pub want: Vec<String>,
    pub max_chars: Option<usize>,
    pub offset: Option<usize>,
    pub selector: Option<String>,
    pub max_chars_per_chunk: Option<usize>,
}

pub const DEFAULT_FULLTEXT_MAX_CHARS: usize = 8000;

/// Budget for the best-effort OpenAlex retraction check on resolve/open.
const OPENALEX_NOTICE_TIMEOUT: std::time::Duration = std::time::Duration::from_millis(2500);

#[derive(Debug, Clone)]
pub struct PaperseedMirrorConfig {
    pub corpus_root: Option<String>,
    pub unpaywall_email: Option<String>,
    pub auto_download: bool,
    pub yams_enabled: bool,
}

#[derive(Debug, Clone)]
pub struct PaperConfig {
    pub grobid_url: Option<String>,
    pub grobid_auto_spawn: bool,
    pub grobid_image: String,
    pub grobid_timeout_secs: u64,
}

type PaperCacheKey = (String, String, Option<u64>);

#[derive(Clone)]
pub struct PaperbridgeService {
    backend: Arc<dyn LibraryBackend>,
    crossref: CrossrefClient,
    paper_search: PaperSearch,
    unpaywall: Option<UnpaywallClient>,
    /// Secondary retraction signal for `resolve_doi`/`open_paper`. `None` by
    /// default; the CLI and MCP server attach it in `build_service`.
    openalex: Option<OpenAlexClient>,
    paper_config: Option<PaperConfig>,
    paper_cache: Arc<Mutex<HashMap<PaperCacheKey, PaperStructure>>>,
    paperseed: Option<PaperseedApi>,
    paperseed_auto_download: bool,
    institution_access: InstitutionAccess,
    citations: Option<crate::citations::CitationService>,
}

impl PaperbridgeService {
    pub fn new(backend: Arc<dyn LibraryBackend>) -> Self {
        Self::with_paper_search(backend, PaperSearch::new())
    }

    pub fn with_paper_search(backend: Arc<dyn LibraryBackend>, paper_search: PaperSearch) -> Self {
        Self {
            backend,
            crossref: CrossrefClient::new(None),
            paper_search,
            unpaywall: None,
            openalex: None,
            paper_config: None,
            paper_cache: Arc::new(Mutex::new(HashMap::new())),
            paperseed: None,
            paperseed_auto_download: false,
            institution_access: InstitutionAccess::disabled(),
            citations: None,
        }
    }

    /// Enable `get_citations`; the store opens on first use.
    pub fn with_citations(mut self, citations: crate::citations::CitationService) -> Self {
        self.citations = Some(citations);
        self
    }

    /// References, cited-by or related works through the citation store.
    pub async fn get_citations(
        &self,
        req: crate::citations::CitationsRequest,
    ) -> Result<crate::citations::CitationsResult> {
        let citations = self.citations.as_ref().ok_or_else(|| {
            ZoteroMcpError::Config("citation store is not configured for this service".into())
        })?;
        citations.get_citations(req).await
    }

    /// Point DOI resolution at another Crossref-compatible endpoint.
    #[doc(hidden)]
    pub fn with_crossref_base(mut self, base_url: &str) -> Self {
        self.crossref = CrossrefClient::new(Some(base_url));
        self
    }

    pub fn with_unpaywall(mut self, email: Option<String>) -> Self {
        self.unpaywall = email.map(|e| UnpaywallClient::new(None, e));
        self
    }

    #[cfg(test)]
    pub(crate) fn with_unpaywall_base(mut self, base_url: &str, email: &str) -> Self {
        self.unpaywall = Some(UnpaywallClient::new(Some(base_url), email.to_string()));
        self
    }

    /// Enable the OpenAlex `is_retracted` check on resolved DOIs.
    pub fn with_openalex(mut self, mailto: Option<String>, api_key: Option<String>) -> Self {
        self.openalex = Some(OpenAlexClient::new(None, mailto).with_api_key(api_key));
        self
    }

    /// Point the OpenAlex retraction check at another endpoint.
    #[cfg(test)]
    pub(crate) fn with_openalex_base(mut self, base_url: &str, api_key: Option<String>) -> Self {
        self.openalex = Some(OpenAlexClient::new(Some(base_url), None).with_api_key(api_key));
        self
    }

    pub fn with_institution_access(
        mut self,
        mode: InstitutionAccessMode,
        url: Option<String>,
    ) -> Result<Self> {
        self.institution_access = InstitutionAccess::new(mode, url.as_deref())?;
        Ok(self)
    }

    pub fn with_institution_profile(
        mut self,
        mode: InstitutionAccessMode,
        legacy_url: Option<String>,
        resolver_url: Option<String>,
        gateway_url: Option<String>,
    ) -> Result<Self> {
        self.institution_access = InstitutionAccess::new_profile(
            mode,
            legacy_url.as_deref(),
            resolver_url.as_deref(),
            gateway_url.as_deref(),
        )?;
        Ok(self)
    }

    pub fn with_paper_config(mut self, cfg: PaperConfig) -> Self {
        self.paper_config = Some(cfg);
        self
    }

    pub fn with_paperseed(mut self, cfg: PaperseedMirrorConfig) -> Self {
        let yams = if cfg.yams_enabled {
            paperseed::yams::YamsConfig::auto_detect()
        } else {
            paperseed::yams::YamsConfig::disabled()
        };
        let api = match cfg.corpus_root {
            Some(root) => PaperseedApi::with_yams(root, cfg.unpaywall_email, yams),
            None => PaperseedApi::default_with_yams(cfg.unpaywall_email, yams),
        };
        self.paperseed = Some(api);
        self.paperseed_auto_download = cfg.auto_download;
        self
    }

    #[tracing::instrument(level = "info", skip_all, fields(detail = ?opts.detail))]
    pub async fn search_papers(&self, opts: SearchOptions) -> Result<SearchPapersResult> {
        // Preserve the original query for ranking (its exact form still drives
        // the DOI/arXiv exact-match short-circuit in rank_search_hits). When
        // the user pasted a DOI or arXiv URL we also rewrite the *dispatched*
        // query so external clients and the BM25F cache see the canonical
        // ID rather than a URL — otherwise the upstream APIs tokenize the URL
        // as free text and miss the actual paper.
        let original_query = opts.query.clone();
        let detail = opts.detail;
        let abstract_max_chars = opts.abstract_max_chars;
        let mut opts = opts;
        opts.validate_source_fetch_limit()?;
        let exact_doi = normalize_doi(&opts.query);
        if let Some(doi) = exact_doi.as_deref() {
            opts.query = doi.to_string();
        } else if let Some(arxiv) = normalize_arxiv_id(&opts.query) {
            opts.query = arxiv;
        } else {
            opts.query = expand_agent_search_query(&opts.query);
        }
        let cache_mode = effective_cache_mode(opts.cache_mode, opts.sources.as_deref());
        let mut diagnostics = SearchDiagnostics::default();
        let direct_crossref = exact_doi.is_some()
            && cache_mode != SearchCacheMode::Only
            && opts
                .sources
                .as_ref()
                .is_none_or(|sources| sources.contains(&PaperSource::Crossref));
        let mut hits = if let Some(doi) = exact_doi.as_deref().filter(|_| direct_crossref) {
            match self.paper_search.resolve_doi(doi).await {
                Ok(work) => {
                    diagnostics.sources_ok.push("crossref".into());
                    vec![crossref_work_to_hit(work)]
                }
                Err(error) => {
                    diagnostics.sources_failed.push(SourceDiagnostic {
                        source: "crossref".into(),
                        reason: error.to_string(),
                    });
                    Vec::new()
                }
            }
        } else if cache_mode == SearchCacheMode::Only {
            Vec::new()
        } else {
            let PaperSearchOutcome {
                hits,
                diagnostics: d,
            } = self.paper_search.search(opts.clone()).await?;
            diagnostics = d;
            hits
        };
        if cache_mode != SearchCacheMode::Off
            && let Some(api) = &self.paperseed
        {
            let cache_start = hits.len();
            let cached = tracing::debug_span!("paperseed_cache_search").in_scope(|| {
                api.search_cached_papers(&opts.query, opts.source_fetch_limit() as usize)
            });
            match cached {
                Ok(mut cached_hits) => {
                    if cache_mode == SearchCacheMode::Auto {
                        cached_hits.retain(|hit| should_surface_cached_hit(&original_query, hit));
                    }
                    if !cached_hits.is_empty() || cache_mode == SearchCacheMode::Only {
                        diagnostics.sources_ok.push("paperseed".into());
                    }
                    hits.extend(cached_hits);
                    merge_prefer_cached(&mut hits, cache_start);
                }
                Err(e) => {
                    diagnostics.sources_failed.push(SourceDiagnostic {
                        source: "paperseed".into(),
                        reason: e.to_string(),
                    });
                }
            }
        }
        let research_requested = opts
            .sources
            .as_ref()
            .is_none_or(|sources| sources.contains(&PaperSource::Research));
        if research_requested {
            match self.paperseed.as_ref() {
                Some(api) if api.research_enabled() => {
                    match tracing::debug_span!("research_search").in_scope(|| {
                        api.search_research_papers(
                            &expand_agent_search_query(&original_query),
                            opts.source_fetch_limit() as usize,
                        )
                    }) {
                        Ok(research_hits) => {
                            diagnostics.sources_ok.push("research".into());
                            hits.extend(research_hits.into_iter().map(research_paper_to_hit));
                        }
                        Err(error) => diagnostics.sources_failed.push(SourceDiagnostic {
                            source: "research".into(),
                            reason: error.to_string(),
                        }),
                    }
                }
                _ => diagnostics.sources_skipped.push(SourceDiagnostic {
                    source: "research".into(),
                    reason: "yams_not_ready".into(),
                }),
            }
        }
        if cache_mode != SearchCacheMode::Off {
            tracing::debug_span!("annotate_cached_hits", hits = hits.len())
                .in_scope(|| self.annotate_cached_hits(&mut hits));
        }
        rank_search_hits(&original_query, &mut hits);
        for diagnostic in diagnostics
            .sources_failed
            .iter_mut()
            .chain(diagnostics.sources_skipped.iter_mut())
        {
            diagnostic.reason = crate::error::sanitize_message(&diagnostic.reason, &[]);
        }

        // Persist complete citations, never display-truncated search projections.
        self.mirror_open_access_hits(&hits);
        let prepared_query = crate::hit_enrich::PreparedQuery::new(&original_query);
        for hit in &mut hits {
            enrich_hit_identity(hit);
            crate::hit_enrich::enrich_match_prepared(hit, &prepared_query);
            apply_detail(hit, detail, abstract_max_chars);
        }

        // Clamp to u32 via .min() — safe, bounded cast.
        let total_count = hits.len().min(u32::MAX as usize) as u32;

        let offset = opts.offset;
        let page_limit = opts.page_limit();
        let start = offset.min(total_count) as usize;
        let end = (start + page_limit as usize).min(total_count as usize);
        hits = hits[start..end].to_vec();
        let has_more = end < total_count as usize;
        let next_offset = if has_more {
            Some(offset.saturating_add(page_limit))
        } else {
            None
        };

        Ok(SearchPapersResult {
            query: original_query,
            total_count,
            count_kind: crate::models::CountKind::CandidateWindow,
            offset,
            limit: page_limit,
            has_more,
            next_offset,
            detail: Some(detail),
            hits,
            diagnostics: Some(diagnostics),
        })
    }

    /// Resolve a paper by id and return requested slices (metadata/fulltext/structure/chunks).
    #[tracing::instrument(level = "info", skip_all, fields(want = ?req.want))]
    pub async fn open_paper(&self, req: OpenPaperRequest) -> Result<serde_json::Value> {
        let max_chars = validated_fulltext_limit(req.max_chars)?;
        let offset = req.offset.unwrap_or(0);
        let mut resolved = resolve_open_targets(&req)?;
        let mut out = serde_json::Map::new();

        let wants: Vec<String> = if req.want.is_empty() {
            vec!["metadata".into()]
        } else {
            req.want
                .iter()
                .map(|w| w.trim().to_ascii_lowercase())
                .collect()
        };

        if wants.iter().any(|w| {
            !matches!(
                w.as_str(),
                "metadata" | "fulltext" | "structure" | "chunks" | "toc" | "chapter"
            )
        }) {
            return Err(ZoteroMcpError::InvalidInput(
                "want accepts only metadata, fulltext, structure, chunks, toc, chapter. Try open_paper { hit_id, want: [\"metadata\"] }.".into(),
            ));
        }
        if req.selector.is_some() && !wants.iter().any(|w| w == "structure") {
            return Err(ZoteroMcpError::InvalidInput(
                "selector requires want: [\"structure\"].".into(),
            ));
        }
        if wants.iter().any(|w| w == "chapter") && resolved.chapter.is_none() {
            return Err(ZoteroMcpError::InvalidInput(
                "want: [\"chapter\"] requires specifying which chapter to read (e.g. chapter: 1). Use want: [\"toc\"] to view available chapters.".into(),
            ));
        }
        if resolved.chapter.is_some()
            && !wants
                .iter()
                .any(|w| w == "chapter" || w == "fulltext" || w == "chunks")
        {
            return Err(ZoteroMcpError::InvalidInput(
                "chapter was specified, but want did not include \"chapter\", \"fulltext\", or \"chunks\".".into(),
            ));
        }
        if let Some(pid) = resolved.paper_id.as_deref() {
            let api = self
                .paperseed
                .as_ref()
                .ok_or_else(|| missing_cached_paper(pid))?;
            api.get_cached_paper(pid)
                .map_err(|_| missing_cached_paper(pid))?;
        }

        if wants.iter().any(|w| w == "metadata") {
            if let Some(doi) = resolved.doi.as_deref() {
                match self.resolve_doi_with_notices(doi).await {
                    Ok(work) => {
                        out.insert("metadata".into(), serde_json::to_value(work)?);
                    }
                    Err(e) => {
                        out.insert(
                            "metadata_error".into(),
                            serde_json::to_value(crate::error::ErrorEnvelope::from_error(&e))?,
                        );
                        out.insert("metadata_status".into(), serde_json::json!("failed"));
                    }
                }
            } else if let Some(key) = resolved
                .item_key
                .as_deref()
                .or(resolved.attachment_key.as_deref())
            {
                let item = self.get_item(key).await?;
                out.insert("metadata".into(), serde_json::to_value(item)?);
            } else if let Some(pid) = resolved.paper_id.as_deref() {
                if let Some(api) = &self.paperseed
                    && let Ok(detail) = api.get_cached_paper(pid)
                {
                    out.insert("metadata".into(), serde_json::to_value(detail)?);
                } else {
                    return Err(missing_cached_paper(pid));
                }
            } else if let Some(isbn) = resolved.isbn.as_deref() {
                out.insert(
                    "metadata".into(),
                    serde_json::json!({
                        "isbn": isbn,
                        "url": format!("https://openlibrary.org/isbn/{isbn}"),
                        "source": "openlibrary",
                    }),
                );
            } else if let Some(arxiv) = resolved.arxiv_id.as_deref() {
                out.insert(
                    "metadata".into(),
                    serde_json::json!({
                        "arxiv_id": arxiv,
                        "url": format!("https://arxiv.org/abs/{arxiv}"),
                        "pdf_url": format!("https://arxiv.org/pdf/{arxiv}"),
                    }),
                );
            } else if let Some(url) = resolved.url.as_deref() {
                out.insert("metadata".into(), serde_json::json!({"url": url}));
            } else if let Some(hash) = resolved.research_hash.as_deref() {
                out.insert(
                    "metadata".into(),
                    serde_json::json!({"research_hash": hash, "source": "research"}),
                );
            }
        }

        if out.contains_key("metadata") {
            let identifier_only = resolved.arxiv_id.is_some()
                || resolved.isbn.is_some()
                || resolved.url.is_some()
                || resolved.research_hash.is_some();
            out.insert(
                "metadata_status".into(),
                serde_json::json!(if identifier_only
                    && resolved.paper_id.is_none()
                    && resolved.doi.is_none()
                {
                    "identifier_only"
                } else {
                    "retrieved"
                }),
            );
        }

        if let Some(metadata) = out.get_mut("metadata") {
            let page = bound_open_metadata(metadata, max_chars);
            out.insert("metadata_page".into(), page);
        }

        if let Some(chapter) = resolved.chapter {
            out.insert("chapter".into(), serde_json::json!(chapter));
        }

        let mut opened_fulltext = None;
        if wants.iter().any(|w| w == "toc") {
            let mut toc = None;
            let mut last_err = None;
            if let Some(isbn) = resolved.isbn.as_deref() {
                match self.paper_search.openlibrary().get_toc(isbn).await {
                    Ok(Some(t)) => toc = Some(t),
                    Ok(None) => {}
                    Err(e) => last_err = Some(e),
                }
            }
            if toc.is_none() {
                match self.resolve_fulltext_for_open(&mut resolved).await {
                    Ok(fulltext) => {
                        let fallback_title = if let Some(title) = out
                            .get("metadata")
                            .and_then(|m| m.get("title"))
                            .and_then(|t| t.as_str())
                        {
                            title.to_string()
                        } else if let Some(pid) = resolved.paper_id.as_deref()
                            && let Some(api) = &self.paperseed
                            && let Ok(detail) = api.get_cached_paper(pid)
                        {
                            detail.title
                        } else if let Some(key) = resolved.item_key.as_deref()
                            && let Ok(item) = self.get_item(key).await
                        {
                            item.title
                        } else if let Some(att_key) = resolved.attachment_key.as_deref()
                            && let Ok(att_item) = self.get_item(att_key).await
                        {
                            if let Some(parent_key) = att_item.parent_item.as_deref()
                                && let Ok(parent) = self.get_item(parent_key).await
                            {
                                parent.title
                            } else {
                                att_item.title
                            }
                        } else {
                            resolved.isbn.as_deref().unwrap_or("Book").to_string()
                        };
                        toc = Some(crate::book::extract_toc_from_text(
                            &fallback_title,
                            resolved.isbn.as_deref(),
                            &fulltext.content,
                        ));
                        opened_fulltext = Some(fulltext);
                    }
                    Err(e) => {
                        // Actionable local fallback error takes precedence over remote OpenLibrary error
                        last_err = Some(e);
                    }
                }
            }
            let has_chapters = toc.as_ref().is_some_and(|t| !t.chapters.is_empty());
            if let Some(t) = toc
                && has_chapters
            {
                out.insert("toc".into(), serde_json::to_value(&t)?);
                out.insert("toc_status".into(), serde_json::json!("retrieved"));
            } else {
                out.insert("toc_status".into(), serde_json::json!("failed"));
                let err = last_err.unwrap_or_else(|| {
                    ZoteroMcpError::InvalidInput(
                        "No chapter headings (e.g. 'Chapter 1: ...') could be detected in the document content. Use want: [\"structure\"] or [\"fulltext\"] instead."
                            .into(),
                    )
                });
                out.insert(
                    "toc_error".into(),
                    serde_json::to_value(crate::error::ErrorEnvelope::from_error(&err))?,
                );
            }
        }

        if wants
            .iter()
            .any(|w| w == "fulltext" || w == "chunks" || w == "chapter")
        {
            let mut fulltext = if let Some(ft) = opened_fulltext.take() {
                ft
            } else {
                self.resolve_fulltext_for_open(&mut resolved).await?
            };
            let mut chapter_crumb: Option<String> = None;
            if let Some(ch_num) = resolved.chapter {
                if let Some((slice, ch_title)) =
                    crate::book::extract_chapter_slice(&fulltext.content, ch_num)
                {
                    chapter_crumb = Some(format!("Chapter {ch_num}: {ch_title}"));
                    out.insert("chapter_title".into(), serde_json::json!(ch_title));
                    let chars = u32::try_from(slice.chars().count()).ok();
                    fulltext.content = slice.to_string();
                    fulltext.indexed_chars = chars;
                    fulltext.total_chars = chars;
                } else {
                    return Err(ZoteroMcpError::InvalidInput(format!(
                        "Chapter {ch_num} was not found in the content body. Use want: [\"fulltext\"] or [\"structure\"] to read or search the document text directly."
                    )));
                }
            }
            let page = paginate_fulltext(&fulltext, max_chars, offset)?;
            if wants.iter().any(|w| w == "fulltext" || w == "chapter") {
                out.insert("fulltext".into(), serde_json::to_value(&page)?);
            }
            if wants.iter().any(|w| w == "chunks") {
                let chunk_size = req.max_chars_per_chunk.unwrap_or(DEFAULT_CHUNK_SIZE);
                let is_technical = resolved.chapter.is_some() || resolved.isbn.is_some();
                let vox = if is_technical {
                    let breadcrumb = chapter_crumb.as_deref().or(resolved.isbn.as_deref());
                    let chunks = crate::chunking::split_technical_content(
                        &page.fulltext.content,
                        chunk_size,
                        breadcrumb,
                    );
                    crate::models::VoxTextPayload {
                        source: format!("open:{}", page.fulltext.item_key),
                        chunk_count: chunks.len(),
                        chunks,
                    }
                } else {
                    crate::pdf::prepare_vox_payload(
                        &format!("open:{}", page.fulltext.item_key),
                        &page.fulltext.content,
                        chunk_size,
                    )
                };
                out.insert("chunks".into(), serde_json::to_value(vox)?);
                out.insert("chunks_page".into(), fulltext_page_info(&page));
            }
            out.insert(
                "content_provenance".into(),
                open_content_provenance(&resolved),
            );
            opened_fulltext = Some(fulltext);
        }

        if wants.iter().any(|w| w == "structure") {
            let structure = self
                .resolve_structure_for_open(&mut resolved, opened_fulltext.as_ref())
                .await?;
            let parser = if matches!(
                structure.source,
                crate::models::PaperStructureSource::Grobid
            ) {
                "grobid"
            } else {
                "heuristic_fulltext"
            };
            out.insert(
                "structure_provenance".into(),
                serde_json::json!({
                    "origin": resolved.content_origin.unwrap_or("unknown"),
                    "parser": parser,
                }),
            );
            let (value, page) =
                bounded_structure_output(&structure, req.selector.as_deref(), max_chars, offset)?;
            out.insert("structure".into(), value);
            out.insert("structure_page".into(), page);
            out.entry("content_provenance")
                .or_insert_with(|| open_content_provenance(&resolved));
        }

        if out.is_empty() {
            return Err(ZoteroMcpError::InvalidInput(
                "open_paper could not produce content. Provide hit_id, doi, arxiv_id, item_key, paper_id, attachment_key, or url. Try: search_papers { query } then open_paper { hit_id }.".into(),
            ));
        }

        out.insert("resolved".into(), resolved_open_output(&req, &resolved));

        Ok(serde_json::Value::Object(out))
    }

    async fn resolve_fulltext_for_open(
        &self,
        resolved: &mut OpenResolved,
    ) -> Result<FulltextContent> {
        if let Some(hash) = resolved.research_hash.as_deref() {
            let api = self.paperseed.as_ref().ok_or_else(|| {
                ZoteroMcpError::MissingConfig(
                    "Opening a research hit requires paperseed_enabled=true and a ready YAMS daemon"
                        .into(),
                )
            })?;
            let content = api.get_research_content(hash)?;
            resolved.content_origin = Some("research_fulltext");
            let chars = u32::try_from(content.chars().count()).ok();
            return Ok(FulltextContent {
                item_key: format!("research:{hash}"),
                content,
                indexed_pages: None,
                total_pages: None,
                indexed_chars: chars,
                total_chars: chars,
            });
        }
        if let Some(att) = resolved.attachment_key.as_deref() {
            if let Some(fulltext) = self.try_cached_fulltext(att)? {
                resolved.paper_id = Some(att.to_string());
                resolved.content_origin = Some("paperseed_fulltext");
                return Ok(fulltext);
            }
            resolved.content_origin = Some("zotero_fulltext");
            return self.backend.get_pdf_text(att).await;
        }
        if let Some(pid) = resolved.paper_id.as_deref() {
            resolved.content_origin = Some("paperseed_fulltext");
            return self
                .try_cached_fulltext(pid)?
                .ok_or_else(|| missing_cached_paper(pid));
        }
        if let Some(key) = resolved.item_key.as_deref() {
            let item = self.get_item(key).await?;
            let att =
                pdf::select_attachment_for_reading(&item.attachments, None).ok_or_else(|| {
                    ZoteroMcpError::InvalidInput(format!(
                        "No attachments for item '{key}'. Try get_item and pick attachment_key."
                    ))
                })?;
            resolved.attachment_key = Some(att.key.clone());
            resolved.content_origin = Some("zotero_fulltext");
            return self.backend.get_pdf_text(&att.key).await;
        }
        if let Some((paper_id, fulltext)) = self.try_cached_fulltext_by_identity(resolved)? {
            resolved.paper_id = Some(paper_id);
            resolved.content_origin = Some("paperseed_fulltext");
            return Ok(fulltext);
        }

        // Agent path: await OA mirror when possible instead of racing background threads.
        if let Some(api) = &self.paperseed {
            let hit = paper_hit_from_resolved(resolved);
            if let Err(e) = mirror_open_access_hit(api, &hit).await {
                debug!("open_paper OA mirror failed: {e}");
            } else {
                if let Some((paper_id, fulltext)) =
                    self.try_cached_fulltext_by_identity(resolved)?
                {
                    resolved.paper_id = Some(paper_id);
                    resolved.content_origin = Some("paperseed_fulltext");
                    return Ok(fulltext);
                }
            }
        }

        if let Some(fulltext) = self.download_open_fulltext(resolved).await? {
            resolved.content_origin = Some("direct_pdf_text");
            return Ok(fulltext);
        }

        Err(ZoteroMcpError::InvalidInput(
            "No fulltext available yet. For external hits, ensure paperseed cache has the PDF (or use a Zotero attachment_key). Try: open_paper with paper_id after papers search, or library read for Zotero items.".into(),
        ))
    }

    async fn resolve_structure_for_open(
        &self,
        resolved: &mut OpenResolved,
        opened_fulltext: Option<&FulltextContent>,
    ) -> Result<PaperStructure> {
        // Item-backed structure preserves Zotero metadata and the configured parser,
        // even when another requested view already fetched indexed fulltext.
        if let Some(item_key) = resolved.item_key.as_deref() {
            let structure = self
                .get_paper_structure(item_key, resolved.attachment_key.as_deref())
                .await?;
            resolved.attachment_key = structure.attachment_key.clone();
            resolved.content_origin = Some(match structure.source {
                crate::models::PaperStructureSource::PaperseedFulltext => "paperseed_fulltext",
                crate::models::PaperStructureSource::Grobid => "zotero_pdf_text",
                _ => "zotero_fulltext",
            });
            return Ok(structure);
        }
        if let Some(paper_id) = resolved.paper_id.as_deref()
            && let Some(structure) = self.try_cached_paper_structure(paper_id)?
        {
            resolved.content_origin = Some("paperseed_fulltext");
            return Ok(structure);
        }

        if opened_fulltext.is_none()
            && let Some((paper_id, structure)) =
                self.try_cached_paper_structure_by_identity(resolved)?
        {
            resolved.paper_id = Some(paper_id);
            resolved.content_origin = Some("paperseed_fulltext");
            return Ok(structure);
        }

        let fetched;
        let fulltext = if let Some(fulltext) = opened_fulltext {
            fulltext
        } else {
            fetched = self.resolve_fulltext_for_open(resolved).await?;
            &fetched
        };
        if let Some(paper_id) = resolved.paper_id.as_deref()
            && let Some(structure) = self.try_cached_paper_structure(paper_id)?
        {
            return Ok(structure);
        }

        let mut metadata = self.open_paper_metadata(resolved).await;
        if metadata.title.is_none() {
            metadata.title = title_from_open_content(&fulltext.content);
        }
        let structure = PaperStructure {
            item_key: resolved
                .item_key
                .clone()
                .unwrap_or_else(|| fulltext.item_key.clone()),
            attachment_key: resolved.attachment_key.clone(),
            metadata,
            sections: crate::paper::fallback::build_sections(None, &fulltext.content),
            references: Vec::new(),
            figures: Vec::new(),
            source: match resolved.content_origin {
                Some("research_fulltext") => crate::models::PaperStructureSource::ResearchFulltext,
                Some("paperseed_fulltext") => {
                    crate::models::PaperStructureSource::PaperseedFulltext
                }
                Some("zotero_fulltext") => crate::models::PaperStructureSource::ZoteroFulltext,
                Some("zotero_pdf_text") => crate::models::PaperStructureSource::ZoteroPdfText,
                _ => crate::models::PaperStructureSource::DirectPdfText,
            },
        };
        Ok(structure)
    }

    async fn open_paper_metadata(&self, resolved: &OpenResolved) -> crate::models::PaperMetadata {
        if let Some(doi) = resolved.doi.as_deref()
            && let Ok(work) = self.resolve_doi(doi).await
        {
            return crate::models::PaperMetadata {
                title: work.title,
                authors: work.authors,
                abstract_note: work.abstract_note,
                doi: Some(work.doi),
                year: work.year,
            };
        }
        crate::models::PaperMetadata {
            title: None,
            authors: Vec::new(),
            abstract_note: None,
            doi: resolved.doi.clone(),
            year: None,
        }
    }

    #[tracing::instrument(level = "debug", skip_all)]
    async fn download_open_fulltext(
        &self,
        resolved: &OpenResolved,
    ) -> Result<Option<FulltextContent>> {
        let Some(url) = self.resolve_open_pdf_url(resolved).await else {
            return Ok(None);
        };
        let mut response = reqwest::Client::builder()
            .timeout(std::time::Duration::from_secs(30))
            .build()?
            .get(&url)
            .send()
            .await?;
        let status = response.status();
        if !status.is_success() {
            return Err(ZoteroMcpError::Api {
                status: status.as_u16(),
                message: format!("open_paper PDF download failed at {url}"),
            });
        }
        if response
            .content_length()
            .is_some_and(|length| length > paperseed::app::MAX_PDF_EXTRACTION_BYTES)
        {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "Downloaded PDF from {url} exceeds the {} MiB extraction limit. Try a smaller copy, a cached/OCR version, or a Zotero attachment.",
                paperseed::app::MAX_PDF_EXTRACTION_BYTES / (1024 * 1024)
            )));
        }
        let mut bytes = Vec::new();
        while let Some(chunk) = response.chunk().await? {
            let next_len = bytes.len().saturating_add(chunk.len());
            if u64::try_from(next_len).unwrap_or(u64::MAX)
                > paperseed::app::MAX_PDF_EXTRACTION_BYTES
            {
                return Err(ZoteroMcpError::InvalidInput(format!(
                    "Downloaded PDF from {url} exceeds the {} MiB extraction limit. Try a smaller copy, a cached/OCR version, or a Zotero attachment.",
                    paperseed::app::MAX_PDF_EXTRACTION_BYTES / (1024 * 1024)
                )));
            }
            bytes.extend_from_slice(&chunk);
        }
        let content = run_blocking("pdf_extract", move || {
            paperseed::app::extract_pdf_text_from_bytes(&bytes)
        })
        .await
        .map_err(|_| {
            ZoteroMcpError::InvalidInput(format!(
                "Downloaded paper from {url}, but the PDF parser failed on it. Try a real, decrypted PDF, an OCR copy, or a Zotero attachment."
            ))
        })?
            .map_err(|error| {
                ZoteroMcpError::InvalidInput(format!(
                    "Downloaded paper from {url}, but its PDF text could not be read: {error}. Try a real, decrypted PDF, an OCR copy, or a Zotero attachment."
                ))
            })?
            .ok_or_else(|| {
            ZoteroMcpError::InvalidInput(format!(
                "Downloaded paper from {url}, but no extractable PDF text was found. Try a cached/OCR copy or a Zotero attachment."
            ))
        })?;
        let chars = u32::try_from(content.chars().count()).ok();
        let item_key = resolved
            .paper_id
            .clone()
            .or(resolved.arxiv_id.clone())
            .or(resolved.doi.clone())
            .or(resolved.url.clone())
            .unwrap_or_else(|| "open_paper".into());
        Ok(Some(FulltextContent {
            item_key,
            content,
            indexed_pages: None,
            total_pages: None,
            indexed_chars: chars,
            total_chars: chars,
        }))
    }

    async fn resolve_open_pdf_url(&self, resolved: &OpenResolved) -> Option<String> {
        if let Some(url) = resolved.url.clone() {
            return Some(url);
        }
        if let Some(arxiv) = resolved.arxiv_id.as_deref() {
            return Some(format!("https://arxiv.org/pdf/{arxiv}"));
        }
        if let Some(isbn) = resolved.isbn.as_deref()
            && let Ok(hits) = self
                .paper_search
                .openlibrary()
                .search(&format!("isbn:{isbn}"), 1)
                .await
            && let Some(hit) = hits.into_iter().next()
            && let Some(oa_pdf) = hit.oa_pdf_url
        {
            return Some(oa_pdf);
        }
        let doi = resolved.doi.as_deref()?;
        if let Ok(work) = self.resolve_doi(doi).await
            && let Some(url) = work.oa_pdf_url
        {
            return Some(url);
        }
        paperseed::resolver::ResolverClient::new(None)
            .resolve_doi(doi, None)
            .await
            .ok()
            .and_then(|paper| paper.open_pdf_url)
    }

    fn mirror_open_access_hits(&self, hits: &[PaperHit]) {
        if self.paperseed_auto_download.not() {
            return;
        }
        let Some(api) = &self.paperseed else {
            return;
        };
        let api = api.clone();
        // Mirror hits that already carry an OA PDF url, plus hits that expose a
        // DOI (even without an OA url) so we can resolve one via Unpaywall/
        // OpenAlex — this captures metadata-only sources (Crossref, PubMed,
        // DBLP) whose hits would otherwise never enter the corpus.
        let hits: Vec<PaperHit> = hits
            .iter()
            .filter(|hit| hit.cache.is_none() && (hit.oa_pdf_url.is_some() || hit.doi.is_some()))
            .cloned()
            .collect();
        // Spawn per-paper download in detached OS threads so the main runtime can
        // exit immediately (critical for CLI UX). Each thread builds its own
        // one-shot runtime.
        for hit in hits {
            let api = api.clone();
            std::thread::spawn(move || {
                let rt = match tokio::runtime::Builder::new_current_thread()
                    .enable_all()
                    .build()
                {
                    Ok(rt) => rt,
                    Err(_) => return,
                };
                rt.block_on(async {
                    if let Err(error) = mirror_open_access_hit(&api, &hit).await {
                        let _skipped = (&hit.title, error);
                    }
                });
            });
        }
    }

    fn annotate_cached_hits(&self, hits: &mut [PaperHit]) {
        let Some(api) = &self.paperseed else {
            return;
        };
        let matches = api.find_cached_hits(hits);
        for (hit, entry) in hits.iter_mut().zip(matches) {
            if let Some(entry) = entry {
                let has_full_text = entry.has_full_text();
                let yams_indexed = entry.yams_hash.is_some();
                hit.cache = Some(CachedPaperSummary {
                    paper_id: entry.paper.metadata.id,
                    cached: true,
                    has_full_text,
                    yams_indexed,
                });
            }
        }
    }

    pub fn backend_mode(&self) -> BackendMode {
        self.backend.mode()
    }

    pub fn backend_capabilities(&self) -> BackendCapabilities {
        self.backend.capabilities()
    }

    pub fn backend_info(&self) -> BackendInfo {
        let caps = self.backend.capabilities();
        BackendInfo {
            mode: match self.backend.mode() {
                BackendMode::Cloud => "cloud",
                BackendMode::Local => "local",
                BackendMode::Hybrid => "hybrid",
            }
            .to_string(),
            read_library: caps.read_library,
            write_basic: caps.write_basic,
            file_upload: caps.file_upload,
            group_libraries: caps.group_libraries,
            request_router: crate::request_router::global_request_router().snapshot(),
        }
    }

    fn ensure_write_supported(&self, operation: &str) -> Result<()> {
        if self.backend.capabilities().write_basic {
            return Ok(());
        }

        let mode = match self.backend.mode() {
            BackendMode::Cloud => "cloud",
            BackendMode::Local => "local",
            BackendMode::Hybrid => "hybrid",
        };
        Err(ZoteroMcpError::InvalidInput(format!(
            "'{operation}' is not available for the active {mode} backend. Switch to a cloud Zotero Web API configuration to use write operations."
        )))
    }

    pub fn validate_collection_request(&self, req: &CollectionWriteRequest) -> ValidationReport {
        validation::validate_collection_request(req)
    }

    pub fn validate_item_request(&self, req: &ItemWriteRequest) -> ValidationReport {
        validation::validate_item_request(req)
    }

    pub fn validate_collection_update_request(
        &self,
        req: &CollectionUpdateRequest,
    ) -> ValidationReport {
        validation::validate_collection_update_request(req)
    }

    pub fn validate_item_update_request(&self, req: &ItemUpdateRequest) -> ValidationReport {
        validation::validate_item_update_request(req)
    }

    pub fn validate_delete_collection_request(
        &self,
        req: &DeleteCollectionRequest,
    ) -> ValidationReport {
        validation::validate_delete_collection_request(req)
    }

    pub fn validate_delete_item_request(&self, req: &DeleteItemRequest) -> ValidationReport {
        validation::validate_delete_item_request(req)
    }

    pub async fn search_items(&self, query: SearchItemsQuery) -> Result<Vec<ItemSummary>> {
        self.backend.search_items(query).await
    }

    /// Agent-facing library search with pagination envelope.
    pub async fn search_items_page(&self, query: SearchItemsQuery) -> Result<ItemListResult> {
        let q_echo = query.q.clone();
        let offset = query.start;
        let mut query = query.normalized();
        let limit = query.limit;
        // Fetch a real sentinel; backends clamp requests to 100 rows.
        query.limit = (limit + 1).min(100);
        let mut hits = self.backend.search_items(query.clone()).await?;
        let has_more = if limit == 100 && hits.len() == 100 {
            query.start = offset.checked_add(limit).ok_or_else(|| {
                ZoteroMcpError::InvalidInput("library page offset exceeds u32 range".into())
            })?;
            query.limit = 1;
            !self.backend.search_items(query).await?.is_empty()
        } else {
            hits.len() > limit as usize
        };
        hits.truncate(limit as usize);
        // A later empty/short page cannot establish the total (e.g. offset 999).
        let total_count = (offset == 0 && !has_more).then_some(hits.len() as u32);
        Ok(ItemListResult {
            query: q_echo,
            total_count,
            count_kind: if total_count.is_some() {
                crate::models::CountKind::Exact
            } else {
                crate::models::CountKind::Unknown
            },
            offset,
            limit,
            has_more,
            next_offset: if has_more {
                Some(offset.saturating_add(limit))
            } else {
                None
            },
            hits,
        })
    }

    pub async fn list_collections(
        &self,
        query: ListCollectionsQuery,
    ) -> Result<Vec<crate::models::CollectionSummary>> {
        self.backend.list_collections(query).await
    }

    pub async fn list_collections_page(
        &self,
        query: ListCollectionsQuery,
    ) -> Result<CollectionListResult> {
        let offset = query.start;
        let mut query = query.normalized();
        let limit = query.limit;
        query.limit = (limit + 1).min(100);
        let mut hits = self.backend.list_collections(query.clone()).await?;
        let has_more = if limit == 100 && hits.len() == 100 {
            query.start = offset.checked_add(limit).ok_or_else(|| {
                ZoteroMcpError::InvalidInput("library page offset exceeds u32 range".into())
            })?;
            query.limit = 1;
            !self.backend.list_collections(query).await?.is_empty()
        } else {
            hits.len() > limit as usize
        };
        hits.truncate(limit as usize);
        let total_count = (offset == 0 && !has_more).then_some(hits.len() as u32);
        Ok(CollectionListResult {
            total_count,
            count_kind: if total_count.is_some() {
                crate::models::CountKind::Exact
            } else {
                crate::models::CountKind::Unknown
            },
            offset,
            limit,
            has_more,
            next_offset: if has_more {
                Some(offset.saturating_add(limit))
            } else {
                None
            },
            hits,
        })
    }

    pub async fn get_item(&self, key: &str) -> Result<ItemDetail> {
        self.backend.get_item(key).await
    }

    pub async fn get_pdf_text(&self, attachment_key: &str) -> Result<FulltextContent> {
        if let Some(fulltext) = self.try_cached_fulltext(attachment_key)? {
            return Ok(fulltext);
        }
        self.backend.get_pdf_text(attachment_key).await
    }

    /// Fetch a bounded page of PDF text for MCP-style context use.
    pub async fn get_pdf_text_page(
        &self,
        attachment_key: &str,
        max_chars: Option<usize>,
        offset: Option<usize>,
    ) -> Result<FulltextPage> {
        let max_chars = validated_fulltext_limit(max_chars)?;
        let fulltext = self.get_pdf_text(attachment_key).await?;
        paginate_fulltext(&fulltext, max_chars, offset.unwrap_or(0))
    }

    pub async fn get_item_fulltext(&self, attachment_key: &str) -> Result<FulltextContent> {
        if let Some(fulltext) = self.try_cached_fulltext(attachment_key)? {
            return Ok(fulltext);
        }
        self.backend.get_item_fulltext(attachment_key).await
    }

    /// Fetch a bounded page of indexed full text for MCP-style context use.
    pub async fn get_item_fulltext_page(
        &self,
        attachment_key: &str,
        max_chars: Option<usize>,
        offset: Option<usize>,
    ) -> Result<FulltextPage> {
        let max_chars = validated_fulltext_limit(max_chars)?;
        let fulltext = self.get_item_fulltext(attachment_key).await?;
        paginate_fulltext(&fulltext, max_chars, offset.unwrap_or(0))
    }

    #[tracing::instrument(level = "debug", skip(self))]
    pub async fn get_paper_structure(
        &self,
        item_key: &str,
        attachment_key: Option<&str>,
    ) -> Result<PaperStructure> {
        if attachment_key.is_none()
            && let Some(structure) = self.try_cached_paper_structure(item_key)?
        {
            return Ok(structure);
        }
        let item = self.backend.get_item(item_key).await?;
        let selected_attachment = pdf::select_attachment_for_reading(
            &item.attachments,
            attachment_key,
        )
        .ok_or_else(|| {
            ZoteroMcpError::InvalidInput(format!("no attachments available for item '{item_key}'"))
        })?;

        let cache_key: PaperCacheKey = (
            item_key.to_string(),
            selected_attachment.key.clone(),
            selected_attachment.version,
        );

        {
            let cache = self.paper_cache.lock().await;
            if let Some(cached) = cache.get(&cache_key) {
                return Ok(cached.clone());
            }
        }

        let structure = if let Some(cfg) = &self.paper_config {
            match self
                .try_grobid_structure(item_key, &selected_attachment.key, cfg)
                .await
            {
                Ok(s) => s,
                Err(err) => {
                    let fulltext = self
                        .backend
                        .get_item_fulltext(&selected_attachment.key)
                        .await?;
                    let mut s = paper::build_from_fulltext(&item, &fulltext);
                    s.source = crate::models::PaperStructureSource::GrobidUnavailable {
                        reason: crate::error::sanitize_message(&err.to_string(), &[]),
                    };
                    s
                }
            }
        } else {
            let fulltext = self
                .backend
                .get_item_fulltext(&selected_attachment.key)
                .await?;
            paper::build_from_fulltext(&item, &fulltext)
        };

        let mut cache = self.paper_cache.lock().await;
        cache.insert(cache_key, structure.clone());
        Ok(structure)
    }

    #[tracing::instrument(level = "debug", skip(self, cfg))]
    async fn try_grobid_structure(
        &self,
        item_key: &str,
        attachment_key: &str,
        cfg: &PaperConfig,
    ) -> Result<PaperStructure> {
        let base_url = match &cfg.grobid_url {
            Some(url) if url.trim().is_empty().not() => url.trim().to_string(),
            _ if cfg.grobid_auto_spawn => {
                paper::docker::ensure_grobid_ready(&cfg.grobid_image, GROBID_DEFAULT_PORT).await?
            }
            _ => {
                return Err(ZoteroMcpError::InvalidInput(
                    "GROBID not configured (grobid_url unset and grobid_auto_spawn=false)"
                        .to_string(),
                ));
            }
        };

        let client = GrobidClient::new(&base_url, cfg.grobid_timeout_secs)?;
        if client.is_alive().await.not() {
            return Err(ZoteroMcpError::Http(format!(
                "GROBID not responding at {base_url}/api/isalive"
            )));
        }

        let bytes = self.backend.get_attachment_bytes(attachment_key).await?;
        let tei_xml = client.process_fulltext(bytes).await?;
        let (item_key, attachment_key) = (item_key.to_string(), attachment_key.to_string());
        run_blocking("tei_parse", move || {
            tei::parse_tei(&item_key, &attachment_key, &tei_xml)
        })
        .await
        .map_err(|_| ZoteroMcpError::Serde("GROBID TEI parsing failed unexpectedly".to_string()))?
    }

    pub async fn query_paper(
        &self,
        item_key: &str,
        selector: &str,
        attachment_key: Option<&str>,
    ) -> Result<serde_json::Value> {
        let structure = self.get_paper_structure(item_key, attachment_key).await?;
        paper::query(&structure, selector)
    }

    /// Extract page-anchored verbatim snippets from a Zotero item or cached
    /// Paperseed paper. Prefers raw `pdftotext` form-feed page breaks when a
    /// local PDF is available, falling back to stored fulltext.
    pub async fn query_paper_snippets(
        &self,
        item_key: &str,
        attachment_key: Option<&str>,
        opts: paper::snippet::SnippetQueryOptions,
    ) -> Result<paper::snippet::PaperSnippetResult> {
        if let Some(api) = &self.paperseed
            && let Ok(cached) = api.get_cached_paper(item_key)
        {
            if attachment_key.is_some() {
                return Err(ZoteroMcpError::InvalidInput(format!(
                    "cached paper '{item_key}' does not support --attachment (attachment overrides apply only to Zotero library items).\nTry:\n  paperbridge papers query --key {item_key} --snippet <TEXT>"
                )));
            }
            let pdf_path = std::path::Path::new(&cached.stored_path);
            let is_pdf = cached.mime.eq_ignore_ascii_case("application/pdf")
                || pdf_path
                    .extension()
                    .and_then(|e| e.to_str())
                    .is_some_and(|e| e.eq_ignore_ascii_case("pdf"));
            if is_pdf
                && pdf_path.is_file()
                && let Some(raw) = paper::snippet::extract_raw_pdftotext_pages(pdf_path).await
            {
                let (pages, kind) = paper::snippet::split_into_pages(&raw, None, true);
                return paper::snippet::extract_snippets(
                    item_key,
                    Some(cached.paper_id),
                    None,
                    &pages,
                    kind,
                    &opts,
                );
            }
            let fulltext = api.get_cached_paper_fulltext(item_key)?;
            let (pages, kind) = paper::snippet::split_into_pages(
                &fulltext.content,
                fulltext.total_pages.or(fulltext.indexed_pages),
                false,
            );
            return paper::snippet::extract_snippets(
                item_key,
                Some(cached.paper_id),
                None,
                &pages,
                kind,
                &opts,
            );
        }

        let item = self.backend.get_item(item_key).await?;
        let selected_attachment = pdf::select_attachment_for_reading(
            &item.attachments,
            attachment_key,
        )
        .ok_or_else(|| {
            ZoteroMcpError::InvalidInput(format!("no attachments available for item '{item_key}'"))
        })?;

        if let Some(path_str) = selected_attachment.path.as_deref() {
            let pdf_path = std::path::Path::new(path_str);
            let is_pdf = selected_attachment
                .content_type
                .as_deref()
                .is_some_and(|m| m.eq_ignore_ascii_case("application/pdf"))
                || pdf_path
                    .extension()
                    .and_then(|e| e.to_str())
                    .is_some_and(|e| e.eq_ignore_ascii_case("pdf"));
            if is_pdf
                && pdf_path.is_file()
                && let Some(raw) = paper::snippet::extract_raw_pdftotext_pages(pdf_path).await
            {
                let (pages, kind) = paper::snippet::split_into_pages(&raw, None, true);
                return paper::snippet::extract_snippets(
                    item_key,
                    None,
                    Some(selected_attachment.key.clone()),
                    &pages,
                    kind,
                    &opts,
                );
            }
        }

        let fulltext = self
            .backend
            .get_item_fulltext(&selected_attachment.key)
            .await?;
        let (pages, kind) = paper::snippet::split_into_pages(
            &fulltext.content,
            fulltext.total_pages.or(fulltext.indexed_pages),
            false,
        );
        paper::snippet::extract_snippets(
            item_key,
            None,
            Some(selected_attachment.key.clone()),
            &pages,
            kind,
            &opts,
        )
    }

    /// Build a deterministic SKILL.md scaffold from a paper's parsed structure.
    /// Accepts a Zotero item key or a cached Paperseed paper ID (same routing
    /// as `get_paper_structure`).
    pub async fn prepare_paper_for_skill(
        &self,
        item_key: &str,
        attachment_key: Option<&str>,
    ) -> Result<SkillPayload> {
        let structure = self.get_paper_structure(item_key, attachment_key).await?;
        Ok(crate::skill::build_skill_scaffold(&structure))
    }

    pub async fn create_collection(
        &self,
        req: CollectionWriteRequest,
    ) -> Result<CollectionSummary> {
        self.ensure_write_supported("create_collection")?;
        let report = self.validate_collection_request(&req);
        if report.valid.not() {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "collection validation failed: {}",
                summarize_validation_report(&report)
            )));
        }
        self.backend.create_collection(req).await
    }

    pub async fn create_item(&self, req: ItemWriteRequest) -> Result<ItemDetail> {
        self.ensure_write_supported("create_item")?;
        let report = self.validate_item_request(&req);
        if report.valid.not() {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "item validation failed: {}",
                summarize_validation_report(&report)
            )));
        }
        self.backend.create_item(req).await
    }

    pub async fn update_collection(
        &self,
        req: CollectionUpdateRequest,
    ) -> Result<CollectionSummary> {
        self.ensure_write_supported("update_collection")?;
        let report = self.validate_collection_update_request(&req);
        if report.valid.not() {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "collection update validation failed: {}",
                summarize_validation_report(&report)
            )));
        }
        self.backend.update_collection(req).await
    }

    pub async fn update_item(&self, req: ItemUpdateRequest) -> Result<ItemDetail> {
        self.ensure_write_supported("update_item")?;
        let report = self.validate_item_update_request(&req);
        if report.valid.not() {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "item update validation failed: {}",
                summarize_validation_report(&report)
            )));
        }
        self.backend.update_item(req).await
    }

    pub async fn delete_collection(&self, req: DeleteCollectionRequest) -> Result<()> {
        self.ensure_write_supported("delete_collection")?;
        let report = self.validate_delete_collection_request(&req);
        if report.valid.not() {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "delete collection validation failed: {}",
                summarize_validation_report(&report)
            )));
        }
        self.backend.delete_collection(req).await
    }

    pub async fn delete_item(&self, req: DeleteItemRequest) -> Result<()> {
        self.ensure_write_supported("delete_item")?;
        let report = self.validate_delete_item_request(&req);
        if report.valid.not() {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "delete item validation failed: {}",
                summarize_validation_report(&report)
            )));
        }
        self.backend.delete_item(req).await
    }

    pub async fn resolve_doi(&self, doi: &str) -> Result<CrossrefWork> {
        let mut work = self.crossref.resolve_doi(doi).await?;
        work.oa_pdf_url = self.unpaywall_pdf(&work.doi).await;
        Ok(work)
    }

    async fn unpaywall_pdf(&self, doi: &str) -> Option<String> {
        let unpaywall = self.unpaywall.as_ref()?;
        match unpaywall.lookup(doi).await {
            Ok(pdf) => pdf,
            Err(e) => {
                let _enrichment_failure = (doi, e);
                None
            }
        }
    }

    /// OpenAlex `is_retracted`, bounded by `OPENALEX_NOTICE_TIMEOUT`.
    /// `Ok(None)`: OpenAlex has no record (404). `Err(())`: failed or timed out.
    async fn openalex_retracted(&self, doi: &str) -> Option<std::result::Result<Option<bool>, ()>> {
        let openalex = self.openalex.as_ref()?;
        let outcome =
            tokio::time::timeout(OPENALEX_NOTICE_TIMEOUT, openalex.is_retracted(doi)).await;
        Some(match outcome {
            Ok(Ok(flag)) => Ok(flag),
            Ok(Err(error)) => {
                debug!(%error, "OpenAlex retraction check failed");
                Err(())
            }
            Err(_) => {
                debug!("OpenAlex retraction check timed out");
                Err(())
            }
        })
    }

    /// `resolve_doi` plus the OpenAlex retraction signal. Crossref notices come
    /// from the same Crossref record; OpenAlex is consulted only when Crossref
    /// lists no retraction, and its failure never fails the resolve.
    /// Unpaywall and OpenAlex run concurrently after Crossref.
    pub async fn resolve_doi_with_notices(&self, doi: &str) -> Result<CrossrefWork> {
        let mut work = self.crossref.resolve_doi(doi).await?;
        work.notices_checked.push("crossref".into());
        let crossref_retracted = work
            .notices
            .iter()
            .any(|notice| crate::crossref::is_retraction_class(&notice.notice_type));
        let openalex_check = async {
            if crossref_retracted {
                None
            } else {
                self.openalex_retracted(&work.doi).await
            }
        };
        let (oa_pdf_url, openalex) = tokio::join!(self.unpaywall_pdf(&work.doi), openalex_check);
        work.oa_pdf_url = oa_pdf_url;
        match openalex {
            Some(Ok(Some(retracted))) => {
                work.notices_checked.push("openalex".into());
                if retracted {
                    work.openalex_only_retracted = Some(true);
                }
            }
            Some(Err(())) => work.notices_failed.push("openalex".into()),
            // Not attached, skipped after a Crossref retraction, or no OpenAlex
            // record (404): nothing was checked, so list it nowhere.
            Some(Ok(None)) | None => {}
        }
        Ok(work)
    }

    pub async fn resolve_source_access(
        &self,
        url: Option<&str>,
        doi: Option<&str>,
    ) -> Result<SourceAccessResolution> {
        let (mut resolution, resolved_doi) = match (url, doi) {
            (Some(_), Some(_)) => {
                return Err(ZoteroMcpError::InvalidInput(
                    "provide exactly one of url or doi".to_string(),
                ));
            }
            (None, None) => {
                return Err(ZoteroMcpError::InvalidInput(
                    "provide exactly one of url or doi".to_string(),
                ));
            }
            (Some(target), None) => (self.institution_access.resolve(target, None)?, None),
            (None, Some(doi)) => {
                let (work, resolution) = self.route_for_doi(doi).await?;
                (resolution, Some(work.doi))
            }
        };

        self.apply_holdings_lookup(&mut resolution, resolved_doi.as_deref())
            .await;
        Ok(resolution)
    }

    /// Resolve a DOI once and return both its Crossref record and the access
    /// route, for callers that need the metadata as well as the URL.
    pub async fn resolve_doi_access(
        &self,
        doi: &str,
    ) -> Result<(CrossrefWork, SourceAccessResolution)> {
        let (work, mut resolution) = self.route_for_doi(doi).await?;
        self.apply_holdings_lookup(&mut resolution, Some(&work.doi))
            .await;
        Ok((work, resolution))
    }

    /// Fetch one paper through the operator's Chrome and ingest it. One tab
    /// at a time: concurrent calls queue behind a process-wide lock so MCP
    /// hosts cannot fan requests out at a publisher.
    pub async fn fetch_paper(
        &self,
        doi: &str,
        cdp_url: Option<&str>,
        force: bool,
    ) -> Result<crate::fetch::FetchOutcome> {
        static ONE_TAB: tokio::sync::Mutex<()> = tokio::sync::Mutex::const_new(());
        let mut connector = crate::fetch::ChromeConnector::new(cdp_url)?;
        let options = crate::fetch::FetchOptions {
            force,
            ..Default::default()
        };
        let _one_tab = ONE_TAB.lock().await;
        let mut session = crate::fetch::FetchSession::default();
        Ok(crate::fetch::fetch_doi(
            self,
            self.paperseed.as_ref(),
            &mut connector,
            doi,
            &options,
            &mut session,
        )
        .await)
    }

    /// Fallback routes for `papers fetch`, from the institutional profile.
    pub fn fetch_route_hints(
        &self,
        doi: &str,
        publisher_url: Option<&str>,
    ) -> crate::access::FetchRouteHints {
        self.institution_access
            .fetch_route_hints(doi, publisher_url)
    }

    async fn route_for_doi(&self, doi: &str) -> Result<(CrossrefWork, SourceAccessResolution)> {
        let work = self.resolve_doi(doi).await?;
        let resolution = if let Some(oa_pdf_url) = work.oa_pdf_url.as_deref() {
            self.institution_access
                .resolve_direct(oa_pdf_url, Some(&work.doi))?
        } else {
            let target = work
                .url
                .clone()
                .unwrap_or_else(|| format!("https://doi.org/{}", work.doi));
            self.institution_access.resolve(&target, Some(&work.doi))?
        };
        Ok((work, resolution))
    }

    async fn apply_holdings_lookup(
        &self,
        resolution: &mut SourceAccessResolution,
        resolved_doi: Option<&str>,
    ) {
        if resolution.resolver.is_some() {
            match self
                .institution_access
                .resolve_holdings(&resolution.target_url, resolved_doi)
                .await
            {
                Ok(options) => self.institution_access.apply_holdings(resolution, options),
                Err(_) => {
                    resolution.holdings_status = HoldingsStatus::Error;
                    resolution.resolver_error = Some(
                        "institutional resolver lookup failed; inspect selected_url before opening it manually"
                            .to_string(),
                    );
                    resolution.browser_open_allowed = false;
                }
            }
        }
    }

    pub async fn validate_item_online(&self, req: &ItemWriteRequest) -> Result<ValidationReport> {
        let mut report = validation::validate_item_request(req);

        let doi = match req.doi.as_deref() {
            Some(d) if d.trim().is_empty().not() && validation::looks_like_doi(d) => d.trim(),
            _ => return Ok(report),
        };

        let work = match self.crossref.resolve_doi(doi).await {
            Ok(w) => w,
            Err(ZoteroMcpError::Api { status: 404, .. }) => {
                report.issues.push(ValidationIssue {
                    level: ValidationIssueLevel::Warning,
                    field: "doi".to_string(),
                    message: format!("DOI '{doi}' not found in Crossref"),
                });
                return Ok(report);
            }
            Err(e) => {
                report.issues.push(ValidationIssue {
                    level: ValidationIssueLevel::Warning,
                    field: "doi".to_string(),
                    message: format!("Crossref lookup failed: {e}"),
                });
                return Ok(report);
            }
        };

        if let Some(req_title) = req.title.as_deref()
            && let Some(cr_title) = work.title.as_deref()
            && titles_match(req_title, cr_title).not()
        {
            report.issues.push(ValidationIssue {
                level: ValidationIssueLevel::Warning,
                field: "title".to_string(),
                message: format!(
                    "Title mismatch: provided '{}', Crossref has '{}'",
                    req_title, cr_title
                ),
            });
        }

        if let Some(req_date) = req.date.as_deref()
            && let Some(cr_year) = work.year.as_deref()
            && req_date.contains(cr_year).not()
        {
            report.issues.push(ValidationIssue {
                level: ValidationIssueLevel::Warning,
                field: "date".to_string(),
                message: format!(
                    "Year mismatch: provided date '{}', Crossref year is '{}'",
                    req_date, cr_year
                ),
            });
        }

        Ok(report)
    }

    pub async fn prepare_vox_text(&self, req: PrepareVoxTextRequest) -> Result<VoxTextPayload> {
        let max_chars = req.max_chars_per_chunk.unwrap_or(DEFAULT_CHUNK_SIZE);

        if let Some(text) = req.text {
            let source = req
                .source_label
                .unwrap_or_else(|| "manual-text".to_string());
            return Ok(pdf::prepare_vox_payload(&source, &text, max_chars));
        }

        if let Some(attachment_key) = req.attachment_key {
            if let Some(fulltext) = self.try_cached_fulltext(&attachment_key)? {
                let source = req
                    .source_label
                    .unwrap_or_else(|| format!("paperseed:{attachment_key}"));
                return Ok(pdf::prepare_vox_payload_from_fulltext(
                    &source, &fulltext, max_chars,
                ));
            }
            match self.backend.get_pdf_text(&attachment_key).await {
                Ok(fulltext) => {
                    let source = req
                        .source_label
                        .unwrap_or_else(|| format!("attachment:{attachment_key}"));
                    return Ok(pdf::prepare_vox_payload_from_fulltext(
                        &source, &fulltext, max_chars,
                    ));
                }
                Err(backend_err) => {
                    if let Some(fulltext) = self.try_cached_fulltext_by_query(&attachment_key)? {
                        let source = req
                            .source_label
                            .unwrap_or_else(|| format!("paperseed:{attachment_key}"));
                        return Ok(pdf::prepare_vox_payload_from_fulltext(
                            &source, &fulltext, max_chars,
                        ));
                    }
                    return Err(backend_err);
                }
            }
        }

        Err(ZoteroMcpError::InvalidInput(
            "Provide either 'text' or 'attachment_key'".to_string(),
        ))
    }

    pub async fn prepare_item_for_vox(
        &self,
        req: PrepareItemForVoxRequest,
    ) -> Result<ItemVoxPayload> {
        if req.attachment_key.is_none()
            && let Some(payload) =
                self.try_prepare_cached_item_for_vox(&req.item_key, req.max_chars_per_chunk)?
        {
            return Ok(payload);
        }
        let max_chars = req.max_chars_per_chunk.unwrap_or(DEFAULT_CHUNK_SIZE);
        let item = self.backend.get_item(&req.item_key).await?;

        let attachment =
            pdf::select_attachment_for_reading(&item.attachments, req.attachment_key.as_deref())
                .ok_or_else(|| {
                    ZoteroMcpError::InvalidInput(format!(
                        "No attachments available for item '{}'.",
                        item.key
                    ))
                })?;

        if let Some(expected) = req.attachment_key.as_deref()
            && attachment.key != expected
        {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "Attachment '{}' was not found for item '{}'.",
                expected, item.key
            )));
        }

        let fulltext = self.backend.get_pdf_text(&attachment.key).await?;
        Ok(pdf::build_item_vox_payload(
            &item.key,
            &item.title,
            attachment,
            &fulltext,
            max_chars,
        ))
    }

    pub async fn prepare_search_result_for_vox(
        &self,
        req: PrepareSearchResultForVoxRequest,
    ) -> Result<SearchVoxPayload> {
        let query = req.q.trim().to_string();
        if query.is_empty() {
            return Err(ZoteroMcpError::InvalidInput(
                "Parameter 'q' cannot be empty".to_string(),
            ));
        }

        let paper_hits = self
            .search_papers(SearchOptions {
                query: query.clone(),
                limit_per_source: req.search_limit.unwrap_or(DEFAULT_PIPELINE_SEARCH_LIMIT),
                sources: None,
                timeout_ms: 8_000,
                offset: 0,
                limit: 0,
                cache_mode: SearchCacheMode::Auto,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await?
            .hits;
        let result_index = req.result_index.unwrap_or(0);
        if let Some(selected) = paper_hits.get(result_index)
            && let Some(cache) = &selected.cache
        {
            let prepared = self
                .try_prepare_cached_item_for_vox(&cache.paper_id, req.max_chars_per_chunk)?
                .ok_or_else(|| {
                    ZoteroMcpError::InvalidInput(format!(
                        "Cached paper '{}' is not readable yet",
                        cache.paper_id
                    ))
                })?;
            return Ok(SearchVoxPayload {
                query,
                result_index,
                result_count: paper_hits.len(),
                selected_item: ItemSummary {
                    key: cache.paper_id.clone(),
                    item_type: "cached_paper".to_string(),
                    title: selected.title.clone(),
                    doi: selected.doi.clone(),
                    creators: selected.authors.clone(),
                    year: selected.year.clone(),
                    url: selected.url.clone().or_else(|| selected.oa_pdf_url.clone()),
                },
                prepared,
            });
        }

        let results = self
            .search_items(SearchItemsQuery {
                q: Some(query.clone()),
                qmode: req.qmode,
                item_type: req.item_type,
                tag: req.tag,
                limit: req.search_limit.unwrap_or(DEFAULT_PIPELINE_SEARCH_LIMIT),
                start: 0,
            })
            .await?;
        if results.is_empty() {
            // Only this explicitly natural-language pipeline may fall back to cache search.
            if result_index == 0
                && let Some(fulltext) = self.try_cached_fulltext_by_query(&query)?
                && let Some(prepared) = self
                    .try_prepare_cached_item_for_vox(&fulltext.item_key, req.max_chars_per_chunk)?
            {
                return Ok(SearchVoxPayload {
                    query,
                    result_index,
                    result_count: 1,
                    selected_item: ItemSummary {
                        key: prepared.item_key.clone(),
                        item_type: "cached_paper".into(),
                        title: prepared.item_title.clone(),
                        doi: None,
                        creators: Vec::new(),
                        year: None,
                        url: None,
                    },
                    prepared,
                });
            }
            return Err(ZoteroMcpError::InvalidInput(format!(
                "No search results found for query '{}'.",
                query
            )));
        }

        let selected = results.get(result_index).cloned().ok_or_else(|| {
            ZoteroMcpError::InvalidInput(format!(
                "result_index {} is out of range for {} results",
                result_index,
                results.len()
            ))
        })?;

        let prepared = self
            .prepare_item_for_vox(PrepareItemForVoxRequest {
                item_key: selected.key.clone(),
                attachment_key: None,
                max_chars_per_chunk: req.max_chars_per_chunk,
            })
            .await?;

        Ok(SearchVoxPayload {
            query,
            result_index,
            result_count: results.len(),
            selected_item: selected,
            prepared,
        })
    }

    fn try_cached_fulltext(&self, paper_id: &str) -> Result<Option<FulltextContent>> {
        let Some(api) = &self.paperseed else {
            return Ok(None);
        };
        match api.get_cached_paper_fulltext(paper_id) {
            Ok(fulltext) => Ok(Some(fulltext)),
            Err(ZoteroMcpError::InvalidInput(_)) => Ok(None),
            Err(error) => Err(error),
        }
    }

    fn try_cached_fulltext_by_identity(
        &self,
        resolved: &OpenResolved,
    ) -> Result<Option<(String, FulltextContent)>> {
        let Some(api) = &self.paperseed else {
            return Ok(None);
        };
        let Some(entry) = api.find_cached_identity(
            resolved.doi.as_deref(),
            resolved.arxiv_id.as_deref(),
            resolved.url.as_deref(),
            resolved.isbn.as_deref(),
        ) else {
            return Ok(None);
        };
        let paper_id = entry.paper.metadata.id;
        Ok(self
            .try_cached_fulltext(&paper_id)?
            .map(|fulltext| (paper_id, fulltext)))
    }

    /// Natural-language fallback for the legacy read-search pipeline only.
    /// Identifier reads must never use query matches as identity evidence.
    fn try_cached_fulltext_by_query(&self, query: &str) -> Result<Option<FulltextContent>> {
        let Some(api) = &self.paperseed else {
            return Ok(None);
        };
        let hits = match api.search_cached_papers(query, 1) {
            Ok(hits) => hits,
            Err(_) => return Ok(None),
        };
        if let Some(hit) = hits.first()
            && let Some(cache) = &hit.cache
        {
            return self.try_cached_fulltext(&cache.paper_id);
        }
        Ok(None)
    }

    fn try_cached_paper_structure(&self, paper_id: &str) -> Result<Option<PaperStructure>> {
        let Some(api) = &self.paperseed else {
            return Ok(None);
        };
        let paper = match api.get_cached_paper(paper_id) {
            Ok(paper) => paper,
            Err(ZoteroMcpError::InvalidInput(_)) => return Ok(None),
            Err(error) => return Err(error),
        };
        let fulltext = match api.get_cached_paper_fulltext(paper_id) {
            Ok(fulltext) => fulltext,
            Err(ZoteroMcpError::InvalidInput(_)) => FulltextContent {
                item_key: paper_id.to_string(),
                content: String::new(),
                indexed_pages: None,
                total_pages: None,
                indexed_chars: None,
                total_chars: None,
            },
            Err(error) => return Err(error),
        };
        Ok(Some(cached_paper_structure(&paper, &fulltext)))
    }

    fn try_cached_paper_structure_by_identity(
        &self,
        resolved: &OpenResolved,
    ) -> Result<Option<(String, PaperStructure)>> {
        let Some(api) = &self.paperseed else {
            return Ok(None);
        };
        let Some(entry) = api.find_cached_identity(
            resolved.doi.as_deref(),
            resolved.arxiv_id.as_deref(),
            resolved.url.as_deref(),
            resolved.isbn.as_deref(),
        ) else {
            return Ok(None);
        };
        let paper_id = entry.paper.metadata.id;
        Ok(self
            .try_cached_paper_structure(&paper_id)?
            .map(|structure| (paper_id, structure)))
    }

    fn try_prepare_cached_item_for_vox(
        &self,
        item_key: &str,
        max_chars_per_chunk: Option<usize>,
    ) -> Result<Option<ItemVoxPayload>> {
        let Some(fulltext) = self.try_cached_fulltext(item_key)? else {
            return Ok(None);
        };
        let Some(api) = &self.paperseed else {
            return Ok(None);
        };
        let paper = match api.get_cached_paper(item_key) {
            Ok(paper) => paper,
            Err(ZoteroMcpError::InvalidInput(_)) => return Ok(None),
            Err(error) => return Err(error),
        };
        Ok(Some(ItemVoxPayload {
            item_key: paper.paper_id.clone(),
            item_title: paper.title.clone(),
            attachment: crate::models::AttachmentSummary {
                key: paper.paper_id.clone(),
                title: paper.title.clone(),
                content_type: Some(paper.mime.clone()),
                path: Some(paper.stored_path.clone()),
                version: None,
            },
            indexed_pages: fulltext.indexed_pages,
            total_pages: fulltext.total_pages,
            indexed_chars: fulltext.indexed_chars,
            total_chars: fulltext.total_chars,
            vox: pdf::prepare_vox_payload_from_fulltext(
                &format!("paperseed:{}", paper.paper_id),
                &fulltext,
                max_chars_per_chunk.unwrap_or(DEFAULT_CHUNK_SIZE),
            ),
        }))
    }
}

fn effective_cache_mode(
    requested: SearchCacheMode,
    sources: Option<&[PaperSource]>,
) -> SearchCacheMode {
    if requested != SearchCacheMode::Auto {
        return requested;
    }
    let Some(sources) = sources else {
        return SearchCacheMode::Auto;
    };
    let includes_cache = sources.contains(&PaperSource::Paperseed);
    if includes_cache.not() {
        return SearchCacheMode::Off;
    }
    if sources.len() == 1 {
        SearchCacheMode::Only
    } else {
        SearchCacheMode::Include
    }
}

/// Merge cache hits into the externals list. Cache hits that collide with an
/// external on DOI / arXiv / PMID / (title + first-author) replace the external
/// entry in place — preserving the external's list position so cache content
/// doesn't get force-promoted to the top. Cache hits with no collision stay at
/// the tail in their original order.
#[derive(Debug, Clone, Default)]
struct OpenResolved {
    doi: Option<String>,
    arxiv_id: Option<String>,
    isbn: Option<String>,
    chapter: Option<u32>,
    item_key: Option<String>,
    paper_id: Option<String>,
    attachment_key: Option<String>,
    url: Option<String>,
    research_hash: Option<String>,
    content_origin: Option<&'static str>,
}

fn resolve_open_targets(req: &OpenPaperRequest) -> Result<OpenResolved> {
    let targets = [
        req.hit_id.as_ref(),
        req.doi.as_ref(),
        req.arxiv_id.as_ref(),
        req.isbn.as_ref(),
        req.item_key.as_ref(),
        req.paper_id.as_ref(),
        req.attachment_key.as_ref(),
        req.url.as_ref(),
    ];
    if targets.iter().flatten().any(|s| s.trim().is_empty()) {
        return Err(ZoteroMcpError::InvalidInput(
            "Identifiers must not be empty. Try open_paper { hit_id } using a search result."
                .into(),
        ));
    }
    let count = targets.iter().flatten().count();
    let attachment_override = req.item_key.is_some() && req.attachment_key.is_some() && count == 2;
    if count > 1 && !attachment_override {
        return Err(ZoteroMcpError::InvalidInput("Provide exactly one target identifier, or item_key plus attachment_key to override its attachment.".into()));
    }
    let mut r = OpenResolved {
        doi: req.doi.as_ref().and_then(|d| normalize_doi(d)),
        arxiv_id: req.arxiv_id.as_ref().and_then(|a| normalize_arxiv_id(a)),
        isbn: req
            .isbn
            .as_ref()
            .and_then(|i| crate::book::normalize_isbn(i)),
        chapter: req.chapter,
        item_key: req.item_key.clone(),
        paper_id: req.paper_id.clone(),
        attachment_key: req.attachment_key.clone(),
        url: req.url.as_deref().map(normalize_open_url).transpose()?,
        research_hash: None,
        content_origin: None,
    };

    if let Some(hit_id) = req.hit_id.as_deref() {
        if let Some(rest) = hit_id.strip_prefix("arxiv:") {
            r.arxiv_id = normalize_arxiv_id(rest);
        } else if let Some(rest) = hit_id.strip_prefix("doi:") {
            r.doi = normalize_doi(rest);
        } else if let Some(rest) = hit_id.strip_prefix("isbn:") {
            r.isbn = crate::book::normalize_isbn(rest);
            if r.isbn.is_none() {
                return Err(ZoteroMcpError::InvalidInput(format!(
                    "Invalid ISBN in hit_id: '{rest}'. Expected a valid 10-digit or 13-digit ISBN with correct checksum."
                )));
            }
        } else if let Some(rest) = hit_id.strip_prefix("pmid:") {
            return Err(ZoteroMcpError::InvalidInput(format!(
                "PMID opening is not supported yet. Try resolve_source_access {{ url: \"https://pubmed.ncbi.nlm.nih.gov/{rest}/\" }} or search_papers {{ query: \"{rest}\", sources: [\"pubmed\", \"europe_pmc\"], detail: \"full\" }}."
            )));
        } else if let Some(rest) = hit_id.strip_prefix("paperseed:") {
            r.paper_id = (!rest.trim().is_empty()).then(|| rest.to_string());
        } else if let Some(rest) = hit_id.strip_prefix("research:") {
            if !rest.is_empty() {
                r.research_hash = Some(rest.to_string());
            }
        } else if let Some(rest) = hit_id.strip_prefix("zotero:") {
            r.item_key = (!rest.trim().is_empty()).then(|| rest.to_string());
        } else if let Some(rest) = hit_id.strip_prefix("url:") {
            r.url = Some(normalize_open_url(rest)?);
        } else if hit_id.contains('/') {
            // bare DOI in hit_id
            r.doi = r.doi.or_else(|| normalize_doi(hit_id));
        }
    }

    if let Some(raw_isbn) = req.isbn.as_deref()
        && r.isbn.is_none()
    {
        return Err(ZoteroMcpError::InvalidInput(format!(
            "Invalid ISBN: '{raw_isbn}'. Expected a valid 10-digit or 13-digit ISBN with correct checksum."
        )));
    }

    if r.doi.is_none()
        && r.arxiv_id.is_none()
        && r.isbn.is_none()
        && r.item_key.is_none()
        && r.paper_id.is_none()
        && r.attachment_key.is_none()
        && r.url.is_none()
        && r.research_hash.is_none()
    {
        return Err(ZoteroMcpError::InvalidInput(
            "open_paper requires hit_id, doi, arxiv_id, isbn, item_key, paper_id, attachment_key, or url."
                .into(),
        ));
    }
    Ok(r)
}

fn normalize_open_url(raw: &str) -> Result<String> {
    let parsed = url::Url::parse(raw.trim()).map_err(|_| {
        ZoteroMcpError::InvalidInput(format!(
            "open_paper URL must be an absolute HTTP(S) URL, got '{raw}'"
        ))
    })?;
    if !matches!(parsed.scheme(), "http" | "https") {
        return Err(ZoteroMcpError::InvalidInput(format!(
            "open_paper URL must use HTTP(S), got '{}': {raw}",
            parsed.scheme()
        )));
    }
    Ok(parsed.to_string())
}

fn resolved_open_output(req: &OpenPaperRequest, resolved: &OpenResolved) -> serde_json::Value {
    let mut output = serde_json::Map::new();
    insert_optional_json_string(&mut output, "hit_id", req.hit_id.as_deref());
    insert_optional_json_string(&mut output, "doi", resolved.doi.as_deref());
    insert_optional_json_string(&mut output, "arxiv_id", resolved.arxiv_id.as_deref());
    insert_optional_json_string(&mut output, "isbn", resolved.isbn.as_deref());
    if let Some(ch) = resolved.chapter {
        output.insert("chapter".into(), serde_json::json!(ch));
    }
    insert_optional_json_string(&mut output, "item_key", resolved.item_key.as_deref());
    insert_optional_json_string(&mut output, "paper_id", resolved.paper_id.as_deref());
    insert_optional_json_string(
        &mut output,
        "attachment_key",
        resolved.attachment_key.as_deref(),
    );
    insert_optional_json_string(&mut output, "url", resolved.url.as_deref());
    insert_optional_json_string(
        &mut output,
        "research_hash",
        resolved.research_hash.as_deref(),
    );
    serde_json::Value::Object(output)
}

fn insert_optional_json_string(
    output: &mut serde_json::Map<String, serde_json::Value>,
    key: &str,
    value: Option<&str>,
) {
    if let Some(value) = value {
        output.insert(
            key.to_string(),
            serde_json::Value::String(value.to_string()),
        );
    }
}

fn paper_hit_from_resolved(resolved: &OpenResolved) -> PaperHit {
    let arxiv = resolved.arxiv_id.clone();
    let doi = resolved.doi.clone();
    let isbn = resolved.isbn.clone();
    let (url, pdf_url, oa_pdf_url) = if let Some(ref a) = arxiv {
        (
            Some(format!("https://arxiv.org/abs/{a}")),
            Some(format!("https://arxiv.org/pdf/{a}")),
            Some(format!("https://arxiv.org/pdf/{a}")),
        )
    } else if let Some(ref d) = doi {
        (Some(format!("https://doi.org/{d}")), None, None)
    } else if let Some(ref i) = isbn {
        (
            Some(format!("https://openlibrary.org/isbn/{i}")),
            None,
            None,
        )
    } else if let Some(url) = resolved.url.clone() {
        (Some(url.clone()), Some(url.clone()), Some(url))
    } else {
        (None, None, None)
    };
    let title = arxiv
        .clone()
        .or_else(|| doi.clone())
        .or_else(|| isbn.clone())
        .or_else(|| resolved.url.clone())
        .unwrap_or_else(|| "open_paper".into());
    let source = if arxiv.is_some() {
        PaperSource::Arxiv
    } else if isbn.is_some() {
        PaperSource::OpenLibrary
    } else {
        PaperSource::Crossref
    };
    let mut hit = PaperHit::new(
        source,
        title,
        Vec::new(),
        None,
        doi,
        arxiv,
        None,
        None,
        url,
        pdf_url,
        oa_pdf_url,
        None,
        None,
    );
    if isbn.is_some() {
        hit.work_type = Some(crate::models::WorkType::Book);
        hit.isbn = isbn;
    }
    if let Some(pid) = resolved.paper_id.clone() {
        hit.cache = Some(CachedPaperSummary {
            paper_id: pid,
            cached: true,
            has_full_text: false,
            yams_indexed: false,
        });
    }
    hit
}

fn validated_fulltext_limit(max_chars: Option<usize>) -> Result<usize> {
    match max_chars.unwrap_or(DEFAULT_FULLTEXT_MAX_CHARS) {
        limit @ 1..=32_000 => Ok(limit),
        _ => Err(ZoteroMcpError::InvalidInput(
            "max_chars must be between 1 and 32000; omit it to use the default of 8000.".into(),
        )),
    }
}

fn paginate_fulltext(
    fulltext: &FulltextContent,
    max_chars: usize,
    offset: usize,
) -> Result<FulltextPage> {
    let source = fulltext.content.as_str();
    let start = offset.min(source.len());
    if !source.is_char_boundary(start) {
        return Err(ZoteroMcpError::InvalidInput(
            "offset must be on a UTF-8 character boundary; use next_offset from the previous page."
                .into(),
        ));
    }
    let remaining = &source[start..];
    let end = remaining
        .char_indices()
        .nth(max_chars)
        .map_or(source.len(), |(index, _)| start + index);
    let content = source[start..end].to_string();
    let returned_chars = content.chars().count();
    let total = fulltext
        .total_chars
        .and_then(|chars| usize::try_from(chars).ok())
        .unwrap_or_else(|| source.chars().count());
    let mut page = fulltext.clone();
    page.content = content;
    page.indexed_chars = u32::try_from(returned_chars).ok();
    page.total_chars = u32::try_from(total).ok();
    Ok(FulltextPage {
        fulltext: page,
        offset: (start > 0).then_some(start),
        next_offset: (end < source.len()).then_some(end),
    })
}

fn merge_prefer_cached(hits: &mut Vec<PaperHit>, cache_start: usize) {
    if cache_start >= hits.len() {
        return;
    }
    let cached: Vec<PaperHit> = hits.drain(cache_start..).collect();
    for mut cache_hit in cached {
        match collision_index(hits, &cache_hit) {
            Some(idx) => {
                crate::external::merge_hit_metadata(&mut cache_hit, hits[idx].clone());
                hits[idx] = cache_hit;
            }
            None => hits.push(cache_hit),
        }
    }
}

fn collision_index(externals: &[PaperHit], cache_hit: &PaperHit) -> Option<usize> {
    externals
        .iter()
        .position(|ext| crate::external::compatible_identity(ext, cache_hit))
}

fn cached_paper_structure(paper: &CachedPaperDetail, fulltext: &FulltextContent) -> PaperStructure {
    let sections = crate::paper::fallback::build_sections(None, &fulltext.content);
    PaperStructure {
        item_key: paper.paper_id.clone(),
        attachment_key: Some(paper.paper_id.clone()),
        metadata: crate::models::PaperMetadata {
            title: Some(paper.title.clone()),
            authors: paper.authors.clone(),
            abstract_note: None,
            doi: paper.doi.clone(),
            year: paper.year.clone(),
        },
        sections,
        references: Vec::new(),
        figures: Vec::new(),
        source: crate::models::PaperStructureSource::PaperseedFulltext,
    }
}

fn title_from_open_content(content: &str) -> Option<String> {
    if let Some(after) = content.split("\\title{").nth(1)
        && let Some(title) = after.split('}').next()
    {
        let title = title.split_whitespace().collect::<Vec<_>>().join(" ");
        if !title.is_empty() {
            return Some(title);
        }
    }
    content.lines().find_map(|line| {
        let title = line.trim().strip_prefix("# ")?.trim();
        (!title.is_empty()).then(|| title.to_string())
    })
}

fn missing_cached_paper(id: &str) -> ZoteroMcpError {
    ZoteroMcpError::InvalidInput(format!(
        "Cached paper '{id}' is missing or unreadable. Try search_papers {{ query, cache: \"only\" }} and open a returned paperseed hit_id."
    ))
}

fn bound_open_metadata(metadata: &mut serde_json::Value, max_chars: usize) -> serde_json::Value {
    let mut identity = serde_json::Map::new();
    if let Some(map) = metadata.as_object_mut() {
        for key in [
            "key",
            "doi",
            "paper_id",
            "arxiv_id",
            "research_hash",
            "ids",
            "notices",
            "openalex_only_retracted",
            "notices_checked",
            "notices_failed",
        ] {
            if let Some(value) = map.remove(key) {
                identity.insert(key.into(), value);
            }
        }
    }
    let total_chars = json_string_chars(metadata);
    let mut remaining = max_chars;
    let mut nodes = max_chars.saturating_add(64).min(1024);
    let mut omitted = Vec::new();
    bound_json_strings(
        metadata,
        &mut remaining,
        &mut nodes,
        "metadata",
        &mut omitted,
    );
    if let Some(map) = metadata.as_object_mut() {
        map.extend(identity);
    }
    serde_json::json!({
        "truncated": !omitted.is_empty(),
        "total_chars": total_chars,
        "returned_chars": max_chars - remaining,
        "omitted_fields": omitted,
        "recovery": "Increase max_chars (up to 32000) or use resolved identifiers for a targeted metadata lookup. Identity fields are outside the content character budget.",
    })
}

fn fulltext_page_info(page: &FulltextPage) -> serde_json::Value {
    serde_json::json!({
        "offset": page.offset.unwrap_or(0),
        "next_offset": page.next_offset,
        "total_chars": page.fulltext.total_chars,
        "returned_chars": page.fulltext.content.chars().count(),
        "truncated": page.next_offset.is_some() || page.offset.unwrap_or(0) > 0,
    })
}

fn open_content_provenance(resolved: &OpenResolved) -> serde_json::Value {
    let retrieval = match resolved.content_origin {
        Some("research_fulltext") => "yams",
        Some("paperseed_fulltext") => "paperseed_cache",
        Some("zotero_fulltext" | "zotero_pdf_text") => "zotero_backend",
        Some("direct_pdf_text") => "http_pdf_download",
        _ => "unknown",
    };
    serde_json::json!({"origin": resolved.content_origin.unwrap_or("unknown"), "retrieval": retrieval})
}

fn bounded_structure_output(
    structure: &PaperStructure,
    selector: Option<&str>,
    max_chars: usize,
    offset: usize,
) -> Result<(serde_json::Value, serde_json::Value)> {
    // Bound recursion before serde or selector cloning touches recursive sections.
    let mut stack: Vec<_> = structure.sections.iter().map(|s| (s, 0usize)).collect();
    let mut section_count = 0usize;
    while let Some((section, depth)) = stack.pop() {
        section_count = section_count.saturating_add(1);
        if depth >= 48 || section_count > 100_000 {
            return Err(ZoteroMcpError::InvalidInput(
                "Paper structure exceeds safe nesting/section limits. Try open_paper { hit_id, want: [\"fulltext\"] } with max_chars and offset.".into(),
            ));
        }
        stack.extend(section.subsections.iter().map(|s| (s, depth + 1)));
    }
    let mut value = if let Some(selector) = selector {
        paper::query(structure, selector)?
    } else {
        serde_json::to_value(structure)?
    };
    if let Some(text) = value.as_str() {
        let fulltext = FulltextContent {
            item_key: structure.item_key.clone(),
            content: text.to_string(),
            indexed_pages: None,
            total_pages: None,
            indexed_chars: None,
            total_chars: None,
        };
        let page = paginate_fulltext(&fulltext, max_chars, offset)?;
        let mut info = fulltext_page_info(&page);
        info["selector"] = serde_json::json!(selector);
        return Ok((serde_json::json!(page.fulltext.content), info));
    }
    if offset != 0 {
        return Err(ZoteroMcpError::InvalidInput(
            "Structure offset requires a string selector, e.g. sections[0].text; use its structure_page.next_offset.".into(),
        ));
    }
    let mut omitted = Vec::new();
    let outline =
        selector.is_none() || selector.is_some_and(|s| s.trim().is_empty() || s.trim() == ".");
    let mut identity = serde_json::Map::new();
    let mut source_kind = None;
    if outline && let Some(map) = value.as_object_mut() {
        for key in ["item_key", "attachment_key"] {
            if let Some(v) = map.remove(key) {
                identity.insert(key.into(), v);
            }
        }
        source_kind = map
            .get_mut("source")
            .and_then(serde_json::Value::as_object_mut)
            .and_then(|source| source.remove("kind"));
    }
    let total_chars = json_string_chars(&value);
    if outline && let Some(map) = value.as_object_mut() {
        for key in ["references", "figures"] {
            if map.remove(key).is_some() {
                omitted.push(key.to_string());
            }
        }
        if let Some(metadata) = map
            .get_mut("metadata")
            .and_then(serde_json::Value::as_object_mut)
            && metadata.remove("abstract").is_some()
        {
            omitted.push("metadata.abstract".into());
        }
        if let Some(sections) = map.get_mut("sections") {
            outline_section_text(sections, "sections", &mut omitted);
        }
    }
    let mut remaining = max_chars;
    let mut nodes = max_chars.saturating_add(64).min(1024);
    bound_json_strings(&mut value, &mut remaining, &mut nodes, "", &mut omitted);
    let returned_chars = max_chars - remaining;
    if let Some(map) = value.as_object_mut() {
        map.extend(identity);
        if let Some(kind) = source_kind {
            let source = map.entry("source").or_insert_with(|| serde_json::json!({}));
            if !source.is_object() {
                *source = serde_json::json!({});
            }
            source["kind"] = kind;
        }
    }
    let page = serde_json::json!({
        "mode": if outline { "outline" } else { "selection" },
        "truncated": !omitted.is_empty(),
        "total_chars": total_chars,
        "returned_chars": returned_chars,
        "offset": 0,
        "next_offset": null,
        "section_count": section_count,
        "reference_count": structure.references.len(),
        "figure_count": structure.figures.len(),
        "omitted_fields": omitted,
        "available_selectors": available_structure_selectors(structure),
        "recovery": "Select a field using selector with want: [structure]. String selections support max_chars and UTF-8 offset paging. Counts refer to the complete structure; omitted_fields lists up to 16 examples. Identity and source are envelope metadata, outside the content character budget.",
    });
    Ok((value, page))
}

fn available_structure_selectors(structure: &PaperStructure) -> Vec<String> {
    let mut selectors = Vec::new();
    if structure.metadata.title.is_some() {
        selectors.push("metadata.title".into());
    }
    if structure.metadata.abstract_note.is_some() {
        selectors.push("metadata.abstract".into());
    }
    for index in 0..structure.sections.len().min(6) {
        selectors.push(format!("sections[{index}].text"));
    }
    if structure.sections.len() > 6 {
        selectors.push(format!("sections[{}].text", structure.sections.len() - 1));
    }
    if !structure.references.is_empty() {
        selectors.push("references[0]".into());
    }
    if !structure.figures.is_empty() {
        selectors.push("figures[0]".into());
    }
    selectors
}

fn json_string_chars(value: &serde_json::Value) -> usize {
    let mut stack = vec![value];
    let mut chars = 0usize;
    while let Some(value) = stack.pop() {
        match value {
            serde_json::Value::String(s) => chars = chars.saturating_add(s.chars().count()),
            serde_json::Value::Array(a) => stack.extend(a),
            serde_json::Value::Object(o) => stack.extend(o.values()),
            _ => {}
        }
    }
    chars
}

fn record_omission(omitted: &mut Vec<String>, path: &str) {
    if omitted.len() < 16 {
        omitted.push(path.to_string());
    }
}

fn outline_section_text(value: &mut serde_json::Value, path: &str, omitted: &mut Vec<String>) {
    if let Some(sections) = value.as_array_mut() {
        for (index, section) in sections.iter_mut().enumerate() {
            let path = format!("{path}[{index}]");
            if let Some(text) = section
                .get("text")
                .and_then(serde_json::Value::as_str)
                .map(str::to_string)
            {
                let count = text.chars().count();
                section["text_chars"] = serde_json::json!(count);
                if count > 80 {
                    section["text"] = serde_json::json!(text.chars().take(80).collect::<String>());
                    record_omission(omitted, &format!("{path}.text"));
                }
            }
            if let Some(children) = section.get_mut("subsections") {
                outline_section_text(children, &format!("{path}.subsections"), omitted);
            }
        }
    }
}

fn bound_json_strings(
    value: &mut serde_json::Value,
    remaining: &mut usize,
    nodes: &mut usize,
    path: &str,
    omitted: &mut Vec<String>,
) {
    if *nodes == 0 {
        *value = serde_json::Value::Null;
        record_omission(omitted, path);
        return;
    }
    *nodes -= 1;
    match value {
        serde_json::Value::String(s) => {
            let count = s.chars().count();
            if count > *remaining {
                *s = s.chars().take(*remaining).collect();
                record_omission(omitted, path);
            }
            *remaining = remaining.saturating_sub(count);
        }
        serde_json::Value::Array(a) => {
            let mut returned = 0;
            for (index, child) in a.iter_mut().enumerate() {
                if *nodes == 0 {
                    record_omission(omitted, &format!("{path}[{index}..]"));
                    break;
                }
                bound_json_strings(
                    child,
                    remaining,
                    nodes,
                    &format!("{path}[{index}]"),
                    omitted,
                );
                returned += 1;
            }
            a.truncate(returned);
        }
        serde_json::Value::Object(o) => {
            for (key, child) in o {
                let child_path = if path.is_empty() {
                    key.clone()
                } else {
                    format!("{path}.{key}")
                };
                bound_json_strings(child, remaining, nodes, &child_path, omitted);
            }
        }
        _ => {}
    }
}

fn titles_match(a: &str, b: &str) -> bool {
    normalize_search_text(a) == normalize_search_text(b)
}

fn should_surface_cached_hit(query: &str, hit: &PaperHit) -> bool {
    const MIN_SINGLE_TERM_CACHE_BM25_SCORE: f32 = 6.0;
    if query_id_matches_hit(query, hit) {
        return true;
    }

    let terms = meaningful_query_terms(query);
    if terms.is_empty() {
        return false;
    }

    let title = normalize_search_text(&hit.title);
    let evidence = normalize_search_text(&cache_evidence_text(hit));
    let phrase = normalize_search_text(query);
    if terms.len() >= 2 && phrase.is_empty().not() && evidence.contains(&phrase) {
        return true;
    }

    let title_matches = terms
        .iter()
        .filter(|term| contains_normalized_token(&title, term))
        .count();
    let evidence_matches = terms
        .iter()
        .filter(|term| contains_normalized_token(&evidence, term))
        .count();

    if terms.len() == 1 {
        return title_matches == 1
            || (evidence_matches == 1 && cache_score(hit) >= MIN_SINGLE_TERM_CACHE_BM25_SCORE);
    }

    evidence_matches >= 2 || (title_matches >= 1 && evidence_matches >= 1)
}

fn query_id_matches_hit(query: &str, hit: &PaperHit) -> bool {
    if let Some(query_doi) = normalize_doi(query)
        && hit.doi.as_deref().and_then(normalize_doi).as_deref() == Some(query_doi.as_str())
    {
        return true;
    }
    if let Some(query_arxiv) = normalize_arxiv_id(query) {
        let hit_arxiv = hit
            .arxiv_id
            .as_deref()
            .and_then(normalize_arxiv_id)
            .or_else(|| hit.url.as_deref().and_then(normalize_arxiv_id))
            .or_else(|| hit.oa_pdf_url.as_deref().and_then(normalize_arxiv_id));
        if hit_arxiv.as_deref() == Some(query_arxiv.as_str()) {
            return true;
        }
    }
    false
}

fn cache_evidence_text(hit: &PaperHit) -> String {
    let mut parts = Vec::new();
    parts.push(hit.title.as_str());
    parts.extend(hit.authors.iter().map(String::as_str));
    if let Some(year) = hit.year.as_deref() {
        parts.push(year);
    }
    if let Some(doi) = hit.doi.as_deref() {
        parts.push(doi);
    }
    if let Some(abstract_note) = hit.abstract_note.as_deref() {
        parts.push(abstract_note);
    }
    if let Some(venue) = hit.venue.as_deref() {
        parts.push(venue);
    }
    if let Some(url) = hit.url.as_deref() {
        parts.push(url);
    }
    parts.join(" ")
}

fn meaningful_query_terms(query: &str) -> Vec<String> {
    let mut terms = Vec::new();
    for term in normalize_search_text(query).split_whitespace() {
        if term.len() < 3 || is_weak_cache_query_term(term) {
            continue;
        }
        if terms.iter().any(|existing| existing == term).not() {
            terms.push(term.to_string());
        }
    }
    terms
}

fn is_weak_cache_query_term(term: &str) -> bool {
    const WEAK_TERMS: &str = "|about|above|after|again|against|also|and|any|are|because|been|before|being|between|both|but|can|could|did|does|doing|for|from|had|has|have|her|here|hers|him|his|how|into|its|itself|just|literature|more|most|new|nor|not|now|off|only|our|ours|out|over|own|paper|papers|research|same|she|should|show|some|such|than|that|the|their|them|then|there|these|they|this|those|through|topic|under|until|use|used|using|very|was|were|what|when|where|which|while|who|why|with|would|your|";
    WEAK_TERMS.contains(&format!("|{term}|"))
}

fn contains_normalized_token(text: &str, token: &str) -> bool {
    text.split_whitespace().any(|part| part == token)
}

fn cache_score(hit: &PaperHit) -> f32 {
    hit.relevance_score
        .filter(|s| s.is_finite() && *s > 0.0)
        .unwrap_or(0.0)
}

fn rank_search_hits(query: &str, hits: &mut [PaperHit]) {
    use std::cmp::Reverse;

    let query_title = normalize_search_text(query);
    let query_tokens = expanded_ranking_terms(query);
    let query_doi = normalize_doi(query);
    let query_arxiv = normalize_arxiv_id(query);

    // Nothing to rank against: query was empty, punctuation-only, or
    // non-Latin enough that normalize_search_text dropped everything and
    // neither DOI nor arXiv shape was detected. Leave merge order intact.
    if query_title.is_empty() && query_doi.is_none() && query_arxiv.is_none() {
        return;
    }

    hits.sort_by_cached_key(|hit| {
        Reverse(search_rank(
            &query_title,
            &query_tokens,
            query_doi.as_deref(),
            query_arxiv.as_deref(),
            hit,
        ))
    });
}

fn search_rank(
    query_title: &str,
    query_tokens: &[String],
    query_doi: Option<&str>,
    query_arxiv: Option<&str>,
    hit: &PaperHit,
) -> (u8, u8, u8, u16, usize, u16, u32, u32, u8) {
    let normalized_title = normalize_search_text(&hit.title);
    let title_tokens: Vec<&str> = normalized_title.split_whitespace().collect();

    let doi_match = query_doi
        .zip(hit.doi.as_deref().and_then(normalize_doi))
        .map(|(query, doi)| query == doi)
        .unwrap_or(false);
    let arxiv_match = query_arxiv
        .zip(hit.arxiv_id.as_deref().and_then(normalize_arxiv_id))
        .map(|(query, arxiv)| query == arxiv)
        .unwrap_or(false);

    let exact_title = !query_title.is_empty() && query_title == normalized_title;
    let exact_phrase =
        exact_title.not() && query_title.is_empty().not() && normalized_title.contains(query_title);
    let token_matches = query_tokens
        .iter()
        .filter(|token| {
            title_tokens
                .iter()
                .any(|title_token| title_token == &token.as_str())
        })
        .count();
    let all_tokens_present = !query_tokens.is_empty() && token_matches == query_tokens.len();
    let token_coverage = if query_tokens.is_empty() {
        0
    } else {
        ((token_matches * 1_000) / query_tokens.len()).min(u16::MAX as usize) as u16
    };

    let title_strength = if exact_title {
        4
    } else if exact_phrase {
        3
    } else if all_tokens_present {
        2
    } else if token_matches > 0 {
        1
    } else {
        0
    };

    let extra_tokens = title_tokens.len().saturating_sub(query_tokens.len());
    let tightness = if title_strength >= 3 {
        u16::MAX.saturating_sub(extra_tokens.min(u16::MAX as usize) as u16)
    } else {
        0
    };

    // Cache hits carry a BM25F score from paperseed-index; surface it as an
    // advisory tiebreaker. Scale + round so the f32 score participates in the
    // Ord tuple. External hits (no cache score) contribute 0 here, which is
    // intentional — citation_count and source_bias still decide their order.
    let relevance_score = hit
        .relevance_score
        .filter(|s| s.is_finite() && *s > 0.0)
        .map(|s| (s * 1000.0).round().clamp(0.0, u32::MAX as f32) as u32)
        .unwrap_or(0);

    (
        doi_match as u8,
        arxiv_match as u8,
        title_strength,
        token_coverage,
        token_matches,
        tightness,
        hit.citation_count.unwrap_or(0),
        relevance_score,
        source_rank_bias(hit.source),
    )
}

fn expanded_ranking_terms(query: &str) -> Vec<String> {
    meaningful_query_terms(&expand_agent_search_query(query))
}

fn expand_agent_search_query(query: &str) -> String {
    let normalized = normalize_search_text(query);
    if !normalized.split_whitespace().any(|term| term == "gnn") {
        return query.trim().to_string();
    }

    let mut terms = meaningful_query_terms(&normalized);
    if terms.iter().any(|term| term == "gnn") {
        terms.retain(|term| term != "gnn");
        for expanded in ["graph", "neural", "network"] {
            if !terms.iter().any(|term| term == expanded) {
                terms.push(expanded.to_string());
            }
        }
    }
    if terms
        .iter()
        .any(|term| matches!(term.as_str(), "drive" | "drives" | "driver" | "drivers"))
        && !terms.iter().any(|term| term == "component")
    {
        terms.push("component".into());
    }
    terms.join(" ")
}

fn crossref_work_to_hit(work: CrossrefWork) -> PaperHit {
    PaperHit::new(
        PaperSource::Crossref,
        work.title.unwrap_or_else(|| work.doi.clone()),
        work.authors,
        work.year,
        Some(work.doi),
        None,
        None,
        work.abstract_note,
        work.url,
        None,
        work.oa_pdf_url,
        work.journal,
        None,
    )
}

fn normalize_search_text(raw: &str) -> String {
    raw.trim()
        .to_lowercase()
        .chars()
        .filter(|c| c.is_alphanumeric() || c.is_whitespace())
        .collect::<String>()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

fn normalize_doi(raw: &str) -> Option<String> {
    crate::hit_enrich::normalize_doi_str(raw)
}

fn normalize_arxiv_id(raw: &str) -> Option<String> {
    crate::hit_enrich::normalize_arxiv_str(raw)
}

fn source_rank_bias(source: crate::models::PaperSource) -> u8 {
    match source {
        crate::models::PaperSource::Research => 12,
        crate::models::PaperSource::Arxiv => 11,
        crate::models::PaperSource::SemanticScholar => 10,
        crate::models::PaperSource::OpenAlex => 9,
        crate::models::PaperSource::Crossref => 8,
        crate::models::PaperSource::OpenReview => 7,
        crate::models::PaperSource::Dblp => 6,
        crate::models::PaperSource::Pubmed => 5,
        crate::models::PaperSource::EuropePmc => 4,
        crate::models::PaperSource::Core => 3,
        crate::models::PaperSource::HuggingFace => 2,
        crate::models::PaperSource::Ads => 1,
        crate::models::PaperSource::Paperseed => 1,
        crate::models::PaperSource::OpenLibrary => 5,
        crate::models::PaperSource::ScholarApi => 0,
    }
}

/// Run CPU-bound or blocking work on tokio's blocking pool inside a
/// `blocking` span. A panic in `work` (e.g. a malformed PDF tripping the
/// parser) is returned as `Err` instead of unwinding into the caller.
async fn run_blocking<T, F>(stage: &'static str, work: F) -> std::result::Result<T, ()>
where
    T: Send + 'static,
    F: FnOnce() -> T + Send + 'static,
{
    let span = tracing::debug_span!("blocking", stage);
    tokio::task::spawn_blocking(move || span.in_scope(work))
        .await
        .map_err(|error| {
            tracing::warn!(stage, %error, "blocking task failed");
        })
}

fn research_paper_to_hit(hit: crate::paperseed_api::ResearchPaperHit) -> PaperHit {
    let is_pdf = hit.path.extension().and_then(|ext| ext.to_str()) == Some("pdf");
    let mut paper = PaperHit::new(
        PaperSource::Research,
        hit.title,
        Vec::new(),
        None,
        None,
        None,
        None,
        Some(hit.snippet),
        None,
        None,
        None,
        Some("Local research workspace".into()),
        None,
    );
    paper.hit_id = Some(format!("research:{}", hit.hash));
    paper.relevance_score = Some(hit.score);
    paper.access = Some(crate::models::AccessInfo {
        pdf: is_pdf,
        cached: true,
        full_text: hit.content_available,
        content_state: Some(if hit.content_available {
            ContentState::Ready
        } else {
            ContentState::Stale
        }),
    });
    paper
}

fn summarize_validation_report(report: &ValidationReport) -> String {
    report
        .issues
        .iter()
        .map(|issue| format!("{}: {}", issue.field, issue.message))
        .collect::<Vec<_>>()
        .join("; ")
}

async fn mirror_open_access_hit(api: &PaperseedApi, hit: &PaperHit) -> Result<()> {
    // Prefer the hit's own OA url; otherwise resolve one from its DOI.
    let (url, license) = match hit.oa_pdf_url.clone() {
        Some(url) => (url, paperseed::models::License::Unknown),
        None => match resolve_oa_pdf_url(api, hit).await {
            Some(resolved) => resolved,
            None => return Ok(()),
        },
    };
    let license = paperseed::policy::license_slug(license).to_string();
    let url = url.as_str();
    let incoming = api.paths().root.join("incoming");
    std::fs::create_dir_all(&incoming).map_err(|e| {
        ZoteroMcpError::Config(format!("Failed to create Paperseed incoming dir: {e}"))
    })?;
    let file = incoming.join(format!("{}.pdf", paperseed_safe_name(hit)));
    // Download through Paperbridge and finish the Paperseed + YAMS ingest in
    // one path. Returning after a separate YAMS queue accepted the URL left no
    // Paperseed identity or verified yams_hash for later open calls.
    let bytes = reqwest::Client::builder()
        .timeout(std::time::Duration::from_secs(10))
        .build()?
        .get(url)
        .send()
        .await?
        .bytes()
        .await?;
    std::fs::write(&file, bytes).map_err(|e| {
        ZoteroMcpError::Config(format!("Failed to write Paperseed OA cache file: {e}"))
    })?;
    api.ingest_with_metadata(
        &file,
        paperseed::sources::PaperbridgeMetadata {
            title: Some(hit.title.clone()),
            doi: hit.doi.clone(),
            arxiv_id: hit.arxiv_id.clone(),
            isbn: hit.isbn.clone(),
            work_type: hit.work_type.map(|w| w.as_str().to_string()),
            authors: hit.authors.clone(),
            year: hit.year.as_deref().and_then(parse_year),
            venue: hit.venue.clone(),
            abstract_note: hit.abstract_note.clone(),
            license: Some(license.clone()),
            source_url: hit.url.clone().or_else(|| Some(url.to_string())),
        },
        Some(license),
    )?;
    Ok(())
}

/// Resolve a hit's DOI to an open-access PDF URL and license via Unpaywall → OpenAlex.
/// Returns `None` when the hit has no DOI or no open PDF could be found.
async fn resolve_oa_pdf_url(
    api: &PaperseedApi,
    hit: &PaperHit,
) -> Option<(String, paperseed::models::License)> {
    let doi = hit.doi.as_deref()?;
    match api.resolve_open_doi(doi, None).await {
        Ok(resolved) => resolved_mirror_location(resolved),
        Err(error) => {
            debug!("paperseed OA resolve skipped '{}': {}", hit.title, error);
            None
        }
    }
}

fn resolved_mirror_location(
    resolved: paperseed::resolver::ResolvedOpenPaper,
) -> Option<(String, paperseed::models::License)> {
    resolved.open_pdf_url.map(|url| (url, resolved.license))
}

fn paperseed_safe_name(hit: &PaperHit) -> String {
    let raw = hit
        .doi
        .as_deref()
        .or(hit.arxiv_id.as_deref())
        .unwrap_or(&hit.title);
    raw.chars()
        .map(|c| if c.is_ascii_alphanumeric() { c } else { '_' })
        .collect()
}

fn parse_year(raw: &str) -> Option<u16> {
    raw.split(|c: char| !c.is_ascii_digit())
        .find(|part| part.len() == 4)
        .and_then(|year| year.parse::<u16>().ok())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::backend::{BackendCapabilities, BackendMode, LibraryBackend};
    use crate::models::{ListCollectionsQuery, PaperSource, SearchItemsQuery};

    struct StubLocalReadOnlyBackend;

    #[async_trait::async_trait]
    impl LibraryBackend for StubLocalReadOnlyBackend {
        fn mode(&self) -> BackendMode {
            BackendMode::Local
        }

        fn capabilities(&self) -> BackendCapabilities {
            BackendCapabilities::read_only_local()
        }

        async fn search_items(&self, _query: SearchItemsQuery) -> Result<Vec<ItemSummary>> {
            Ok(vec![])
        }

        async fn list_collections(
            &self,
            _query: ListCollectionsQuery,
        ) -> Result<Vec<CollectionSummary>> {
            Ok(vec![])
        }

        async fn get_item(&self, _key: &str) -> Result<ItemDetail> {
            Err(ZoteroMcpError::InvalidInput("unused".to_string()))
        }

        async fn get_item_fulltext(&self, _key: &str) -> Result<FulltextContent> {
            Err(ZoteroMcpError::InvalidInput("unused".to_string()))
        }

        async fn get_pdf_text(&self, attachment_key: &str) -> Result<FulltextContent> {
            if attachment_key == "READ_CONTRACT_ATTACHMENT" {
                return Ok(FulltextContent {
                    item_key: attachment_key.into(),
                    content: "Indexed Zotero fulltext".into(),
                    indexed_pages: None,
                    total_pages: None,
                    indexed_chars: None,
                    total_chars: None,
                });
            }
            Err(ZoteroMcpError::InvalidInput("unused".to_string()))
        }

        async fn get_attachment_bytes(&self, _attachment_key: &str) -> Result<Vec<u8>> {
            Err(ZoteroMcpError::InvalidInput("unused".to_string()))
        }

        async fn create_collection(
            &self,
            _req: CollectionWriteRequest,
        ) -> Result<CollectionSummary> {
            panic!("backend create_collection should not be reached when write is unsupported")
        }

        async fn update_collection(
            &self,
            _req: CollectionUpdateRequest,
        ) -> Result<CollectionSummary> {
            panic!("backend update_collection should not be reached when write is unsupported")
        }

        async fn delete_collection(&self, _req: DeleteCollectionRequest) -> Result<()> {
            panic!("backend delete_collection should not be reached when write is unsupported")
        }

        async fn create_item(&self, _req: ItemWriteRequest) -> Result<ItemDetail> {
            panic!("backend create_item should not be reached when write is unsupported")
        }

        async fn update_item(&self, _req: ItemUpdateRequest) -> Result<ItemDetail> {
            panic!("backend update_item should not be reached when write is unsupported")
        }

        async fn delete_item(&self, _req: DeleteItemRequest) -> Result<()> {
            panic!("backend delete_item should not be reached when write is unsupported")
        }
    }

    #[tokio::test]
    async fn mirror_open_access_hit_downloads_into_paperseed_corpus() {
        let server = wiremock::MockServer::start().await;
        let fixture = std::fs::read(
            std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("crates/paperseed/tests/fixtures/arxiv_1408_5939_planar_subgraphs.pdf"),
        )
        .unwrap();
        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/paper.pdf"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_bytes(fixture))
            .mount(&server)
            .await;

        let dir = tempfile::tempdir().unwrap();
        let api = PaperseedApi::new(dir.path().join("corpus"), None);
        let hit = PaperHit {
            hit_id: None,
            truncation: None,
            source: PaperSource::OpenAlex,
            title: "Open Paper".to_string(),
            authors: vec!["Ada Lovelace".to_string()],
            year: Some("2024".to_string()),
            doi: Some("10.5555/open".to_string()),
            arxiv_id: None,
            pmid: None,
            abstract_note: None,
            url: Some("https://example.org/open".to_string()),
            pdf_url: None,
            oa_pdf_url: Some(format!("{}/paper.pdf", server.uri())),
            venue: Some("Open Venue".to_string()),
            citation_count: None,
            cache: None,
            relevance_score: None,
            ids: None,
            match_info: None,
            access: None,
            work_type: None,
            isbn: None,
            next: Vec::new(),
        };

        mirror_open_access_hit(&api, &hit).await.unwrap();
        let db = api.corpus_status().unwrap();
        assert_eq!(db.papers.len(), 1);
        assert_eq!(db.papers[0].paper.metadata.title, "Open Paper");
        assert_eq!(
            db.papers[0].paper.metadata.doi.as_deref(),
            Some("10.5555/open")
        );
    }

    #[tokio::test]
    async fn compact_search_mirroring_preserves_complete_citation_metadata() {
        use crate::external::{ArxivClient, HuggingFaceClient, SemanticScholarClient};
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};
        let server = MockServer::start().await;
        let title = "Complete citation title ".repeat(20);
        let author = "Long author name ".repeat(10);
        let fixture = std::fs::read(
            std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("crates/paperseed/tests/fixtures/arxiv_1408_5939_planar_subgraphs.pdf"),
        )
        .unwrap();
        Mock::given(method("GET"))
            .and(path("/paper.pdf"))
            .respond_with(ResponseTemplate::new(200).set_body_bytes(fixture))
            .mount(&server)
            .await;
        let feed = format!(
            "<feed xmlns='http://www.w3.org/2005/Atom'><entry><id>http://arxiv.org/abs/1408.5939</id><title>{title}</title><author><name>{author}</name></author><summary>Complete abstract</summary><published>2014-08-25T00:00:00Z</published><link href='{}/paper.pdf' title='pdf' type='application/pdf'/></entry></feed>",
            server.uri()
        );
        Mock::given(method("GET"))
            .and(path("/"))
            .respond_with(ResponseTemplate::new(200).set_body_string(feed))
            .mount(&server)
            .await;
        let base = server.uri();
        let search = PaperSearch::with_clients(
            ArxivClient::new(Some(&base)),
            HuggingFaceClient::new(Some(&base), None),
            SemanticScholarClient::new(Some(&base), None),
            CrossrefClient::new(Some(&base)),
        );
        let dir = tempfile::tempdir().unwrap();
        let service =
            PaperbridgeService::with_paper_search(Arc::new(StubLocalReadOnlyBackend), search)
                .with_paperseed(PaperseedMirrorConfig {
                    corpus_root: Some(dir.path().join("corpus").display().to_string()),
                    unpaywall_email: None,
                    auto_download: true,
                    yams_enabled: false,
                });
        let mut opts = SearchOptions::new("Complete citation");
        opts.sources = Some(vec![PaperSource::Arxiv]);
        let result = service.search_papers(opts).await.unwrap();
        assert_eq!(result.hits.len(), 1);
        assert!(
            result.hits[0]
                .truncation
                .as_ref()
                .is_some_and(|t| t.title && t.authors)
        );
        // The production mirror is deliberately detached; wait only for this local fixture.
        let paper = tokio::time::timeout(std::time::Duration::from_secs(10), async {
            loop {
                let db = service.paperseed.as_ref().unwrap().corpus_status().unwrap();
                if let Some(paper) = db.papers.into_iter().next() {
                    break paper;
                }
                tokio::time::sleep(std::time::Duration::from_millis(10)).await;
            }
        })
        .await
        .expect("local mirror completed");
        assert_eq!(paper.paper.metadata.title, title.trim());
        assert_eq!(paper.paper.metadata.authors, vec![author.trim()]);
    }

    #[test]
    fn resolved_mirror_location_preserves_resolver_license() {
        let resolved = paperseed::resolver::ResolvedOpenPaper {
            doi: "10.5555/open".to_string(),
            title: Some("Open Paper".to_string()),
            open_pdf_url: Some("https://example.org/paper.pdf".to_string()),
            landing_url: None,
            license: paperseed::models::License::CcBy,
            source: "unpaywall".to_string(),
        };

        let (_, license) = resolved_mirror_location(resolved).unwrap();
        assert_eq!(license, paperseed::models::License::CcBy);
    }

    #[test]
    fn cached_paper_fulltext_round_trips_from_paperseed() {
        let dir = tempfile::tempdir().unwrap();
        let api = PaperseedApi::new(dir.path().join("corpus"), None);
        let source = dir.path().join("cached.txt");
        std::fs::write(&source, "cached paper body text for retrieval").unwrap();

        let paper = api
            .import_local_file(
                &source,
                Some("Cached Paper".to_string()),
                Some("cc-by".to_string()),
            )
            .unwrap();
        let detail = api.get_cached_paper(&paper.metadata.id).unwrap();
        assert_eq!(detail.paper_id, paper.metadata.id);
        assert!(detail.has_full_text);

        let fulltext = api.get_cached_paper_fulltext(&paper.metadata.id).unwrap();
        assert_eq!(fulltext.content, "cached paper body text for retrieval");
    }

    #[tokio::test]
    async fn service_prepares_cached_paper_for_vox() {
        let dir = tempfile::tempdir().unwrap();
        let backend: Arc<dyn LibraryBackend> = Arc::new(StubLocalReadOnlyBackend);
        let source = dir.path().join("cache.txt");
        std::fs::write(&source, "cached paper body for vox preparation").unwrap();

        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let paper = api
            .ingest_with_metadata(
                &source,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Graph Learning at Scale".to_string()),
                    doi: Some("10.5555/graph".to_string()),
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["Grace Hopper".to_string()],
                    year: Some(2024),
                    venue: Some("Systems Journal".to_string()),
                    abstract_note: None,
                    license: Some("cc-by".to_string()),
                    source_url: Some("https://example.org/graph".to_string()),
                },
                Some("cc-by".to_string()),
            )
            .unwrap();

        let service = PaperbridgeService::new(backend).with_paperseed(PaperseedMirrorConfig {
            corpus_root: Some(dir.path().join("corpus").display().to_string()),
            unpaywall_email: None,
            auto_download: false,
            yams_enabled: false,
        });

        let payload = service
            .prepare_item_for_vox(PrepareItemForVoxRequest {
                item_key: paper.metadata.id.clone(),
                attachment_key: None,
                max_chars_per_chunk: Some(12),
            })
            .await
            .unwrap();
        assert_eq!(payload.item_key, paper.metadata.id);
        assert!(!payload.vox.chunks.is_empty());
    }

    #[tokio::test]
    async fn service_builds_structure_for_cached_paper() {
        let dir = tempfile::tempdir().unwrap();
        let backend: Arc<dyn LibraryBackend> = Arc::new(StubLocalReadOnlyBackend);
        let source = dir.path().join("structure.txt");
        std::fs::write(&source, "cached structure body text").unwrap();

        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let paper = api
            .ingest_with_metadata(
                &source,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Structured Cached Paper".to_string()),
                    doi: Some("10.5555/structure".to_string()),
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["Grace Hopper".to_string()],
                    year: Some(2024),
                    venue: Some("Systems Journal".to_string()),
                    abstract_note: None,
                    license: Some("cc-by".to_string()),
                    source_url: Some("https://example.org/structure".to_string()),
                },
                Some("cc-by".to_string()),
            )
            .unwrap();

        let service = PaperbridgeService::new(backend).with_paperseed(PaperseedMirrorConfig {
            corpus_root: Some(dir.path().join("corpus").display().to_string()),
            unpaywall_email: None,
            auto_download: false,
            yams_enabled: false,
        });

        let structure = service
            .get_paper_structure(&paper.metadata.id, None)
            .await
            .unwrap();
        assert_eq!(structure.item_key, paper.metadata.id);
        assert_eq!(
            structure.attachment_key.as_deref(),
            Some(paper.metadata.id.as_str())
        );
        assert_eq!(
            structure.metadata.title.as_deref(),
            Some("Structured Cached Paper")
        );
        assert_eq!(
            structure.source,
            crate::models::PaperStructureSource::PaperseedFulltext
        );
        assert_eq!(structure.sections.len(), 1);
        assert_eq!(structure.sections[0].heading, "Body");
        assert_eq!(structure.sections[0].text, "cached structure body text");
    }

    #[tokio::test]
    async fn service_queries_cached_paper_structure() {
        let dir = tempfile::tempdir().unwrap();
        let backend: Arc<dyn LibraryBackend> = Arc::new(StubLocalReadOnlyBackend);
        let source = dir.path().join("query.txt");
        std::fs::write(&source, "cached query body text").unwrap();

        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let paper = api
            .ingest_with_metadata(
                &source,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Queryable Cached Paper".to_string()),
                    doi: Some("10.5555/query".to_string()),
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["Grace Hopper".to_string()],
                    year: Some(2024),
                    venue: Some("Systems Journal".to_string()),
                    abstract_note: None,
                    license: Some("cc-by".to_string()),
                    source_url: Some("https://example.org/query".to_string()),
                },
                Some("cc-by".to_string()),
            )
            .unwrap();

        let service = PaperbridgeService::new(backend).with_paperseed(PaperseedMirrorConfig {
            corpus_root: Some(dir.path().join("corpus").display().to_string()),
            unpaywall_email: None,
            auto_download: false,
            yams_enabled: false,
        });

        let value = service
            .query_paper(&paper.metadata.id, "sections[0].text", None)
            .await
            .unwrap();
        assert_eq!(
            value,
            serde_json::Value::String("cached query body text".to_string())
        );
    }

    #[tokio::test]
    async fn service_returns_real_pdf_fixture_as_structured_json() {
        let dir = tempfile::tempdir().unwrap();
        let backend: Arc<dyn LibraryBackend> = Arc::new(StubLocalReadOnlyBackend);
        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let paper = api
            .ingest_with_metadata(
                paperseed_fixture_path("arxiv_1408_5939_planar_subgraphs.pdf"),
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Planar Induced Subgraphs of Sparse Graphs".to_string()),
                    doi: Some("10.48550/arXiv.1408.5939".to_string()),
                    arxiv_id: Some("1408.5939".to_string()),
                    isbn: None,
                    work_type: None,
                    authors: vec![
                        "Glencora Borradaile".to_string(),
                        "David Eppstein".to_string(),
                    ],
                    year: Some(2014),
                    venue: Some("arXiv".to_string()),
                    abstract_note: None,
                    license: Some("cc-by".to_string()),
                    source_url: Some("https://arxiv.org/abs/1408.5939".to_string()),
                },
                Some("cc-by".to_string()),
            )
            .unwrap();

        let service = PaperbridgeService::new(backend).with_paperseed(PaperseedMirrorConfig {
            corpus_root: Some(dir.path().join("corpus").display().to_string()),
            unpaywall_email: None,
            auto_download: false,
            yams_enabled: false,
        });

        let structure = service
            .get_paper_structure(&paper.metadata.id, None)
            .await
            .unwrap();
        let json = serde_json::to_value(&structure).unwrap();
        let sections = json["sections"].as_array().expect("sections array");
        let combined = sections
            .iter()
            .filter_map(|section| section["text"].as_str())
            .collect::<Vec<_>>()
            .join("\n");

        assert_eq!(
            json["metadata"]["title"],
            "Planar Induced Subgraphs of Sparse Graphs"
        );
        assert!(
            sections.is_empty().not(),
            "expected at least one section in structured JSON"
        );
        assert!(combined.contains("Glencora Borradaile"));
        assert!(combined.contains("induced pseudoforest"));
    }

    #[tokio::test]
    async fn search_papers_dedupes_external_matches_against_cache() {
        let server = wiremock::MockServer::start().await;

        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/arxiv"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_string(
                r#"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<feed xmlns=\"http://www.w3.org/2005/Atom\">
  <entry>
    <id>http://arxiv.org/abs/2401.00001v1</id>
    <title>Matched External Paper</title>
    <summary>Matched abstract</summary>
    <published>2024-01-01T00:00:00Z</published>
    <author><name>Grace Hopper</name></author>
    <link rel=\"alternate\" href=\"https://example.org/matched\" />
    <link title=\"pdf\" href=\"https://example.org/matched.pdf\" type=\"application/pdf\" />
  </entry>
</feed>"#,
            ))
            .mount(&server)
            .await;

        let base = server.uri();
        let paper_search = crate::external::PaperSearch::with_clients(
            crate::external::ArxivClient::new(Some(&format!("{base}/arxiv"))),
            crate::external::HuggingFaceClient::new(Some(&format!("{base}/hf")), None),
            crate::external::SemanticScholarClient::new(Some(&format!("{base}/s2")), None),
            crate::crossref::CrossrefClient::new(Some(&format!("{base}/crossref"))),
        );

        let dir = tempfile::tempdir().unwrap();
        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );

        let matched_source = dir.path().join("matched.txt");
        std::fs::write(&matched_source, "matched cached body").unwrap();
        let matched = api
            .ingest_with_metadata(
                &matched_source,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Matched External Paper".to_string()),
                    doi: None,
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["Grace Hopper".to_string()],
                    year: Some(2024),
                    venue: Some("Systems Journal".to_string()),
                    abstract_note: None,
                    license: Some("cc-by".to_string()),
                    source_url: Some("https://example.org/matched".to_string()),
                },
                Some("cc-by".to_string()),
            )
            .unwrap();

        let local_source = dir.path().join("local.txt");
        std::fs::write(&local_source, "local cached body").unwrap();
        let local = api
            .ingest_with_metadata(
                &local_source,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Local Only Paper".to_string()),
                    doi: Some("10.5555/local".to_string()),
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["Ada Lovelace".to_string()],
                    year: Some(2023),
                    venue: Some("Local Venue".to_string()),
                    abstract_note: None,
                    license: Some("cc-by".to_string()),
                    source_url: Some("https://example.org/local".to_string()),
                },
                Some("cc-by".to_string()),
            )
            .unwrap();

        let backend: Arc<dyn LibraryBackend> = Arc::new(StubLocalReadOnlyBackend);
        let service = PaperbridgeService::with_paper_search(backend, paper_search).with_paperseed(
            PaperseedMirrorConfig {
                corpus_root: Some(dir.path().join("corpus").display().to_string()),
                unpaywall_email: None,
                auto_download: false,
                yams_enabled: false,
            },
        );

        let result = service
            .search_papers(SearchOptions {
                query: "matched external paper".to_string(),
                limit_per_source: 5,
                sources: Some(vec![PaperSource::Arxiv, PaperSource::Paperseed]),
                timeout_ms: 8_000,
                offset: 0,
                limit: 0,
                cache_mode: SearchCacheMode::Auto,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await
            .unwrap();
        let hits = result.hits;

        assert!(hits.is_empty().not());

        // The arXiv entry "Matched External Paper" collides on title+author with
        // the paperseed-cached copy of the same paper. merge_prefer_cached replaces
        // the external entry with the cached one in place, so the result list has
        // no Arxiv-source duplicate of a cached paper.
        assert!(
            hits.iter()
                .any(|hit| {
                    hit.source == PaperSource::Arxiv && hit.title == "Matched External Paper"
                })
                .not(),
            "external duplicate of cached paper should be replaced by the cache entry"
        );

        let matched_cached = hits
            .iter()
            .find(|hit| {
                hit.cache.as_ref().map(|c| c.paper_id.as_str())
                    == Some(matched.metadata.id.as_str())
            })
            .expect("matched cached hit present");
        assert_eq!(matched_cached.title, "Matched External Paper");
        assert_eq!(matched_cached.source, PaperSource::Paperseed);

        let local_cached = hits
            .iter()
            .find(|hit| {
                hit.cache.as_ref().map(|c| c.paper_id.as_str()) == Some(local.metadata.id.as_str())
            })
            .expect("local cached hit present");
        assert_eq!(local_cached.title, "Local Only Paper");
    }

    #[tokio::test]
    async fn search_papers_source_filter_excludes_cache_unless_requested() {
        let dir = tempfile::tempdir().unwrap();
        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let source = dir.path().join("graph.txt");
        std::fs::write(&source, "graph neural networks for program analysis").unwrap();
        api.ingest_with_metadata(
            &source,
            paperseed::sources::PaperbridgeMetadata {
                title: Some("Graph Neural Networks for Program Analysis".to_string()),
                doi: Some("10.5555/graph".to_string()),
                arxiv_id: None,
                isbn: None,
                work_type: None,
                authors: vec!["Ada Lovelace".to_string()],
                year: Some(2024),
                venue: Some("Local Venue".to_string()),
                abstract_note: None,
                license: Some("cc-by".to_string()),
                source_url: Some("https://example.org/graph".to_string()),
            },
            Some("cc-by".to_string()),
        )
        .unwrap();

        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend)).with_paperseed(
            PaperseedMirrorConfig {
                corpus_root: Some(dir.path().join("corpus").display().to_string()),
                unpaywall_email: None,
                auto_download: false,
                yams_enabled: false,
            },
        );

        let arxiv_only = service
            .search_papers(SearchOptions {
                query: "graph neural networks".to_string(),
                limit_per_source: 5,
                sources: Some(vec![PaperSource::Arxiv]),
                timeout_ms: 200,
                offset: 0,
                limit: 0,
                cache_mode: SearchCacheMode::Auto,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await
            .unwrap();
        assert!(
            arxiv_only
                .hits
                .iter()
                .all(|hit| hit.source != PaperSource::Paperseed),
            "cache should not surface when --sources excludes paperseed: {:?}",
            arxiv_only.hits
        );

        let cache_only = service
            .search_papers(SearchOptions {
                query: "graph neural networks".to_string(),
                limit_per_source: 5,
                sources: Some(vec![PaperSource::Paperseed]),
                timeout_ms: 200,
                offset: 0,
                limit: 0,
                cache_mode: SearchCacheMode::Auto,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await
            .unwrap();
        assert_eq!(cache_only.hits.len(), 1);
        assert_eq!(cache_only.hits[0].source, PaperSource::Paperseed);
    }

    #[tokio::test]
    async fn search_papers_ranks_exact_title_match_ahead_of_source_order() {
        let server = wiremock::MockServer::start().await;

        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/crossref/works"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_json(serde_json::json!({
                "message": {
                    "items": [
                        {"DOI": "10.1/noisy-1", "title": ["Is Attention All You Need?"]},
                        {"DOI": "10.1/noisy-2", "title": ["Attention Is All You Need for Routing"]}
                    ]
                }
            })))
            .mount(&server)
            .await;

        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/arxiv"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_string(
                r#"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<feed xmlns=\"http://www.w3.org/2005/Atom\">
  <entry>
    <id>http://arxiv.org/abs/1706.03762v7</id>
    <published>2017-06-12T00:00:00Z</published>
    <title>Attention Is All You Need</title>
    <summary>Canonical transformer paper.</summary>
    <author><name>Ashish Vaswani</name></author>
    <link href=\"http://arxiv.org/abs/1706.03762v7\" rel=\"alternate\" type=\"text/html\"/>
    <link title=\"pdf\" href=\"http://arxiv.org/pdf/1706.03762v7\" rel=\"related\" type=\"application/pdf\"/>
  </entry>
</feed>"#,
            ))
            .mount(&server)
            .await;

        let base = server.uri();
        let paper_search = crate::external::PaperSearch::with_clients(
            crate::external::ArxivClient::new(Some(&format!("{base}/arxiv"))),
            crate::external::HuggingFaceClient::new(Some(&format!("{base}/hf")), None),
            crate::external::SemanticScholarClient::new(Some(&format!("{base}/s2")), None),
            crate::crossref::CrossrefClient::new(Some(&format!("{base}/crossref"))),
        );

        let service =
            PaperbridgeService::with_paper_search(Arc::new(StubLocalReadOnlyBackend), paper_search);
        let result = service
            .search_papers(SearchOptions {
                query: "attention is all you need".to_string(),
                limit_per_source: 5,
                sources: Some(vec![PaperSource::Crossref, PaperSource::Arxiv]),
                timeout_ms: 8_000,
                offset: 0,
                limit: 0,
                cache_mode: SearchCacheMode::Auto,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await
            .unwrap();

        assert_eq!(result.hits[0].source, PaperSource::Arxiv);
        assert_eq!(result.hits[0].title, "Attention Is All You Need");
    }

    #[tokio::test]
    async fn search_papers_ranks_exact_arxiv_id_match_ahead_of_title_noise() {
        let server = wiremock::MockServer::start().await;

        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/crossref/works"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_json(serde_json::json!({
                "message": {
                    "items": [
                        {"DOI": "10.1/noisy-1", "title": ["Understanding 1706.03762 in Context"]}
                    ]
                }
            })))
            .mount(&server)
            .await;

        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/arxiv"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_string(
                r#"<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<feed xmlns=\"http://www.w3.org/2005/Atom\">
  <entry>
    <id>http://arxiv.org/abs/1706.03762v7</id>
    <published>2017-06-12T00:00:00Z</published>
    <title>Attention Is All You Need</title>
    <summary>Canonical transformer paper.</summary>
    <author><name>Ashish Vaswani</name></author>
    <link href=\"http://arxiv.org/abs/1706.03762v7\" rel=\"alternate\" type=\"text/html\"/>
    <link title=\"pdf\" href=\"http://arxiv.org/pdf/1706.03762v7\" rel=\"related\" type=\"application/pdf\"/>
  </entry>
</feed>"#,
            ))
            .mount(&server)
            .await;

        let base = server.uri();
        let paper_search = crate::external::PaperSearch::with_clients(
            crate::external::ArxivClient::new(Some(&format!("{base}/arxiv"))),
            crate::external::HuggingFaceClient::new(Some(&format!("{base}/hf")), None),
            crate::external::SemanticScholarClient::new(Some(&format!("{base}/s2")), None),
            crate::crossref::CrossrefClient::new(Some(&format!("{base}/crossref"))),
        );

        let service =
            PaperbridgeService::with_paper_search(Arc::new(StubLocalReadOnlyBackend), paper_search);
        let result = service
            .search_papers(SearchOptions {
                query: "1706.03762".to_string(),
                limit_per_source: 5,
                sources: Some(vec![PaperSource::Crossref, PaperSource::Arxiv]),
                timeout_ms: 8_000,
                offset: 0,
                limit: 0,
                cache_mode: SearchCacheMode::Auto,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await
            .unwrap();

        assert_eq!(result.hits[0].source, PaperSource::Arxiv);
        assert_eq!(result.hits[0].arxiv_id.as_deref(), Some("1706.03762"));
    }

    #[tokio::test]
    async fn search_papers_resolves_exact_doi_before_text_search() {
        let server = wiremock::MockServer::start().await;

        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path_regex(
                r"^/crossref/works/10\.14722(%2F|/)ndss\.2023\.23080$",
            ))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_json(serde_json::json!({
                "message": {
                    "DOI": "10.14722/ndss.2023.23080",
                    "title": ["Detecting Unknown Encrypted Malicious Traffic in Real Time via Flow Interaction Graph Analysis"],
                    "author": [{"given": "Chuanpu", "family": "Fu"}],
                    "container-title": ["NDSS Symposium"],
                    "published-online": {"date-parts": [[2023]]},
                    "URL": "https://doi.org/10.14722/ndss.2023.23080",
                    "type": "proceedings-article"
                }
            })))
            .expect(1)
            .mount(&server)
            .await;

        let base = server.uri();
        let paper_search = crate::external::PaperSearch::with_clients(
            crate::external::ArxivClient::new(Some(&format!("{base}/arxiv"))),
            crate::external::HuggingFaceClient::new(Some(&format!("{base}/hf")), None),
            crate::external::SemanticScholarClient::new(Some(&format!("{base}/s2")), None),
            crate::crossref::CrossrefClient::new(Some(&format!("{base}/crossref"))),
        );
        let service =
            PaperbridgeService::with_paper_search(Arc::new(StubLocalReadOnlyBackend), paper_search);

        let result = service
            .search_papers(SearchOptions {
                query: "https://doi.org/10.14722/ndss.2023.23080".into(),
                limit_per_source: 5,
                sources: Some(vec![PaperSource::Crossref]),
                timeout_ms: 8_000,
                offset: 0,
                limit: 5,
                cache_mode: SearchCacheMode::Off,
                detail: crate::models::SearchDetail::Compact,
                abstract_max_chars: None,
            })
            .await
            .unwrap();

        assert_eq!(result.hits.len(), 1);
        assert_eq!(
            result.hits[0].doi.as_deref(),
            Some("10.14722/ndss.2023.23080")
        );
        assert_eq!(
            result.hits[0].match_info.as_ref().map(|m| m.kind),
            Some(crate::models::MatchKind::ExactId)
        );
    }

    #[test]
    fn gnn_question_expansion_prioritizes_component_detection_paper() {
        let mut hits = vec![
            PaperHit::new(
                PaperSource::OpenAlex,
                "Driving Fatigue Detection Using Sensors".into(),
                vec![],
                Some("2022".into()),
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                Some(10_000),
            ),
            PaperHit::new(
                PaperSource::Paperseed,
                "Which Component Drives Detection? Decomposing a Graph Neural Network Intrusion Detector".into(),
                vec![],
                Some("2026".into()),
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
                None,
            ),
        ];

        rank_search_hits("What drives detection in GNN", &mut hits);

        assert!(
            expand_agent_search_query("What drives detection in GNN")
                .contains("graph neural network")
        );
        assert!(
            hits[0]
                .title
                .starts_with("Which Component Drives Detection")
        );
    }

    #[tokio::test]
    async fn local_backend_rejects_create_collection_before_backend_call() {
        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend));
        let err = service
            .create_collection(CollectionWriteRequest {
                name: "Test".to_string(),
                parent_collection: None,
            })
            .await
            .unwrap_err();
        assert!(
            err.to_string()
                .contains("not available for the active local backend")
        );
    }

    #[tokio::test]
    async fn local_backend_rejects_delete_item_before_backend_call() {
        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend));
        let err = service
            .delete_item(DeleteItemRequest {
                key: "ABCD1234".to_string(),
                version: Some(1),
            })
            .await
            .unwrap_err();
        assert!(
            err.to_string()
                .contains("not available for the active local backend")
        );
    }

    fn make_hit(source: PaperSource, title: &str, doi: Option<&str>) -> PaperHit {
        PaperHit {
            hit_id: None,
            truncation: None,
            source,
            title: title.to_string(),
            authors: vec!["A. Author".to_string()],
            year: None,
            doi: doi.map(|d| d.to_string()),
            arxiv_id: None,
            pmid: None,
            abstract_note: None,
            url: None,
            pdf_url: None,
            oa_pdf_url: None,
            venue: None,
            citation_count: None,
            cache: None,
            relevance_score: None,
            ids: None,
            match_info: None,
            access: None,
            work_type: None,
            isbn: None,
            next: Vec::new(),
        }
    }

    fn make_cache_hit(title: &str, doi: Option<&str>) -> PaperHit {
        let mut hit = make_hit(PaperSource::Paperseed, title, doi);
        hit.cache = Some(CachedPaperSummary {
            paper_id: "p1".to_string(),
            cached: true,
            has_full_text: true,
            yams_indexed: false,
        });
        hit
    }

    #[test]
    fn search_rank_prefers_exact_title_over_noisy_variant_even_with_more_citations() {
        let query_title = normalize_search_text("attention is all you need");
        let query_tokens: Vec<String> =
            query_title.split_whitespace().map(str::to_string).collect();
        let mut exact = make_hit(PaperSource::Arxiv, "Attention Is All You Need", None);
        exact.citation_count = Some(10);
        let mut noisy = make_hit(
            PaperSource::OpenAlex,
            "Attention Is All You Need In Speech Separation",
            None,
        );
        noisy.citation_count = Some(10_000);

        assert!(
            search_rank(&query_title, &query_tokens, None, None, &exact)
                > search_rank(&query_title, &query_tokens, None, None, &noisy)
        );
    }

    #[test]
    fn search_rank_normalizes_doi_queries() {
        let query_title = normalize_search_text("https://doi.org/10.1000/XYZ");
        let query_tokens: Vec<String> =
            query_title.split_whitespace().map(str::to_string).collect();
        let query_doi = normalize_doi("https://doi.org/10.1000/XYZ");
        let mut doi_hit = make_hit(PaperSource::Crossref, "Paper A", Some("doi:10.1000/xyz"));
        doi_hit.citation_count = Some(1);
        let title_hit = make_hit(PaperSource::OpenAlex, "10 1000 xyz analysis", None);

        assert!(
            search_rank(
                &query_title,
                &query_tokens,
                query_doi.as_deref(),
                None,
                &doi_hit,
            ) > search_rank(
                &query_title,
                &query_tokens,
                query_doi.as_deref(),
                None,
                &title_hit,
            )
        );
    }

    #[test]
    fn search_rank_normalizes_arxiv_queries() {
        let query_title = normalize_search_text("https://arxiv.org/abs/1706.03762v7");
        let query_tokens: Vec<String> =
            query_title.split_whitespace().map(str::to_string).collect();
        let query_arxiv = normalize_arxiv_id("https://arxiv.org/abs/1706.03762v7");
        let mut arxiv_hit = make_hit(PaperSource::Arxiv, "Attention Is All You Need", None);
        arxiv_hit.arxiv_id = Some("1706.03762".to_string());
        let noisy_hit = make_hit(
            PaperSource::Crossref,
            "Understanding 1706.03762 in Context",
            None,
        );

        assert!(
            search_rank(
                &query_title,
                &query_tokens,
                None,
                query_arxiv.as_deref(),
                &arxiv_hit,
            ) > search_rank(
                &query_title,
                &query_tokens,
                None,
                query_arxiv.as_deref(),
                &noisy_hit,
            )
        );
    }

    #[test]
    fn normalize_doi_rejects_prefix_only_input() {
        // `doi:` alone has no body; should not be considered a DOI shape.
        assert_eq!(normalize_doi("doi:"), None);
        assert_eq!(normalize_doi("https://doi.org/"), None);
    }

    #[test]
    fn normalize_doi_rejects_text_that_lacks_doi_shape() {
        // Falls back to looks_like_doi check; bare words aren't DOIs.
        assert_eq!(normalize_doi("not a doi"), None);
        assert_eq!(normalize_doi("12345"), None);
    }

    #[test]
    fn normalize_doi_accepts_canonical_and_url_forms() {
        assert_eq!(
            normalize_doi("10.1234/Abc"),
            Some("10.1234/abc".to_string())
        );
        assert_eq!(
            normalize_doi("https://doi.org/10.1234/Abc"),
            Some("10.1234/abc".to_string())
        );
        assert_eq!(
            normalize_doi("doi:10.1234/abc"),
            Some("10.1234/abc".to_string())
        );
    }

    #[test]
    fn normalize_arxiv_id_handles_version_suffix() {
        assert_eq!(
            normalize_arxiv_id("1706.03762v7"),
            Some("1706.03762".to_string())
        );
        assert_eq!(
            normalize_arxiv_id("https://arxiv.org/abs/1706.03762"),
            Some("1706.03762".to_string())
        );
        assert_eq!(
            normalize_arxiv_id("arxiv:1706.03762v1"),
            Some("1706.03762".to_string())
        );
    }

    #[test]
    fn normalize_arxiv_id_rejects_empty_after_prefix_strip() {
        // The version-stripper had a partial-id case worth pinning down.
        assert_eq!(normalize_arxiv_id(""), None);
        assert_eq!(normalize_arxiv_id("   "), None);
        assert_eq!(normalize_arxiv_id("v7"), None);
        assert_eq!(normalize_arxiv_id("GNN"), None);
    }

    #[test]
    fn normalize_search_text_handles_non_latin_input() {
        // Non-ASCII alphanumerics survive (they're alphabetic per Unicode).
        // Pin the behavior so a future "ASCII-only filter" pass can't
        // regress non-English queries silently.
        let out = normalize_search_text("中文 paper");
        assert!(out.contains("中文"), "got {out:?}");
        assert!(out.contains("paper"));
    }

    #[tokio::test]
    async fn audit_fixed_candidate_window_pages_without_repeating_reranked_hits() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};
        let server = MockServer::start().await;
        Mock::given(method("GET"))
            .and(path("/paper/search"))
            .respond_with(|request: &wiremock::Request| {
                let rows: usize = request.url.query_pairs().find(|(k, _)| k == "limit").unwrap().1.parse().unwrap();
                assert!(request.url.query_pairs().find(|(k, _)| k == "query").unwrap().1.contains("graph neural network"));
                let items = vec![
                    serde_json::json!({"externalIds":{"DOI":"10.1234/a"}, "title":"Unrelated A"}),
                    serde_json::json!({"externalIds":{"DOI":"10.1234/b"}, "title":"GNN", "citationCount":1}),
                    serde_json::json!({"externalIds":{"DOI":"10.1234/c"}, "title":"GNN", "citationCount":100}),
                ];
                ResponseTemplate::new(200).set_body_json(serde_json::json!({"data":items.into_iter().take(rows).collect::<Vec<_>>()}))
            })
            .expect(2)
            .mount(&server).await;
        let base = server.uri();
        let search = crate::external::PaperSearch::with_clients(
            crate::external::ArxivClient::new(Some(&base)),
            crate::external::HuggingFaceClient::new(Some(&base), None),
            crate::external::SemanticScholarClient::new(Some(&base), None),
            crate::crossref::CrossrefClient::new(Some(&base)),
        );
        let service =
            PaperbridgeService::with_paper_search(Arc::new(StubLocalReadOnlyBackend), search);
        let mut opts = SearchOptions::new("GNN");
        opts.sources = Some(vec![PaperSource::SemanticScholar]);
        opts.cache_mode = SearchCacheMode::Off;
        opts.limit_per_source = 2;
        opts.limit = 1;
        let first = service.search_papers(opts.clone()).await.unwrap();
        assert_eq!(first.hits[0].doi.as_deref(), Some("10.1234/b"));
        assert_eq!(
            first.hits[0].match_info.as_ref().unwrap().kind,
            crate::models::MatchKind::ExactTitle
        );
        opts.offset = first.next_offset.unwrap();
        let second = service.search_papers(opts).await.unwrap();
        assert_eq!(second.hits[0].doi.as_deref(), Some("10.1234/a"));
        assert_eq!(first.total_count, second.total_count);
        assert_eq!(first.total_count, 2);
        assert!(!second.has_more);
        assert_eq!(
            serde_json::to_value(first).unwrap()["count_kind"],
            "candidate_window"
        );
    }

    #[tokio::test]
    async fn audit_library_counts_and_sentinels_are_honest() {
        use wiremock::matchers::method;
        use wiremock::{Mock, MockServer, ResponseTemplate};
        for count in [0_u32, 1, 2, 3, 100, 101] {
            let server = MockServer::start().await;
            Mock::given(method("GET"))
                .respond_with(move |request: &wiremock::Request| {
                    let param = |key: &str| request.url.query_pairs().find(|(k, _)| k == key).unwrap().1.parse::<u32>().unwrap();
                    let start = param("start");
                    let limit = param("limit");
                    assert!(limit <= 100);
                    let rows: Vec<_> = (start..count).take(limit as usize).map(|i| serde_json::json!({
                        "key":format!("KEY{i}"), "data":{"title":"Item", "itemType":"journalArticle", "name":"Collection"}
                    })).collect();
                    ResponseTemplate::new(200).set_body_json(rows)
                })
                .mount(&server).await;
            let backend = crate::zotero_api::build_backend(crate::config::Config {
                cloud_api_base: server.uri(),
                user_id: Some(123),
                ..crate::config::Config::default()
            })
            .unwrap();
            let service = PaperbridgeService::new(backend);
            for limit in [2_u32, 100] {
                for offset in [0_u32, 2, 200] {
                    let items = service
                        .search_items_page(SearchItemsQuery {
                            start: offset,
                            limit,
                            ..Default::default()
                        })
                        .await
                        .unwrap();
                    let collections = service
                        .list_collections_page(ListCollectionsQuery {
                            start: offset,
                            limit,
                            ..Default::default()
                        })
                        .await
                        .unwrap();
                    for page in [
                        serde_json::to_value(items).unwrap(),
                        serde_json::to_value(collections).unwrap(),
                    ] {
                        let has_more = count > offset + limit;
                        assert_eq!(
                            page["has_more"], has_more,
                            "count={count}, offset={offset}, limit={limit}"
                        );
                        assert_eq!(
                            page["hits"].as_array().unwrap().len(),
                            count.saturating_sub(offset).min(limit) as usize
                        );
                        if offset == 0 && !has_more {
                            assert_eq!(page["total_count"], count);
                            assert_eq!(page["count_kind"], "exact");
                        } else {
                            assert!(page["total_count"].is_null());
                            assert_eq!(page["count_kind"], "unknown");
                        }
                        assert_eq!(
                            page["next_offset"],
                            if has_more {
                                serde_json::json!(offset + limit)
                            } else {
                                serde_json::Value::Null
                            }
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn audit_cache_merge_preserves_external_identifiers_and_pdf() {
        let mut ext = make_hit(PaperSource::Arxiv, "Paper", Some("10.1234/a"));
        ext.arxiv_id = Some("2401.00001".into());
        ext.pmid = Some("12345678".into());
        ext.pdf_url = Some("https://example.test/a.pdf".into());
        ext.oa_pdf_url = ext.pdf_url.clone();
        let mut cached = make_cache_hit("Paper", Some("10.1234/a"));
        cached.pdf_url = Some("/corpus/a.pdf".into());
        let mut hits = vec![ext, cached];
        merge_prefer_cached(&mut hits, 1);
        assert_eq!(hits.len(), 1);
        assert!(hits[0].cache.as_ref().unwrap().cached);
        assert_eq!(hits[0].arxiv_id.as_deref(), Some("2401.00001"));
        assert_eq!(hits[0].pmid.as_deref(), Some("12345678"));
        assert_eq!(
            hits[0].oa_pdf_url.as_deref(),
            Some("https://example.test/a.pdf")
        );
        assert_eq!(
            hits[0].pdf_url.as_deref(),
            Some("https://example.test/a.pdf")
        );
    }

    #[test]
    fn merge_prefer_cached_keeps_cache_only_hit_at_tail() {
        let mut hits = vec![
            make_hit(PaperSource::Arxiv, "External A", Some("10.1/a")),
            make_hit(PaperSource::Arxiv, "External B", Some("10.1/b")),
        ];
        let cache_start = hits.len();
        hits.push(make_cache_hit("Cached Only", Some("10.1/c")));

        merge_prefer_cached(&mut hits, cache_start);

        assert_eq!(hits.len(), 3);
        assert_eq!(hits[0].title, "External A");
        assert_eq!(hits[1].title, "External B");
        assert_eq!(hits[2].title, "Cached Only");
        assert!(hits[2].cache.is_some());
    }

    #[test]
    fn merge_prefer_cached_replaces_external_at_collision_position() {
        let mut hits = vec![
            make_hit(PaperSource::Arxiv, "External A", Some("10.1/a")),
            make_hit(PaperSource::Arxiv, "External B", Some("10.1/b")),
            make_hit(PaperSource::Arxiv, "External C", Some("10.1/c")),
        ];
        let cache_start = hits.len();
        hits.push(make_cache_hit("Cached B", Some("10.1/b")));

        merge_prefer_cached(&mut hits, cache_start);

        assert_eq!(hits.len(), 3, "collision should replace, not append");
        assert_eq!(hits[0].title, "External A");
        assert_eq!(
            hits[1].title, "Cached B",
            "cache hit must take external B's slot"
        );
        assert!(
            hits[1].cache.is_some(),
            "cached entry should win on DOI collision"
        );
        assert_eq!(hits[2].title, "External C");
    }

    #[test]
    fn merge_prefer_cached_does_not_force_cache_to_top() {
        // Regression: previously a sort_by_key forced all cached hits to the
        // front of the list regardless of relevance. After the fix, cache
        // hits keep their natural position (tail unless they collide).
        let mut hits = vec![make_hit(
            PaperSource::Arxiv,
            "Strong External",
            Some("10.1/strong"),
        )];
        let cache_start = hits.len();
        hits.push(make_cache_hit("Weak Cached", Some("10.1/weak")));

        merge_prefer_cached(&mut hits, cache_start);

        assert_eq!(hits[0].title, "Strong External");
        assert_eq!(hits[1].title, "Weak Cached");
    }

    #[test]
    fn merge_prefer_cached_handles_empty_cache_segment() {
        let mut hits = vec![make_hit(PaperSource::Arxiv, "Only External", None)];
        let cache_start = hits.len();

        merge_prefer_cached(&mut hits, cache_start);

        assert_eq!(hits.len(), 1);
        assert_eq!(hits[0].title, "Only External");
    }

    #[test]
    fn cache_auto_rejects_common_or_generic_queries() {
        let mut hit = make_cache_hit("A survey of transfer learning", Some("10.1/cache"));
        hit.abstract_note = Some(
            "The field of data mining and machine learning has been used in many applications."
                .to_string(),
        );
        hit.relevance_score = Some(4.0);

        assert!(!should_surface_cached_hit("what is this about", &hit));
        assert!(!should_surface_cached_hit("no literature unrelated", &hit));
        assert!(!should_surface_cached_hit("new topic", &hit));
    }

    #[test]
    fn cache_auto_accepts_strong_metadata_matches() {
        let mut hit = make_cache_hit(
            "Graph Neural Networks for Program Analysis",
            Some("10.1/cache"),
        );
        hit.abstract_note = Some("Graph neural models over program structure.".to_string());
        hit.relevance_score = Some(2.0);

        assert!(should_surface_cached_hit("graph neural networks", &hit));
    }

    #[test]
    fn cache_mode_respects_explicit_sources() {
        assert_eq!(
            effective_cache_mode(SearchCacheMode::Auto, Some(&[PaperSource::Arxiv])),
            SearchCacheMode::Off
        );
        assert_eq!(
            effective_cache_mode(SearchCacheMode::Auto, Some(&[PaperSource::Paperseed])),
            SearchCacheMode::Only
        );
        assert_eq!(
            effective_cache_mode(
                SearchCacheMode::Auto,
                Some(&[PaperSource::Arxiv, PaperSource::Paperseed]),
            ),
            SearchCacheMode::Include
        );
    }

    // ---- Phase B1: backend info, validator, and prepare_vox_text coverage ----

    fn service() -> PaperbridgeService {
        PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend))
    }

    fn paperseed_fixture_path(name: &str) -> std::path::PathBuf {
        std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("crates/paperseed/tests/fixtures")
            .join(name)
    }

    #[test]
    fn backend_mode_reports_local_for_local_stub() {
        assert_eq!(service().backend_mode(), BackendMode::Local);
    }

    #[test]
    fn backend_capabilities_reports_read_only_for_local_stub() {
        let caps = service().backend_capabilities();
        assert_eq!(caps, BackendCapabilities::read_only_local());
        assert!(caps.read_library);
        assert!(!caps.write_basic);
    }

    #[test]
    fn backend_info_returns_local_shape() {
        let info = service().backend_info();
        assert_eq!(info.mode, "local");
        assert!(info.read_library);
        assert!(!info.write_basic);
        assert!(!info.group_libraries);
    }

    fn item_write_request(title: Option<&str>) -> ItemWriteRequest {
        ItemWriteRequest {
            item_type: "journalArticle".to_string(),
            title: title.map(|s| s.to_string()),
            creators: vec![],
            abstract_note: None,
            date: None,
            url: None,
            doi: None,
            isbn: None,
            tags: vec![],
            collections: vec![],
            extra: None,
            parent_item: None,
        }
    }

    fn item_update_request(key: &str) -> ItemUpdateRequest {
        ItemUpdateRequest {
            key: key.to_string(),
            version: None,
            item_type: None,
            title: None,
            creators: None,
            abstract_note: None,
            date: None,
            url: None,
            doi: None,
            isbn: None,
            tags: None,
            collections: None,
            extra: None,
            parent_item: None,
            clear_parent: false,
        }
    }

    fn collection_update_request(key: &str) -> CollectionUpdateRequest {
        CollectionUpdateRequest {
            key: key.to_string(),
            version: None,
            name: None,
            parent_collection: None,
            clear_parent: false,
        }
    }

    #[test]
    fn validate_item_request_rejects_missing_title() {
        let report = service().validate_item_request(&item_write_request(None));
        assert!(
            report.valid.not(),
            "missing title must produce at least one issue"
        );
    }

    #[test]
    fn validate_item_request_accepts_well_formed_input() {
        let mut req = item_write_request(Some("Attention Is All You Need"));
        req.doi = Some("10.1234/abc".to_string());
        let report = service().validate_item_request(&req);
        assert!(
            report.valid,
            "well-formed request reported issues: {:?}",
            report.issues
        );
    }

    #[test]
    fn validate_collection_request_rejects_empty_name() {
        let report = service().validate_collection_request(&CollectionWriteRequest {
            name: "   ".to_string(),
            parent_collection: None,
        });
        assert!(!report.valid);
    }

    #[test]
    fn validate_item_update_request_requires_key() {
        let report = service().validate_item_update_request(&item_update_request(""));
        assert!(!report.valid);
    }

    #[test]
    fn validate_collection_update_request_requires_key() {
        let report = service().validate_collection_update_request(&collection_update_request(""));
        assert!(!report.valid);
    }

    #[test]
    fn validate_delete_item_request_requires_key() {
        let report = service().validate_delete_item_request(&DeleteItemRequest {
            key: "".to_string(),
            version: None,
        });
        assert!(!report.valid);
    }

    #[test]
    fn validate_delete_collection_request_requires_key() {
        let report = service().validate_delete_collection_request(&DeleteCollectionRequest {
            key: "".to_string(),
            version: None,
        });
        assert!(!report.valid);
    }

    #[tokio::test]
    async fn prepare_vox_text_chunks_inline_text_with_default_source() {
        let payload = service()
            .prepare_vox_text(PrepareVoxTextRequest {
                text: Some("inline text content for vox preparation".to_string()),
                attachment_key: None,
                source_label: None,
                max_chars_per_chunk: Some(8),
            })
            .await
            .unwrap();
        assert_eq!(payload.source, "manual-text");
        assert!(!payload.chunks.is_empty());
        assert!(payload.chunk_count >= 1);
    }

    #[tokio::test]
    async fn prepare_vox_text_honors_custom_source_label() {
        let payload = service()
            .prepare_vox_text(PrepareVoxTextRequest {
                text: Some("hello world".to_string()),
                attachment_key: None,
                source_label: Some("note:42".to_string()),
                max_chars_per_chunk: None,
            })
            .await
            .unwrap();
        assert_eq!(payload.source, "note:42");
    }

    #[tokio::test]
    async fn prepare_vox_text_errors_when_no_text_or_attachment() {
        let err = service()
            .prepare_vox_text(PrepareVoxTextRequest {
                text: None,
                attachment_key: None,
                source_label: None,
                max_chars_per_chunk: None,
            })
            .await
            .unwrap_err();
        assert!(
            err.to_string().contains("Provide either"),
            "unexpected error: {err}"
        );
    }

    #[tokio::test]
    async fn source_access_uses_configured_institution_gateway_for_url() {
        let service = service()
            .with_institution_access(
                InstitutionAccessMode::Fallback,
                Some("https://proxy.example.edu/login?url=".to_string()),
            )
            .unwrap();
        let access = service
            .resolve_source_access(Some("https://journals.example.org/article"), None)
            .await
            .unwrap();

        assert!(access.authentication_required);
        assert_eq!(
            access.gateway,
            Some(crate::access::InstitutionGatewayKind::Ezproxy)
        );
        assert!(
            access
                .selected_url
                .starts_with("https://proxy.example.edu/")
        );
    }

    #[tokio::test]
    async fn source_access_uses_resolver_holdings_option() {
        let resolver = wiremock::MockServer::start().await;
        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/openurl"))
            .respond_with(wiremock::ResponseTemplate::new(200).set_body_string(
                r#"<div class="resource-row">
                    <a href="/log?U=https%3A%2F%2Fproxy.example.edu%2Flogin%3Furl%3Dhttps%3A%2F%2Fpublisher.example.org%2Farticle" aria-describedby="provider">Full Text Online</a>
                    <span class="resource-name" id="provider">Publisher Journals</span>
                </div>"#,
            ))
            .mount(&resolver)
            .await;
        let service = service()
            .with_institution_profile(
                InstitutionAccessMode::Fallback,
                None,
                Some(format!("{}/openurl", resolver.uri())),
                None,
            )
            .unwrap();

        let access = service
            .resolve_source_access(Some("https://publisher.example.org/article"), None)
            .await
            .unwrap();

        assert_eq!(access.holdings_status, HoldingsStatus::Available);
        assert_eq!(access.access_options.len(), 1);
        assert_eq!(access.access_options[0].provider, "Publisher Journals");
        assert!(access.authentication_required);
        assert!(access.selected_url.contains("/log?"));
    }

    #[tokio::test]
    async fn source_access_keeps_resolver_page_when_holdings_lookup_fails() {
        let resolver = wiremock::MockServer::start().await;
        wiremock::Mock::given(wiremock::matchers::method("GET"))
            .and(wiremock::matchers::path("/openurl"))
            .respond_with(wiremock::ResponseTemplate::new(503))
            .mount(&resolver)
            .await;
        let service = service()
            .with_institution_profile(
                InstitutionAccessMode::Fallback,
                None,
                Some(format!("{}/openurl", resolver.uri())),
                None,
            )
            .unwrap();

        let access = service
            .resolve_source_access(Some("https://publisher.example.org/article"), None)
            .await
            .unwrap();

        assert_eq!(access.holdings_status, HoldingsStatus::Error);
        assert!(access.access_options.is_empty());
        assert!(access.resolver_error.is_some());
        assert!(access.selected_url.starts_with(&resolver.uri()));
    }

    #[test]
    fn with_unpaywall_attaches_client_when_email_present() {
        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend))
            .with_unpaywall(Some("tests@example.com".to_string()));
        assert!(service.unpaywall.is_some());
    }

    #[test]
    fn with_unpaywall_skips_client_when_email_missing() {
        let service =
            PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend)).with_unpaywall(None);
        assert!(service.unpaywall.is_none());
    }

    #[test]
    fn with_paper_config_stores_config() {
        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend))
            .with_paper_config(PaperConfig {
                grobid_url: Some("http://localhost:8070".to_string()),
                grobid_auto_spawn: false,
                grobid_image: "lfoppiano/grobid:latest".to_string(),
                grobid_timeout_secs: 30,
            });
        let cfg = service.paper_config.as_ref().expect("paper_config set");
        assert_eq!(cfg.grobid_url.as_deref(), Some("http://localhost:8070"));
        assert!(!cfg.grobid_auto_spawn);
    }

    #[test]
    fn resolve_open_targets_parses_hit_ids() {
        let r = resolve_open_targets(&OpenPaperRequest {
            hit_id: Some("arxiv:1706.03762v7".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(r.arxiv_id.as_deref(), Some("1706.03762"));

        let r = resolve_open_targets(&OpenPaperRequest {
            hit_id: Some("doi:10.5555/3295222.3295349".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(r.doi.as_deref(), Some("10.5555/3295222.3295349"));

        let r = resolve_open_targets(&OpenPaperRequest {
            hit_id: Some("paperseed:abc123".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(r.paper_id.as_deref(), Some("abc123"));

        let r = resolve_open_targets(&OpenPaperRequest {
            hit_id: Some("isbn:978-1-4919-0307-0".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(r.isbn.as_deref(), Some("9781491903070"));

        let r = resolve_open_targets(&OpenPaperRequest {
            hit_id: Some("url:https://openreview.net/pdf?id=abc123".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(
            r.url.as_deref(),
            Some("https://openreview.net/pdf?id=abc123")
        );
    }

    #[test]
    fn paginate_fulltext_sets_total_and_continuation() {
        let full = FulltextContent {
            item_key: "k".into(),
            content: "abcdefghij".into(),
            indexed_pages: None,
            total_pages: None,
            indexed_chars: None,
            total_chars: None,
        };
        let first = paginate_fulltext(&full, 4, 0).unwrap();
        assert_eq!(first.fulltext.content, "abcd");
        assert_eq!(first.fulltext.indexed_chars, Some(4));
        assert_eq!(first.fulltext.total_chars, Some(10));
        assert_eq!(first.offset, None);
        assert_eq!(first.next_offset, Some(4));

        let second = paginate_fulltext(&full, 4, 4).unwrap();
        assert_eq!(second.fulltext.content, "efgh");
        assert_eq!(second.offset, Some(4));
        assert_eq!(second.next_offset, Some(8));
    }

    #[test]
    fn paginate_fulltext_uses_utf8_byte_offsets() {
        let full = FulltextContent {
            item_key: "k".into(),
            content: "éabc".into(),
            indexed_pages: None,
            total_pages: None,
            indexed_chars: None,
            total_chars: Some(4),
        };

        let first = paginate_fulltext(&full, 1, 0).unwrap();
        assert_eq!(first.fulltext.content, "é");
        assert_eq!(first.next_offset, Some(2));

        let second = paginate_fulltext(&full, 2, first.next_offset.unwrap()).unwrap();
        assert_eq!(second.fulltext.content, "ab");
        assert_eq!(second.next_offset, Some(4));

        assert!(paginate_fulltext(&full, 1, 1).is_err());
    }

    async fn notice_mocks(
        crossref_updated_by: serde_json::Value,
        openalex: Option<wiremock::ResponseTemplate>,
        openalex_calls: u64,
    ) -> (wiremock::MockServer, PaperbridgeService) {
        notice_mocks_with_key(crossref_updated_by, openalex, openalex_calls, None).await
    }

    async fn notice_mocks_with_key(
        crossref_updated_by: serde_json::Value,
        openalex: Option<wiremock::ResponseTemplate>,
        openalex_calls: u64,
        api_key: Option<&str>,
    ) -> (wiremock::MockServer, PaperbridgeService) {
        use wiremock::matchers::{method, path_regex};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        Mock::given(method("GET"))
            .and(path_regex(r"^/crossref/works/"))
            .respond_with(ResponseTemplate::new(200).set_body_json(serde_json::json!({
                "message": {
                    "DOI": "10.1/target",
                    "title": ["Target"],
                    "abstract": "x".repeat(5000),
                    "updated-by": crossref_updated_by
                }
            })))
            .mount(&server)
            .await;
        Mock::given(method("GET"))
            .and(path_regex(r"^/openalex/works/doi:"))
            .respond_with(openalex.unwrap_or_else(|| ResponseTemplate::new(404)))
            .expect(openalex_calls)
            .mount(&server)
            .await;
        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend))
            .with_crossref_base(&format!("{}/crossref", server.uri()))
            .with_openalex_base(
                &format!("{}/openalex", server.uri()),
                api_key.map(str::to_string),
            );
        (server, service)
    }

    fn retracted_flag() -> Option<wiremock::ResponseTemplate> {
        Some(
            wiremock::ResponseTemplate::new(200)
                .set_body_json(serde_json::json!({"is_retracted": true})),
        )
    }

    #[tokio::test]
    async fn crossref_retraction_skips_openalex() {
        let (_server, service) = notice_mocks(
            serde_json::json!([{
                "DOI": "10.1/notice", "type": "retraction", "source": "publisher",
                "label": "Retraction", "updated": {"date-parts": [[2020, 1, 2]]}
            }]),
            retracted_flag(),
            0,
        )
        .await;
        let work = service
            .resolve_doi_with_notices("10.1/target")
            .await
            .unwrap();
        assert_eq!(work.notices.len(), 1);
        assert_eq!(work.notices[0].notice_type, "retraction");
        assert!(work.openalex_only_retracted.is_none());
        assert_eq!(work.notices_checked, ["crossref"]);
        assert!(work.notices_failed.is_empty());
    }

    #[tokio::test]
    async fn retraction_class_types_skip_openalex() {
        for notice_type in ["Partial-Retraction", "withdrawal", "removal"] {
            let (_server, service) = notice_mocks(
                serde_json::json!([{"DOI": "10.1/n", "type": notice_type, "source": "publisher"}]),
                retracted_flag(),
                0,
            )
            .await;
            let work = service
                .resolve_doi_with_notices("10.1/target")
                .await
                .unwrap();
            assert!(work.openalex_only_retracted.is_none(), "{notice_type}");
        }
    }

    #[tokio::test]
    async fn openalex_check_is_single_attempt_and_time_bounded() {
        // 429 must not retry (and so not set the shared search cooldown).
        let (_server, service) = notice_mocks(
            serde_json::Value::Null,
            Some(wiremock::ResponseTemplate::new(429).insert_header("Retry-After", "0")),
            1,
        )
        .await;
        let work = service
            .resolve_doi_with_notices("10.1/target")
            .await
            .unwrap();
        assert_eq!(work.notices_failed, ["openalex"]);

        let slow = wiremock::ResponseTemplate::new(200)
            .set_body_json(serde_json::json!({"is_retracted": true}))
            .set_delay(std::time::Duration::from_secs(8));
        let (_server, service) = notice_mocks(serde_json::Value::Null, Some(slow), 1).await;
        let started = std::time::Instant::now();
        let work = service
            .resolve_doi_with_notices("10.1/target")
            .await
            .unwrap();
        assert!(started.elapsed() < std::time::Duration::from_secs(5));
        assert!(work.openalex_only_retracted.is_none());
        assert_eq!(work.notices_checked, ["crossref"]);
        assert_eq!(work.notices_failed, ["openalex"]);
    }

    #[tokio::test]
    async fn openalex_key_never_reaches_output_on_failure() {
        const KEY: &str = "svc-secret-k+y/=&";
        for response in [
            wiremock::ResponseTemplate::new(500).set_body_string(KEY),
            wiremock::ResponseTemplate::new(200).set_body_string("{not json"),
        ] {
            let (_server, service) =
                notice_mocks_with_key(serde_json::Value::Null, Some(response), 1, Some(KEY)).await;
            let value = service
                .open_paper(OpenPaperRequest {
                    doi: Some("10.1/target".into()),
                    want: vec!["metadata".into()],
                    ..Default::default()
                })
                .await
                .unwrap();
            let text = value.to_string();
            assert!(!text.contains(KEY), "{text}");
            assert!(!text.contains(urlencoding::encode(KEY).as_ref()), "{text}");
            assert_eq!(value["metadata"]["notices_failed"][0], "openalex");
        }
    }

    #[tokio::test]
    async fn openalex_only_retraction_is_flagged_separately() {
        let (_server, service) = notice_mocks(
            serde_json::json!([{
                "DOI": "10.1/erratum", "type": "correction", "source": "publisher",
                "label": "Correction", "updated": {"date-parts": [[2020]]}
            }]),
            retracted_flag(),
            1,
        )
        .await;
        let work = service
            .resolve_doi_with_notices("10.1/target")
            .await
            .unwrap();
        assert_eq!(work.notices[0].notice_type, "correction");
        assert_eq!(work.openalex_only_retracted, Some(true));
        assert_eq!(work.notices_checked, ["crossref", "openalex"]);
    }

    #[tokio::test]
    async fn openalex_failure_or_false_never_fails_resolve() {
        // (response, expected notices_checked, expected notices_failed)
        let cases: [(Option<wiremock::ResponseTemplate>, &[&str], &[&str]); 3] = [
            (
                Some(wiremock::ResponseTemplate::new(500)),
                &["crossref"],
                &["openalex"],
            ),
            (
                Some(
                    wiremock::ResponseTemplate::new(200)
                        .set_body_json(serde_json::json!({"is_retracted": false})),
                ),
                &["crossref", "openalex"],
                &[],
            ),
            // 404: OpenAlex has no record, so it is neither checked nor failed.
            (None, &["crossref"], &[]),
        ];
        for (response, checked, failed) in cases {
            let (_server, service) = notice_mocks(serde_json::Value::Null, response, 1).await;
            let work = service
                .resolve_doi_with_notices("10.1/target")
                .await
                .unwrap();
            assert!(work.notices.is_empty());
            assert!(work.openalex_only_retracted.is_none());
            assert_eq!(work.notices_checked, checked);
            assert_eq!(work.notices_failed, failed);
        }
    }

    #[tokio::test]
    async fn unpaywall_runs_on_the_notices_path() {
        use wiremock::matchers::{method, path_regex};
        use wiremock::{Mock, ResponseTemplate};

        let (server, service) = notice_mocks(serde_json::Value::Null, retracted_flag(), 1).await;
        Mock::given(method("GET"))
            .and(path_regex(r"^/unpaywall/10\.1/target"))
            .respond_with(ResponseTemplate::new(200).set_body_json(serde_json::json!({
                "best_oa_location": {"url_for_pdf": "https://oa.example/target.pdf"}
            })))
            .expect(1)
            .mount(&server)
            .await;
        let service =
            service.with_unpaywall_base(&format!("{}/unpaywall", server.uri()), "t@example.com");
        let work = service
            .resolve_doi_with_notices("10.1/target")
            .await
            .unwrap();
        assert_eq!(
            work.oa_pdf_url.as_deref(),
            Some("https://oa.example/target.pdf")
        );
        assert_eq!(work.openalex_only_retracted, Some(true));
    }

    #[tokio::test]
    async fn openalex_check_waits_out_search_cooldown_within_timeout() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, ResponseTemplate};

        let (server, service) = notice_mocks(serde_json::Value::Null, retracted_flag(), 1).await;
        Mock::given(method("GET"))
            .and(path("/openalex/works"))
            .respond_with(ResponseTemplate::new(429).insert_header("Retry-After", "1"))
            .mount(&server)
            .await;
        // A search 429 (retried once) leaves a ~1 s cooldown on this origin.
        let search =
            crate::external::OpenAlexClient::new(Some(&format!("{}/openalex", server.uri())), None);
        assert!(search.search("q", 1).await.is_err());
        let started = std::time::Instant::now();
        let work = service
            .resolve_doi_with_notices("10.1/target")
            .await
            .unwrap();
        let elapsed = started.elapsed();
        assert!(
            elapsed >= std::time::Duration::from_millis(500),
            "{elapsed:?}"
        );
        assert!(elapsed < std::time::Duration::from_secs(4), "{elapsed:?}");
        assert_eq!(work.openalex_only_retracted, Some(true));
    }

    #[tokio::test]
    async fn plain_resolve_doi_does_not_call_openalex() {
        let (_server, service) = notice_mocks(serde_json::Value::Null, retracted_flag(), 0).await;
        let work = service.resolve_doi("10.1/target").await.unwrap();
        assert!(work.openalex_only_retracted.is_none());
    }

    #[tokio::test]
    async fn open_paper_metadata_keeps_notices_under_small_budget() {
        let (_server, service) = notice_mocks(
            serde_json::json!([{
                "DOI": "10.1/notice", "type": "retraction", "source": "retraction-watch",
                "label": "Retraction", "updated": {"date-parts": [[2010, 2, 6]]}
            }]),
            None,
            0,
        )
        .await;
        let value = service
            .open_paper(OpenPaperRequest {
                doi: Some("10.1/target".into()),
                want: vec!["metadata".into()],
                max_chars: Some(50),
                ..Default::default()
            })
            .await
            .unwrap();
        assert_eq!(value["metadata_page"]["truncated"], true);
        let notice = &value["metadata"]["notices"][0];
        assert_eq!(notice["type"], "retraction");
        assert_eq!(notice["source"], "retraction-watch");
        assert_eq!(notice["notice_doi"], "10.1/notice");
        assert_eq!(notice["date"], "2010-02-06");
        assert_eq!(value["metadata"]["notices_checked"][0], "crossref");
    }

    #[tokio::test]
    async fn open_paper_metadata_carries_openalex_only_flag() {
        let (_server, service) = notice_mocks(serde_json::Value::Null, retracted_flag(), 1).await;
        let value = service
            .open_paper(OpenPaperRequest {
                doi: Some("10.1/target".into()),
                want: vec!["metadata".into()],
                ..Default::default()
            })
            .await
            .unwrap();
        assert!(value["metadata"].get("notices").is_none());
        assert_eq!(value["metadata"]["openalex_only_retracted"], true);
    }

    #[tokio::test]
    async fn open_paper_returns_arxiv_metadata_without_backend() {
        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend));
        let value = service
            .open_paper(OpenPaperRequest {
                hit_id: Some("arxiv:1706.03762".into()),
                want: vec!["metadata".into()],
                ..Default::default()
            })
            .await
            .unwrap();
        assert_eq!(value["metadata"]["arxiv_id"].as_str(), Some("1706.03762"));
        assert_eq!(value["resolved"]["hit_id"], "arxiv:1706.03762");
        assert_eq!(value["resolved"]["arxiv_id"], "1706.03762");
        assert!(value["resolved"].get("doi").is_none());
        assert!(
            value["metadata"]["pdf_url"]
                .as_str()
                .unwrap()
                .contains("arxiv.org/pdf/1706.03762")
        );
    }

    #[tokio::test]
    async fn open_paper_fulltext_from_cached_paper_id() {
        let dir = tempfile::tempdir().unwrap();
        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let src = dir.path().join("body.txt");
        std::fs::write(&src, "hello open paper fulltext body").unwrap();
        let paper = api
            .ingest_with_metadata(
                &src,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Open Paper Cache".into()),
                    doi: Some("10.1/open-paper".into()),
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["Test".into()],
                    year: Some(2024),
                    venue: None,
                    abstract_note: None,
                    license: Some("cc-by".into()),
                    source_url: None,
                },
                Some("cc-by".into()),
            )
            .unwrap();

        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend)).with_paperseed(
            PaperseedMirrorConfig {
                corpus_root: Some(dir.path().join("corpus").display().to_string()),
                unpaywall_email: None,
                auto_download: false,
                yams_enabled: false,
            },
        );

        let value = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(paper.metadata.id.clone()),
                want: vec!["fulltext".into()],
                max_chars: Some(12),
                ..Default::default()
            })
            .await
            .unwrap();

        let content = value["fulltext"]["content"].as_str().unwrap();
        assert_eq!(content, "hello open p");
        assert_eq!(value["fulltext"]["indexed_chars"], 12);
        assert!(value["fulltext"]["total_chars"].as_u64().unwrap() > 12);
        assert_eq!(value["fulltext"]["next_offset"], 12);
    }

    #[tokio::test]
    async fn open_book_with_toc_and_chapter_slicing() {
        let dir = tempfile::tempdir().unwrap();
        let api = PaperseedApi::with_yams(
            dir.path().join("corpus"),
            None,
            paperseed::yams::YamsConfig::disabled(),
        );
        let src = dir.path().join("book.txt");
        let book_content = "\
Front Matter

Chapter 1: Principles of Reliability
Reliability means tolerating faults and recovering quickly.

Chapter 2: Data Models and Schemas
Relational models and document stores.
";
        std::fs::write(&src, book_content).unwrap();
        let paper = api
            .ingest_with_metadata(
                &src,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Designing Data Systems".into()),
                    doi: None,
                    arxiv_id: None,
                    isbn: None,
                    work_type: Some("book".into()),
                    authors: vec!["Martin Kleppmann".into()],
                    year: Some(2017),
                    venue: Some("O'Reilly".into()),
                    abstract_note: None,
                    license: Some("cc-by".into()),
                    source_url: None,
                },
                Some("cc-by".into()),
            )
            .unwrap();

        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend)).with_paperseed(
            PaperseedMirrorConfig {
                corpus_root: Some(dir.path().join("corpus").display().to_string()),
                unpaywall_email: None,
                auto_download: false,
                yams_enabled: false,
            },
        );

        // 1. Test want: ["toc"]
        let toc_val = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(paper.metadata.id.clone()),
                want: vec!["toc".into()],
                ..Default::default()
            })
            .await
            .unwrap();
        assert!(toc_val.get("toc").is_some());
        assert_eq!(toc_val["toc_status"], "retrieved");
        assert_eq!(toc_val["toc"]["title"], "Designing Data Systems");
        assert_eq!(toc_val["toc"]["total_chapters"], 2);
        assert_eq!(
            toc_val["toc"]["chapters"][0]["title"],
            "Principles of Reliability"
        );

        // 2. Test chapter slicing: chapter 1
        let ch1_val = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(paper.metadata.id.clone()),
                chapter: Some(1),
                want: vec!["fulltext".into(), "chunks".into()],
                ..Default::default()
            })
            .await
            .unwrap();
        assert_eq!(ch1_val["chapter"], 1);
        assert_eq!(ch1_val["chapter_title"], "Principles of Reliability");
        let ch1_text = ch1_val["fulltext"]["content"].as_str().unwrap();
        assert!(ch1_text.contains("Reliability means tolerating faults"));
        assert!(!ch1_text.contains("Relational models and document stores"));
        assert!(
            ch1_val["chunks"]["chunks"][0]
                .as_str()
                .unwrap()
                .contains("Reliability means tolerating faults")
        );

        // 3. Test non-existent chapter 99 returns InvalidInput error
        let err = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(paper.metadata.id.clone()),
                chapter: Some(99),
                want: vec!["fulltext".into()],
                ..Default::default()
            })
            .await
            .unwrap_err();
        assert!(err.to_string().contains("Chapter 99 was not found"));

        // 4. Test want: ["chapter"] without chapter specified returns InvalidInput
        let err_no_ch = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(paper.metadata.id.clone()),
                chapter: None,
                want: vec!["chapter".into()],
                ..Default::default()
            })
            .await
            .unwrap_err();
        assert!(
            err_no_ch
                .to_string()
                .contains("requires specifying which chapter to read")
        );

        // 5. Test chapter specified without chapter/fulltext/chunks in want returns InvalidInput
        let err_bad_want = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(paper.metadata.id.clone()),
                chapter: Some(1),
                want: vec!["metadata".into()],
                ..Default::default()
            })
            .await
            .unwrap_err();
        assert!(
            err_bad_want
                .to_string()
                .contains("chapter was specified, but want did not include")
        );

        // 6. Test want: ["toc"] failure when no chapter headings exist in the document content
        let article_src = dir.path().join("article.txt");
        std::fs::write(
            &article_src,
            "This is a regular paper without any chapter headings.",
        )
        .unwrap();
        let article = api
            .ingest_with_metadata(
                &article_src,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Standard Paper".into()),
                    doi: None,
                    arxiv_id: None,
                    isbn: None,
                    work_type: Some("paper".into()),
                    authors: vec!["Author One".into()],
                    year: Some(2023),
                    venue: None,
                    abstract_note: None,
                    license: Some("cc-by".into()),
                    source_url: None,
                },
                Some("cc-by".into()),
            )
            .unwrap();
        let fail_val = service
            .open_paper(OpenPaperRequest {
                paper_id: Some(article.metadata.id.clone()),
                want: vec!["toc".into()],
                ..Default::default()
            })
            .await
            .unwrap();
        assert_eq!(fail_val["toc_status"], "failed");
        assert_eq!(fail_val["toc_error"]["error"], "invalid_input");
        assert!(
            fail_val["toc_error"]["reason"]
                .as_str()
                .unwrap()
                .contains("No chapter headings")
        );

        // 7. Test invalid ISBN returns descriptive error
        let bad_isbn_err = service
            .open_paper(OpenPaperRequest {
                isbn: Some("978-invalid".into()),
                want: vec!["metadata".into()],
                ..Default::default()
            })
            .await
            .unwrap_err();
        assert!(bad_isbn_err.to_string().contains("Invalid ISBN"));
    }

    #[tokio::test]
    async fn open_url_builds_structure_without_paperseed() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        let fixture = std::fs::read(
            std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("crates/paperseed/tests/fixtures/arxiv_1408_5939_planar_subgraphs.pdf"),
        )
        .unwrap();
        Mock::given(method("GET"))
            .and(path("/paper.pdf"))
            .respond_with(ResponseTemplate::new(200).set_body_bytes(fixture))
            .expect(1)
            .mount(&server)
            .await;

        let value = service()
            .open_paper(OpenPaperRequest {
                hit_id: Some(format!("url:{}/paper.pdf", server.uri())),
                want: vec!["structure".into(), "fulltext".into()],
                max_chars: Some(2_000),
                ..Default::default()
            })
            .await
            .unwrap();

        assert!(
            value["structure"]["sections"]
                .as_array()
                .is_some_and(|s| !s.is_empty())
        );
        assert_eq!(
            value["resolved"]["url"].as_str(),
            Some(format!("{}/paper.pdf", server.uri()).as_str())
        );
        assert_eq!(value["content_provenance"]["origin"], "direct_pdf_text");
        assert_eq!(
            value["structure_provenance"]["parser"],
            "heuristic_fulltext"
        );
        assert_eq!(value["structure"]["source"]["kind"], "direct_pdf_text");
        assert_eq!(
            value["structure"]["item_key"],
            value["fulltext"]["item_key"]
        );
    }

    #[tokio::test]
    async fn open_url_rejects_html_disguised_as_a_pdf() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        Mock::given(method("GET"))
            .and(path("/paper.pdf"))
            .respond_with(
                ResponseTemplate::new(200)
                    .insert_header("content-type", "text/html")
                    .set_body_string("<html><body>Access denied</body></html>"),
            )
            .mount(&server)
            .await;

        let error = service()
            .open_paper(OpenPaperRequest {
                hit_id: Some(format!("url:{}/paper.pdf", server.uri())),
                want: vec!["fulltext".into()],
                ..Default::default()
            })
            .await
            .expect_err("HTML must not be presented as an empty PDF");

        assert!(
            error.to_string().contains("not a PDF"),
            "unexpected: {error}"
        );
    }

    #[tokio::test]
    async fn open_url_does_not_accept_unrelated_cached_search_result() {
        use wiremock::matchers::{method, path};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        let fixture = std::fs::read(
            std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("crates/paperseed/tests/fixtures/arxiv_1408_5939_planar_subgraphs.pdf"),
        )
        .unwrap();
        Mock::given(method("GET"))
            .and(path("/paper.pdf"))
            .respond_with(ResponseTemplate::new(200).set_body_bytes(fixture))
            .expect(1)
            .mount(&server)
            .await;

        let dir = tempfile::tempdir().unwrap();
        let corpus_root = dir.path().join("corpus");
        let api =
            PaperseedApi::with_yams(&corpus_root, None, paperseed::yams::YamsConfig::disabled());
        let wrong = dir.path().join("paper-pdf.txt");
        std::fs::write(&wrong, "wrong cached document").unwrap();
        let wrong_paper = api
            .ingest_with_metadata(
                &wrong,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("Paper PDF Download".into()),
                    doi: Some("10.6028/NIST.AI.100-2e2023".into()),
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec!["NIST".into()],
                    year: Some(2024),
                    venue: None,
                    abstract_note: None,
                    license: Some("cc-by".into()),
                    source_url: Some("https://example.test/unrelated.pdf".into()),
                },
                Some("cc-by".into()),
            )
            .unwrap();

        let service = PaperbridgeService::new(Arc::new(StubLocalReadOnlyBackend)).with_paperseed(
            PaperseedMirrorConfig {
                corpus_root: Some(corpus_root.display().to_string()),
                unpaywall_email: None,
                auto_download: false,
                yams_enabled: false,
            },
        );
        let value = service
            .open_paper(OpenPaperRequest {
                hit_id: Some(format!("url:{}/paper.pdf", server.uri())),
                want: vec!["fulltext".into()],
                max_chars: Some(2_000),
                ..Default::default()
            })
            .await
            .unwrap();

        assert_ne!(
            value["fulltext"]["content"].as_str(),
            Some("wrong cached document")
        );
        assert_ne!(
            value["resolved"]["paper_id"].as_str(),
            Some(wrong_paper.metadata.id.as_str())
        );
    }

    fn read_request(hit_id: &str, wants: &[&str]) -> OpenPaperRequest {
        OpenPaperRequest {
            hit_id: Some(hit_id.into()),
            want: wants.iter().map(|s| (*s).into()).collect(),
            max_chars: Some(100),
            ..Default::default()
        }
    }

    fn cached_read_fixture(content: &str) -> (tempfile::TempDir, PaperbridgeService, String) {
        let dir = tempfile::tempdir().unwrap();
        let corpus = dir.path().join("corpus");
        let api = PaperseedApi::with_yams(&corpus, None, paperseed::yams::YamsConfig::disabled());
        let path = dir.path().join("fixture.txt");
        std::fs::write(&path, content).unwrap();
        let paper = api
            .ingest_with_metadata(
                &path,
                paperseed::sources::PaperbridgeMetadata {
                    title: Some("UNRELATEDKEY Cached Fixture".into()),
                    doi: None,
                    arxiv_id: None,
                    isbn: None,
                    work_type: None,
                    authors: vec![],
                    year: None,
                    venue: None,
                    abstract_note: None,
                    license: Some("cc-by".into()),
                    source_url: None,
                },
                Some("cc-by".into()),
            )
            .unwrap();
        let service = service().with_paperseed(PaperseedMirrorConfig {
            corpus_root: Some(corpus.display().to_string()),
            unpaywall_email: None,
            auto_download: false,
            yams_enabled: false,
        });
        (dir, service, format!("paperseed:{}", paper.metadata.id))
    }

    #[tokio::test]
    async fn read_contract_item_fulltext_accepts_exact_cached_id() {
        let (_dir, service, hit_id) = cached_read_fixture("éabc complete cached text");
        let paper_id = hit_id.strip_prefix("paperseed:").unwrap();
        let fulltext = service.get_item_fulltext(paper_id).await.unwrap();
        assert_eq!(fulltext.content, "éabc complete cached text");
        assert_eq!(fulltext.item_key, paper_id);
        let page = service
            .get_item_fulltext_page(paper_id, Some(2), None)
            .await
            .unwrap();
        assert_eq!(page.fulltext.content, "éa");
        assert_eq!(page.next_offset, Some(3));
    }

    #[tokio::test]
    async fn read_contract_failed_attachment_never_returns_query_match() {
        let (_dir, service, _) = cached_read_fixture("UNRELATEDKEY is mentioned in another paper");
        assert!(
            service
                .try_cached_fulltext_by_query("UNRELATEDKEY")
                .unwrap()
                .is_some()
        );
        assert!(service.get_pdf_text("UNRELATEDKEY").await.is_err());
        assert!(service.get_item_fulltext("UNRELATEDKEY").await.is_err());
        let mut req = read_request("", &["fulltext"]);
        req.hit_id = None;
        req.attachment_key = Some("UNRELATEDKEY".into());
        assert!(service.open_paper(req).await.is_err());
    }

    #[tokio::test]
    async fn read_contract_rejects_invalid_wants_targets_and_limits() {
        for wants in [vec!["nonsense"], vec!["metadata", "nonsense"]] {
            assert!(
                service()
                    .open_paper(read_request("arxiv:1706.03762", &wants))
                    .await
                    .is_err()
            );
        }
        let mut conflict = read_request("arxiv:1706.03762", &["metadata"]);
        conflict.paper_id = Some("another".into());
        assert!(resolve_open_targets(&conflict).is_err());
        let mut valid = read_request("", &["fulltext"]);
        valid.hit_id = None;
        valid.item_key = Some("ITEM".into());
        valid.attachment_key = Some("ATTACH".into());
        assert!(resolve_open_targets(&valid).is_ok());
        for limit in [0, 32_001, usize::MAX] {
            let mut req = read_request("arxiv:1706.03762", &["metadata"]);
            req.max_chars = Some(limit);
            assert!(service().open_paper(req).await.is_err());
        }
        let mut req = read_request("arxiv:1706.03762", &["metadata"]);
        req.selector = Some("metadata.title".into());
        assert!(service().open_paper(req).await.is_err());
    }

    #[tokio::test]
    async fn read_contract_missing_ids_and_identifier_only_metadata() {
        let error = service()
            .open_paper(read_request("pmid:999999999", &["metadata"]))
            .await
            .unwrap_err();
        assert!(
            error
                .to_string()
                .contains("https://pubmed.ncbi.nlm.nih.gov/999999999/")
        );
        assert!(
            service()
                .open_paper(read_request("paperseed:missing", &["metadata"]))
                .await
                .is_err()
        );
        let value = service()
            .open_paper(read_request("arxiv:1706.03762", &["metadata"]))
            .await
            .unwrap();
        assert_eq!(value["metadata_status"], "identifier_only");
    }

    #[tokio::test]
    async fn read_contract_chunks_only_has_utf8_page_cursor() {
        let (_dir, service, id) = cached_read_fixture("é日abc");
        let mut req = read_request(&id, &["chunks"]);
        req.max_chars = Some(2);
        let first = service.open_paper(req.clone()).await.unwrap();
        assert_eq!(first["chunks_page"]["offset"], 0);
        assert_eq!(first["chunks_page"]["next_offset"], 5);
        assert_eq!(first["chunks_page"]["returned_chars"], 2);
        assert_eq!(first["chunks_page"]["total_chars"], 5);
        assert_eq!(first["chunks_page"]["truncated"], true);
        req.offset = Some(5);
        let second = service.open_paper(req).await.unwrap();
        assert_eq!(second["chunks_page"]["next_offset"], 7);
    }

    #[tokio::test]
    async fn read_contract_indexed_backend_provenance_is_not_pdf_extraction() {
        let mut req = read_request("", &["fulltext", "structure"]);
        req.hit_id = None;
        req.attachment_key = Some("READ_CONTRACT_ATTACHMENT".into());
        let value = service().open_paper(req).await.unwrap();
        assert_eq!(value["content_provenance"]["origin"], "zotero_fulltext");
        assert_eq!(value["structure_provenance"]["origin"], "zotero_fulltext");
        assert_eq!(value["structure"]["source"]["kind"], "zotero_fulltext");
    }

    #[tokio::test]
    async fn read_contract_metadata_is_bounded_and_failures_are_structured() {
        use wiremock::matchers::{method, path_regex};
        use wiremock::{Mock, MockServer, ResponseTemplate};
        let server = MockServer::start().await;
        Mock::given(method("GET"))
            .and(path_regex(r"^/works/10\.5555(%2F|/)large$"))
            .respond_with(ResponseTemplate::new(200).set_body_json(serde_json::json!({
                "message": {"DOI": "10.5555/large", "title": ["t".repeat(126_000)], "abstract": "a".repeat(126_000)}
            })))
            .mount(&server).await;
        Mock::given(method("GET"))
            .and(path_regex(r"^/works/10\.5555(%2F|/)failed$"))
            .respond_with(
                ResponseTemplate::new(400)
                    .set_body_string(format!("api_key=private-token {}", "é".repeat(10_000))),
            )
            .mount(&server)
            .await;
        let mut service = service();
        service.crossref = CrossrefClient::new(Some(&server.uri()));
        let value = service
            .open_paper(read_request("doi:10.5555/large", &["metadata"]))
            .await
            .unwrap();
        assert_eq!(value["metadata"]["doi"], "10.5555/large");
        assert_eq!(value["metadata_page"]["truncated"], true);
        assert!(value["metadata_page"]["returned_chars"].as_u64().unwrap() <= 100);
        assert!(value.to_string().len() < 3000);
        let failed = service
            .open_paper(read_request("doi:10.5555/failed", &["metadata"]))
            .await
            .unwrap();
        assert_eq!(failed["metadata_status"], "failed");
        assert!(failed["metadata_error"].is_object());
        assert!(!failed.to_string().contains("private-token"));
        assert!(failed.to_string().len() < 30_000);
    }

    #[test]
    fn read_contract_structure_budget_includes_metadata_references_and_figures() {
        let structure: PaperStructure = serde_json::from_value(serde_json::json!({
            "item_key": "test", "metadata": {"title": "t".repeat(4000), "authors": ["a".repeat(4000)]},
            "sections": [{"id": "body", "heading": "h".repeat(4000), "level": 1, "text": "b".repeat(4000)}],
            "references": [{"id": "r", "raw": "r".repeat(4000), "title": "r".repeat(4000)}],
            "figures": [{"id": "f", "caption": "f".repeat(4000)}],
            "source": {"kind": "zotero_fulltext"}
        })).unwrap();
        for selector in [None, Some("metadata"), Some("references"), Some("figures")] {
            let (value, page) = bounded_structure_output(&structure, selector, 100, 0).unwrap();
            assert!(page["returned_chars"].as_u64().unwrap() <= 100);
            assert_eq!(page["truncated"], true);
            assert!(value.to_string().len() < 3000);
            assert!(serde_json::from_str::<serde_json::Value>(&value.to_string()).is_ok());
        }
    }

    #[test]
    fn read_contract_deep_structures_return_error_without_panicking() {
        let mut section = crate::models::PaperSection {
            id: "s".into(),
            heading: "H".into(),
            kind: None,
            level: 1,
            text: "body".into(),
            subsections: vec![],
        };
        for _ in 0..60 {
            section = crate::models::PaperSection {
                subsections: vec![section.clone()],
                ..section
            };
        }
        let structure = PaperStructure {
            item_key: "deep".into(),
            attachment_key: None,
            metadata: crate::models::PaperMetadata {
                title: None,
                authors: vec![],
                abstract_note: None,
                doi: None,
                year: None,
            },
            sections: vec![section],
            references: vec![],
            figures: vec![],
            source: crate::models::PaperStructureSource::ZoteroFulltext,
        };
        assert!(bounded_structure_output(&structure, None, 100, 0).is_err());
    }

    #[tokio::test]
    async fn read_contract_bounds_complete_structure_and_pages_selected_late_text() {
        let content = format!(
            "1 Introduction\n{}\n2 Evaluation\né日late result",
            "a".repeat(126_000)
        );
        let (_dir, service, id) = cached_read_fixture(&content);
        let whole = service
            .open_paper(read_request(&id, &["structure"]))
            .await
            .unwrap();
        assert_eq!(whole["structure_page"]["truncated"], true);
        assert!(whole["structure_page"]["total_chars"].as_u64().unwrap() > 126_000);
        assert!(whole["structure_page"]["returned_chars"].as_u64().unwrap() <= 100);
        assert_eq!(whole["structure"]["source"]["kind"], "paperseed_fulltext");
        let mut req = read_request(&id, &["structure"]);
        req.selector = Some("sections[1].text".into());
        req.max_chars = Some(2);
        let first = service.open_paper(req.clone()).await.unwrap();
        assert_eq!(first["structure"], "é日");
        assert_eq!(first["structure_page"]["next_offset"], 5);
        req.offset = Some(5);
        let second = service.open_paper(req).await.unwrap();
        assert_eq!(second["structure"], "la");
    }

    #[tokio::test]
    async fn open_paper_errors_without_identifiers() {
        let err = service()
            .open_paper(OpenPaperRequest {
                want: vec!["metadata".into()],
                ..Default::default()
            })
            .await
            .unwrap_err();
        assert!(
            err.to_string().contains("requires hit_id"),
            "unexpected: {err}"
        );
    }
    #[test]
    fn resolve_open_targets_accepts_dx_doi_and_arxiv_prefix_forms() {
        let r = resolve_open_targets(&OpenPaperRequest {
            doi: Some("https://dx.doi.org/10.1000/XYZ".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(r.doi.as_deref(), Some("10.1000/xyz"));
        let r = resolve_open_targets(&OpenPaperRequest {
            hit_id: Some("arxiv:arXiv:1706.03762v7".into()),
            ..Default::default()
        })
        .unwrap();
        assert_eq!(r.arxiv_id.as_deref(), Some("1706.03762"));
    }

    mod props {
        use super::super::*;
        use super::make_hit;
        use crate::models::PaperSource;
        use proptest::prelude::*;

        fn arb_identity_hit() -> impl Strategy<Value = PaperHit> {
            (
                "[A-Za-z ]{1,20}",
                proptest::option::of(prop::sample::select(vec![
                    "10.1000/XYZ",
                    "doi:10.5555/a.b-c",
                    "https://dx.doi.org/10.48550/arXiv.2401.1",
                ])),
                proptest::option::of(prop::sample::select(vec![
                    "2401.12345v2",
                    "arXiv:1706.03762",
                    "hep-th/9901001",
                ])),
                proptest::option::of(prop::sample::select(vec![
                    "978-1-4919-0307-0",
                    "0-306-40615-2",
                ])),
                proptest::option::of(prop::sample::select(vec![
                    "https://example.org/paper.pdf",
                    "https://example.org/landing",
                ])),
            )
                .prop_map(|(title, doi, arxiv, isbn, url)| {
                    let mut hit = make_hit(PaperSource::Crossref, &title, doi);
                    hit.arxiv_id = arxiv.map(str::to_string);
                    hit.isbn = isbn.map(str::to_string);
                    hit.url = url.map(str::to_string);
                    hit.pdf_url = None;
                    hit.oa_pdf_url = None;
                    hit.cache = None;
                    hit
                })
        }

        fn fulltext(content: String) -> FulltextContent {
            FulltextContent {
                item_key: "k".into(),
                content,
                indexed_pages: None,
                total_pages: None,
                indexed_chars: None,
                total_chars: None,
            }
        }

        fn arb_json() -> impl Strategy<Value = serde_json::Value> {
            let leaf = prop_oneof![
                Just(serde_json::Value::Null),
                any::<bool>().prop_map(serde_json::Value::from),
                any::<i32>().prop_map(serde_json::Value::from),
                ".{0,30}".prop_map(serde_json::Value::from),
            ];
            leaf.prop_recursive(6, 64, 8, |inner| {
                prop_oneof![
                    prop::collection::vec(inner.clone(), 0..8).prop_map(serde_json::Value::from),
                    prop::collection::btree_map("[a-z]{1,4}", inner, 0..8)
                        .prop_map(|m| { serde_json::Value::Object(m.into_iter().collect()) }),
                ]
            })
        }

        proptest! {
            /// Every openable hit_id parses back to the identifier it was minted
            /// from. `title:` and `pmid:` ids are discoverable only and are
            /// rejected by design.
            #[test]
            fn minted_hit_id_round_trips_through_open(mut hit in arb_identity_hit()) {
                crate::hit_enrich::enrich_hit_identity(&mut hit);
                let hit_id = hit.hit_id.clone().unwrap();
                let ids = hit.ids.clone().unwrap();
                let resolved = resolve_open_targets(&OpenPaperRequest {
                    hit_id: Some(hit_id.clone()),
                    ..Default::default()
                });
                if hit_id.starts_with("title:") || hit_id.starts_with("pmid:") {
                    prop_assert!(resolved.is_err());
                    return Ok(());
                }
                let r = resolved.map_err(|e| TestCaseError::fail(format!("{hit_id}: {e}")))?;
                if hit_id.starts_with("arxiv:") {
                    prop_assert_eq!(r.arxiv_id, ids.arxiv);
                } else if hit_id.starts_with("doi:") {
                    prop_assert_eq!(r.doi, ids.doi);
                } else if hit_id.starts_with("isbn:") {
                    prop_assert_eq!(r.isbn, ids.isbn);
                } else if let Some(url) = hit_id.strip_prefix("url:") {
                    prop_assert!(r.url.is_some(), "{}", url);
                } else {
                    prop_assert!(false, "unexpected hit_id {}", hit_id);
                }
            }

            #[test]
            fn paging_reconstructs_content(content in ".{0,200}", max_chars in 1usize..40) {
                let full = fulltext(content.clone());
                let mut rebuilt = String::new();
                let mut offset = 0usize;
                let mut pages = 0usize;
                loop {
                    let page = paginate_fulltext(&full, max_chars, offset).unwrap();
                    prop_assert!(page.fulltext.content.chars().count() <= max_chars);
                    rebuilt.push_str(&page.fulltext.content);
                    pages += 1;
                    prop_assert!(pages <= content.len() + 1, "no progress");
                    match page.next_offset {
                        Some(next) => {
                            prop_assert!(next > offset);
                            offset = next;
                        }
                        None => break,
                    }
                }
                prop_assert_eq!(rebuilt, content);
            }

            #[test]
            fn paging_rejects_mid_char_offsets_and_never_panics(
                content in ".{0,60}",
                max_chars in 1usize..20,
                offset in 0usize..300,
            ) {
                let full = fulltext(content.clone());
                match paginate_fulltext(&full, max_chars, offset) {
                    Ok(page) => {
                        prop_assert!(offset >= content.len() || content.is_char_boundary(offset));
                        if offset >= content.len() {
                            prop_assert!(page.fulltext.content.is_empty());
                        }
                    }
                    Err(_) => prop_assert!(!content.is_char_boundary(offset)),
                }
            }

            #[test]
            fn bound_json_strings_respects_budgets(
                value in arb_json(),
                budget in 0usize..120,
                node_budget in 0usize..80,
            ) {
                let mut value = value;
                let mut remaining = budget;
                let mut nodes = node_budget;
                let mut omitted = Vec::new();
                bound_json_strings(&mut value, &mut remaining, &mut nodes, "", &mut omitted);
                prop_assert!(json_string_chars(&value) <= budget);
                prop_assert!(omitted.len() <= 16);
                prop_assert!(remaining <= budget);
            }
        }
    }
}
