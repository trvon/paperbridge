use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CreatorInput {
    pub creator_type: String,
    pub first_name: Option<String>,
    pub last_name: Option<String>,
    pub name: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct TagInput {
    pub tag: String,
    #[serde(rename = "type", alias = "tag_type")]
    pub tag_type: Option<u8>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CollectionWriteRequest {
    pub name: String,
    pub parent_collection: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CollectionUpdateRequest {
    pub key: String,
    pub version: Option<u64>,
    pub name: Option<String>,
    pub parent_collection: Option<String>,
    /// When true, clears parent_collection. Defaults to false when omitted.
    #[serde(default)]
    #[schemars(default)]
    pub clear_parent: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct DeleteCollectionRequest {
    pub key: String,
    pub version: Option<u64>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ItemWriteRequest {
    pub item_type: String,
    pub title: Option<String>,
    #[serde(default)]
    #[schemars(default)]
    pub creators: Vec<CreatorInput>,
    pub abstract_note: Option<String>,
    pub date: Option<String>,
    pub url: Option<String>,
    pub doi: Option<String>,
    pub isbn: Option<String>,
    #[serde(default)]
    #[schemars(default)]
    pub tags: Vec<TagInput>,
    #[serde(default)]
    #[schemars(default)]
    pub collections: Vec<String>,
    pub extra: Option<String>,
    pub parent_item: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ItemUpdateRequest {
    pub key: String,
    pub version: Option<u64>,
    pub item_type: Option<String>,
    pub title: Option<String>,
    pub creators: Option<Vec<CreatorInput>>,
    pub abstract_note: Option<String>,
    pub date: Option<String>,
    pub url: Option<String>,
    pub doi: Option<String>,
    pub isbn: Option<String>,
    pub tags: Option<Vec<TagInput>>,
    pub collections: Option<Vec<String>>,
    pub extra: Option<String>,
    pub parent_item: Option<String>,
    /// When true, clears parent_item. Defaults to false when omitted (agent-friendly).
    #[serde(default)]
    #[schemars(default)]
    pub clear_parent: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct DeleteItemRequest {
    pub key: String,
    pub version: Option<u64>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq)]
pub struct SearchItemsQuery {
    pub q: Option<String>,
    pub qmode: Option<String>,
    pub item_type: Option<String>,
    pub tag: Option<String>,
    pub limit: u32,
    pub start: u32,
}

impl Default for SearchItemsQuery {
    fn default() -> Self {
        Self {
            q: None,
            qmode: None,
            item_type: None,
            tag: None,
            limit: 10,
            start: 0,
        }
    }
}

impl SearchItemsQuery {
    pub fn normalized(mut self) -> Self {
        // Agent-safe: never allow 0/unbounded; clamp to 1..=50 (hard max 100 for power users).
        if self.limit == 0 {
            self.limit = 10;
        }
        self.limit = self.limit.clamp(1, 100);
        self
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq)]
pub struct ListCollectionsQuery {
    pub top_only: bool,
    pub limit: u32,
    pub start: u32,
}

impl Default for ListCollectionsQuery {
    fn default() -> Self {
        Self {
            top_only: false,
            limit: 50,
            start: 0,
        }
    }
}

impl ListCollectionsQuery {
    pub fn normalized(mut self) -> Self {
        self.limit = self.limit.clamp(1, 100);
        self
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub enum ValidationIssueLevel {
    Error,
    Warning,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ValidationIssue {
    pub level: ValidationIssueLevel,
    pub field: String,
    pub message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ValidationReport {
    pub valid: bool,
    pub issues: Vec<ValidationIssue>,
}

#[derive(Debug, Clone, Serialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct BackendInfo {
    pub mode: String,
    pub read_library: bool,
    pub write_basic: bool,
    pub file_upload: bool,
    pub group_libraries: bool,
    pub request_router: crate::request_router::RequestRouterSnapshot,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ItemSummary {
    pub key: String,
    pub item_type: String,
    pub title: String,
    pub creators: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct AttachmentSummary {
    pub key: String,
    pub title: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub content_type: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub path: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub version: Option<u64>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ItemDetail {
    pub key: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub version: Option<u64>,
    pub item_type: String,
    pub title: String,
    pub creators: Vec<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub creator_details: Vec<CreatorInput>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub venue: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub isbn: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub abstract_note: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub date: Option<String>,
    pub tags: Vec<TagInput>,
    pub collections: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub extra: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub parent_item: Option<String>,
    pub attachments: Vec<AttachmentSummary>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CollectionSummary {
    pub key: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub version: Option<u64>,
    pub name: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub parent_collection: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item_count: Option<u32>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct FulltextContent {
    pub item_key: String,
    pub content: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub indexed_pages: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub total_pages: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub indexed_chars: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub total_chars: Option<u32>,
}

/// A bounded full-text response suitable for an agent context window.
///
/// `offset` is an UTF-8 byte position and omitted for the first page. Call
/// the same read operation with `offset=next_offset` to continue when present.
#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct FulltextPage {
    #[serde(flatten)]
    pub fulltext: FulltextContent,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub offset: Option<usize>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub next_offset: Option<usize>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct VoxTextPayload {
    pub source: String,
    pub chunk_count: usize,
    pub chunks: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ItemVoxPayload {
    pub item_key: String,
    pub item_title: String,
    pub attachment: AttachmentSummary,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub indexed_pages: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub total_pages: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub indexed_chars: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub total_chars: Option<u32>,
    pub vox: VoxTextPayload,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct SearchVoxPayload {
    pub query: String,
    pub result_index: usize,
    pub result_count: usize,
    pub selected_item: ItemSummary,
    pub prepared: ItemVoxPayload,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CrossrefWork {
    pub doi: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub title: Option<String>,
    pub authors: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub journal: Option<String>,
    /// Primary venue title from Crossref `container-title` (journal, proceedings, or book).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub container_title: Option<String>,
    /// Conference proceedings or book title for proceedings/chapter works.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub booktitle: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub volume: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub issue: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub page: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub article_number: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub abstract_note: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    /// The publisher's landing page (Crossref `resource.primary.URL`).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub resource_url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub publisher: Option<String>,
    /// Publisher address from Crossref `publisher-location` (maps to BibTeX `address`).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub publisher_location: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub item_type: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub oa_pdf_url: Option<String>,
    /// Retraction/correction notices from Crossref `updated-by`. Omitted when empty.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub notices: Vec<WorkNotice>,
    /// `true` only when OpenAlex marks the work retracted and Crossref has no
    /// retraction notice; an unconfirmed secondary signal. Omitted otherwise.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub openalex_only_retracted: Option<bool>,
    /// Sources whose notice check succeeded for this response (`crossref`,
    /// `openalex`). Present on `resolve_doi`/`open_paper`; an absent source was
    /// skipped or failed, so empty `notices` is not proof of a clean record.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub notices_checked: Vec<String>,
    /// Sources whose notice check failed or timed out. Omitted when empty.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub notices_failed: Vec<String>,
}

/// One editorial notice attached to a work (Crossref `updated-by` entry).
#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct WorkNotice {
    /// Crossref update type as published, e.g. `retraction`, `correction`,
    /// `expression_of_concern`.
    #[serde(rename = "type")]
    pub notice_type: String,
    /// Who asserted the notice, e.g. `retraction-watch` or `publisher`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub source: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub notice_doi: Option<String>,
    /// `YYYY`, `YYYY-MM` or `YYYY-MM-DD`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub date: Option<String>,
}

#[derive(
    Debug,
    Clone,
    Copy,
    Serialize,
    Deserialize,
    Eq,
    PartialEq,
    Hash,
    schemars::JsonSchema,
    clap::ValueEnum,
)]
#[serde(rename_all = "snake_case")]
pub enum PaperSource {
    Arxiv,
    /// Documents from the user's YAMS-indexed research workspace.
    #[value(name = "research", alias = "yams")]
    #[serde(rename = "research", alias = "yams")]
    Research,
    #[value(name = "paperseed", alias = "local_cache", alias = "cache")]
    #[serde(alias = "local_cache", alias = "cache")]
    Paperseed,
    #[value(name = "hugging_face", alias = "huggingface", alias = "hf")]
    #[serde(alias = "huggingface", alias = "hf")]
    HuggingFace,
    #[value(name = "semantic_scholar", alias = "semanticscholar", alias = "s2")]
    #[serde(alias = "semanticscholar", alias = "s2")]
    SemanticScholar,
    Crossref,
    /// Canonical wire name: `openalex` (aliases: `open_alex`, `oa`).
    #[value(name = "openalex", alias = "open_alex", alias = "oa")]
    #[serde(rename = "openalex", alias = "open_alex", alias = "oa")]
    OpenAlex,
    #[value(name = "europe_pmc", alias = "europepmc", alias = "epmc")]
    #[serde(alias = "europepmc", alias = "epmc")]
    EuropePmc,
    #[value(name = "dblp")]
    Dblp,
    /// Canonical wire name: `openreview` (aliases: `open_review`, `or`).
    #[value(name = "openreview", alias = "open_review", alias = "or")]
    #[serde(rename = "openreview", alias = "open_review", alias = "or")]
    OpenReview,
    #[value(name = "core")]
    Core,
    #[value(name = "ads", alias = "nasa_ads", alias = "nasaads")]
    #[serde(alias = "nasa_ads", alias = "nasaads")]
    Ads,
    #[value(name = "pubmed", alias = "pm")]
    #[serde(alias = "pm")]
    Pubmed,
    /// Canonical wire name: `scholarapi` (aliases: `scholar_api`, `scholar`, …).
    #[value(
        name = "scholarapi",
        alias = "scholar_api",
        alias = "scholar",
        alias = "scolarapi"
    )]
    #[serde(
        rename = "scholarapi",
        alias = "scholar_api",
        alias = "scholar",
        alias = "scolarapi"
    )]
    ScholarApi,
    #[value(name = "openlibrary", alias = "open_library", alias = "ol")]
    #[serde(rename = "openlibrary", alias = "open_library", alias = "ol")]
    OpenLibrary,
}

/// The high-level category of an academic or technical work.
#[derive(
    Debug,
    Clone,
    Copy,
    Serialize,
    Deserialize,
    Eq,
    PartialEq,
    Hash,
    schemars::JsonSchema,
    clap::ValueEnum,
    Default,
)]
#[serde(rename_all = "snake_case")]
pub enum WorkType {
    #[default]
    Paper,
    Book,
    Chapter,
}

impl WorkType {
    pub const fn as_str(&self) -> &'static str {
        match self {
            Self::Paper => "paper",
            Self::Book => "book",
            Self::Chapter => "chapter",
        }
    }

    pub fn parse(s: &str) -> Option<Self> {
        match s.trim().to_ascii_lowercase().as_str() {
            "book" | "monograph" => Some(Self::Book),
            "chapter" | "booksection" | "book_section" => Some(Self::Chapter),
            "paper" | "journalarticle" | "conferencepaper" | "preprint" | "report" | "article" => {
                Some(Self::Paper)
            }
            _ => None,
        }
    }
}

impl std::str::FromStr for WorkType {
    type Err = ();
    fn from_str(s: &str) -> std::result::Result<Self, Self::Err> {
        Self::parse(s).ok_or(())
    }
}

/// How much detail to return for paper search hits.
#[derive(
    Debug,
    Clone,
    Copy,
    Serialize,
    Deserialize,
    Eq,
    PartialEq,
    Hash,
    schemars::JsonSchema,
    clap::ValueEnum,
    Default,
)]
#[serde(rename_all = "snake_case")]
pub enum SearchDetail {
    /// Title, authors (capped), year, ids, match, access, next — no full abstract.
    #[default]
    Compact,
    /// Full hit fields including abstract (still respects abstract_max_chars when set).
    Full,
}

/// Why a hit matched the query (agent-facing ranking signal).
#[derive(Debug, Clone, Copy, Serialize, Deserialize, Eq, PartialEq, Hash, schemars::JsonSchema)]
#[serde(rename_all = "snake_case")]
pub enum MatchKind {
    ExactId,
    ExactTitle,
    Phrase,
    Tokens,
    Weak,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, schemars::JsonSchema)]
pub struct MatchInfo {
    pub kind: MatchKind,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub score: Option<f32>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, Default, schemars::JsonSchema)]
pub struct PaperIds {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub arxiv: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub pmid: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub zotero_key: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub paper_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub research_hash: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub isbn: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub openlibrary_id: Option<String>,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
#[serde(rename_all = "snake_case")]
pub enum ContentState {
    Ready,
    MetadataOnly,
    Queued,
    Stale,
    Failed,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct AccessInfo {
    pub pdf: bool,
    pub cached: bool,
    pub full_text: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub content_state: Option<ContentState>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, Default, schemars::JsonSchema)]
pub struct SourceDiagnostic {
    pub source: String,
    pub reason: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, Default, schemars::JsonSchema)]
pub struct SearchDiagnostics {
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub sources_ok: Vec<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub sources_skipped: Vec<SourceDiagnostic>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub sources_failed: Vec<SourceDiagnostic>,
}

/// Scope of a returned count; candidate windows are not source-wide totals.
#[derive(Debug, Clone, Copy, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
#[serde(rename_all = "snake_case")]
pub enum CountKind {
    Exact,
    Unknown,
    CandidateWindow,
    /// A total reported by an upstream source but not yet proven by fetching
    /// everything. Merges, self-loops and unresolved rows can make the final
    /// exact count smaller.
    Estimate,
}

/// Paginated list envelope for library item search.
#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct ItemListResult {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub query: Option<String>,
    /// Null unless the complete library result count is proven.
    pub total_count: Option<u32>,
    pub count_kind: CountKind,
    pub offset: u32,
    pub limit: u32,
    pub has_more: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub next_offset: Option<u32>,
    pub hits: Vec<ItemSummary>,
}

/// Paginated list envelope for collections.
#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CollectionListResult {
    pub total_count: Option<u32>,
    pub count_kind: CountKind,
    pub offset: u32,
    pub limit: u32,
    pub has_more: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub next_offset: Option<u32>,
    pub hits: Vec<CollectionSummary>,
}

#[derive(
    Debug,
    Clone,
    Copy,
    Serialize,
    Deserialize,
    Eq,
    PartialEq,
    Hash,
    schemars::JsonSchema,
    clap::ValueEnum,
)]
#[serde(rename_all = "snake_case")]
pub enum SearchCacheMode {
    /// Default behavior: use cache annotations and surface cache-only hits only
    /// when they pass a strong relevance gate.
    Auto,
    /// Blend cached papers into the main result list.
    Include,
    /// Search only the local Paperseed cache.
    Only,
    /// Do not query or annotate the local cache.
    Off,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct PaperMetadata {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub title: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub authors: Vec<String>,
    #[serde(
        rename = "abstract",
        alias = "abstract_note",
        alias = "abstractNote",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub abstract_note: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
#[serde(rename_all = "snake_case")]
pub enum PaperSectionKind {
    Abstract,
    Introduction,
    Background,
    RelatedWork,
    Method,
    Design,
    Implementation,
    Evaluation,
    Results,
    Discussion,
    Limitations,
    Conclusion,
    Acknowledgements,
    References,
    Appendix,
    Other,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct PaperSection {
    pub id: String,
    pub heading: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub kind: Option<PaperSectionKind>,
    pub level: u8,
    pub text: String,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub subsections: Vec<PaperSection>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct PaperReference {
    pub id: String,
    pub raw: String,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub authors: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub title: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct PaperFigure {
    pub id: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub label: Option<String>,
    pub caption: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum PaperStructureSource {
    Grobid,
    ZoteroFulltext,
    GrobidUnavailable { reason: String },
    PaperseedFulltext,
    ResearchFulltext,
    DirectPdfText,
    ZoteroPdfText,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct PaperStructure {
    pub item_key: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub attachment_key: Option<String>,
    pub metadata: PaperMetadata,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub sections: Vec<PaperSection>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub references: Vec<PaperReference>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub figures: Vec<PaperFigure>,
    pub source: PaperStructureSource,
}

/// A deterministic SKILL.md scaffold generated from a `PaperStructure`.
///
/// `name` and `description` are the YAML frontmatter fields; `markdown` is the
/// full skill document (frontmatter + body). paperbridge only produces a
/// scaffold — mechanical mapping of paper structure to markdown — leaving the
/// procedural judgment to the consuming agent.
#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct SkillPayload {
    pub name: String,
    pub description: String,
    pub markdown: String,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct HitTruncation {
    pub title: bool,
    /// True if author count or any author string was shortened.
    pub authors: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, schemars::JsonSchema)]
pub struct PaperHit {
    /// Stable agent-facing id (`arxiv:…`, `doi:…`, `pmid:…`, `paperseed:…`, …).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub hit_id: Option<String>,
    pub source: PaperSource,
    pub title: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub truncation: Option<HitTruncation>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub authors: Vec<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub year: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub doi: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub arxiv_id: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub pmid: Option<String>,
    #[serde(
        rename = "abstract",
        alias = "abstract_note",
        alias = "abstractNote",
        default,
        skip_serializing_if = "Option::is_none"
    )]
    pub abstract_note: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub pdf_url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub oa_pdf_url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub venue: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub citation_count: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub cache: Option<CachedPaperSummary>,
    /// Optional BM25F relevance score for cache hits. Advisory — used to
    /// break ties in downstream ranking when other signals are equal. `None`
    /// for external hits (no comparable score available).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub relevance_score: Option<f32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub ids: Option<PaperIds>,
    #[serde(rename = "match", default, skip_serializing_if = "Option::is_none")]
    pub match_info: Option<MatchInfo>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub access: Option<AccessInfo>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub work_type: Option<WorkType>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub isbn: Option<String>,
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub next: Vec<String>,
}

impl PaperHit {
    /// Construct a hit with enrichment fields left empty (filled later by search).
    #[allow(clippy::too_many_arguments)]
    pub fn new(
        source: PaperSource,
        title: String,
        authors: Vec<String>,
        year: Option<String>,
        doi: Option<String>,
        arxiv_id: Option<String>,
        pmid: Option<String>,
        abstract_note: Option<String>,
        url: Option<String>,
        pdf_url: Option<String>,
        oa_pdf_url: Option<String>,
        venue: Option<String>,
        citation_count: Option<u32>,
    ) -> Self {
        Self {
            hit_id: None,
            source,
            title,
            truncation: None,
            authors,
            year,
            doi,
            arxiv_id,
            pmid,
            abstract_note,
            url,
            pdf_url,
            oa_pdf_url,
            venue,
            citation_count,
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
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, schemars::JsonSchema)]
pub struct SearchPapersResult {
    pub query: String,
    /// Count of the merged bounded candidate set, not a source-wide total.
    pub total_count: u32,
    pub count_kind: CountKind,
    pub offset: u32,
    pub limit: u32,
    pub has_more: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub next_offset: Option<u32>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub detail: Option<SearchDetail>,
    pub hits: Vec<PaperHit>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub diagnostics: Option<SearchDiagnostics>,
}

impl SearchPapersResult {
    /// Project the default search result to the compact agent wire contract.
    ///
    /// The service keeps complete hits so ranking, cache handoff, and Rust
    /// callers can still use their metadata. CLI and MCP invoke this only at
    /// their serialization boundary.
    pub fn agent_output(&self) -> Self {
        if self
            .detail
            .is_some_and(|detail| detail != SearchDetail::Compact)
        {
            return self.clone();
        }

        let mut output = self.clone();
        output.detail = None;
        for hit in &mut output.hits {
            hit.doi = None;
            hit.arxiv_id = None;
            hit.pmid = None;
            hit.abstract_note = None;
            hit.url = None;
            hit.pdf_url = None;
            hit.oa_pdf_url = None;
            hit.venue = None;
            hit.citation_count = None;
            hit.cache = None;
            hit.relevance_score = None;
        }
        output
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CachedPaperSummary {
    pub paper_id: String,
    pub cached: bool,
    pub has_full_text: bool,
    #[serde(default)]
    pub yams_indexed: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize, Eq, PartialEq, schemars::JsonSchema)]
pub struct CachedPaperDetail {
    pub paper_id: String,
    pub title: String,
    pub authors: Vec<String>,
    pub year: Option<String>,
    pub doi: Option<String>,
    pub arxiv_id: Option<String>,
    pub venue: Option<String>,
    pub abstract_note: Option<String>,
    pub source_url: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub isbn: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub work_type: Option<String>,
    pub stored_path: String,
    pub mime: String,
    pub yams_hash: Option<String>,
    pub has_full_text: bool,
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Every variant: serde and clap agree on the canonical name, the name
    /// round-trips through both, and every clap alias is also a serde alias.
    fn assert_wire_names_agree<T>()
    where
        T: clap::ValueEnum + Serialize + serde::de::DeserializeOwned + PartialEq + std::fmt::Debug,
    {
        for variant in T::value_variants() {
            let wire = serde_json::to_value(variant).unwrap();
            let wire = wire.as_str().expect("unit variant serializes as string");
            let possible = variant.to_possible_value().expect("variant not skipped");
            assert_eq!(
                possible.get_name(),
                wire,
                "clap/serde name mismatch for {variant:?}"
            );
            assert_eq!(&T::from_str(wire, false).unwrap(), variant);
            for name in possible.get_name_and_aliases() {
                let parsed: T = serde_json::from_value(serde_json::Value::from(name))
                    .unwrap_or_else(|e| panic!("serde rejects clap name {name:?}: {e}"));
                assert_eq!(&parsed, variant, "alias {name:?}");
            }
        }
    }

    #[test]
    fn wire_enums_agree_between_serde_and_clap() {
        assert_wire_names_agree::<PaperSource>();
        assert_wire_names_agree::<WorkType>();
        assert_wire_names_agree::<SearchDetail>();
        assert_wire_names_agree::<SearchCacheMode>();
    }

    #[test]
    fn work_type_as_str_round_trips() {
        for variant in <WorkType as clap::ValueEnum>::value_variants() {
            assert_eq!(WorkType::parse(variant.as_str()), Some(*variant));
            assert_eq!(
                serde_json::to_value(variant).unwrap(),
                serde_json::Value::from(variant.as_str())
            );
        }
    }

    #[test]
    fn normalized_limit_clamps_to_valid_range() {
        assert_eq!(
            SearchItemsQuery {
                limit: 999,
                ..SearchItemsQuery::default()
            }
            .normalized()
            .limit,
            100
        );
        assert_eq!(
            SearchItemsQuery {
                limit: 5,
                ..SearchItemsQuery::default()
            }
            .normalized()
            .limit,
            5
        );
    }

    #[test]
    fn collection_query_limit_clamps_to_valid_range() {
        assert_eq!(
            ListCollectionsQuery {
                limit: 0,
                ..ListCollectionsQuery::default()
            }
            .normalized()
            .limit,
            1
        );
        assert_eq!(
            ListCollectionsQuery {
                limit: 1000,
                ..ListCollectionsQuery::default()
            }
            .normalized()
            .limit,
            100
        );
    }

    #[test]
    fn paper_source_deserializes_advertised_aliases() {
        fn parse(s: &str) -> PaperSource {
            serde_json::from_str(&format!("\"{s}\"")).expect("valid PaperSource alias")
        }

        assert_eq!(parse("openalex"), PaperSource::OpenAlex);
        assert_eq!(parse("open_alex"), PaperSource::OpenAlex);
        assert_eq!(parse("oa"), PaperSource::OpenAlex);

        assert_eq!(parse("research"), PaperSource::Research);
        assert_eq!(parse("yams"), PaperSource::Research);

        assert_eq!(parse("openreview"), PaperSource::OpenReview);
        assert_eq!(parse("open_review"), PaperSource::OpenReview);
        assert_eq!(parse("or"), PaperSource::OpenReview);

        assert_eq!(parse("scholarapi"), PaperSource::ScholarApi);
        assert_eq!(parse("scholar_api"), PaperSource::ScholarApi);
        assert_eq!(parse("scholar"), PaperSource::ScholarApi);

        assert_eq!(parse("hugging_face"), PaperSource::HuggingFace);
        assert_eq!(parse("huggingface"), PaperSource::HuggingFace);
        assert_eq!(parse("hf"), PaperSource::HuggingFace);

        assert_eq!(parse("semantic_scholar"), PaperSource::SemanticScholar);
        assert_eq!(parse("semanticscholar"), PaperSource::SemanticScholar);
        assert_eq!(parse("s2"), PaperSource::SemanticScholar);

        assert_eq!(parse("europe_pmc"), PaperSource::EuropePmc);
        assert_eq!(parse("europepmc"), PaperSource::EuropePmc);
        assert_eq!(parse("epmc"), PaperSource::EuropePmc);

        assert_eq!(parse("ads"), PaperSource::Ads);
        assert_eq!(parse("nasa_ads"), PaperSource::Ads);

        assert_eq!(parse("pubmed"), PaperSource::Pubmed);
        assert_eq!(parse("pm"), PaperSource::Pubmed);
    }

    #[test]
    fn paper_source_serializes_to_canonical_wire_names() {
        assert_eq!(
            serde_json::to_string(&PaperSource::Research).unwrap(),
            "\"research\""
        );
        assert_eq!(
            serde_json::to_string(&PaperSource::OpenAlex).unwrap(),
            "\"openalex\""
        );
        assert_eq!(
            serde_json::to_string(&PaperSource::OpenReview).unwrap(),
            "\"openreview\""
        );
        assert_eq!(
            serde_json::to_string(&PaperSource::ScholarApi).unwrap(),
            "\"scholarapi\""
        );
    }

    #[test]
    fn item_write_request_defaults_empty_collections() {
        let item: ItemWriteRequest =
            serde_json::from_str(r#"{"item_type":"journalArticle","title":"T"}"#).unwrap();
        assert!(item.creators.is_empty());
        assert!(item.tags.is_empty());
        assert!(item.collections.is_empty());
    }

    #[test]
    fn item_update_request_defaults_clear_parent_false() {
        let item: ItemUpdateRequest =
            serde_json::from_str(r#"{"key":"ABCD1234","title":"T"}"#).unwrap();
        assert!(!item.clear_parent);
    }

    #[test]
    fn normalized_limit_zero_becomes_default_ten() {
        assert_eq!(
            SearchItemsQuery {
                limit: 0,
                ..SearchItemsQuery::default()
            }
            .normalized()
            .limit,
            10
        );
    }
}
