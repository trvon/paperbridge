use crate::models::{PaperSource, SearchCacheMode, SearchDetail};
use clap::{Parser, Subcommand, ValueEnum};

#[derive(Debug, Parser)]
#[command(
    name = "paperbridge",
    version,
    about = "Paperbridge MCP + CLI for paper discovery and reading"
)]
pub struct Cli {
    /// Print structured command results as JSON
    #[arg(long, global = true)]
    pub json: bool,

    #[command(subcommand)]
    pub command: Option<Command>,
}

#[derive(Debug, Subcommand)]
pub enum Command {
    /// Run MCP server over stdio transport
    Serve {
        /// Tool surface: full (compatible default) or six-tool discovery/read core
        #[arg(long, value_enum, default_value_t = crate::server::McpProfile::Full)]
        profile: crate::server::McpProfile,
    },

    /// Generate shell completion script to stdout
    Completions {
        /// Target shell
        #[arg(value_enum)]
        shell: clap_complete::Shell,
    },

    /// Show active backend mode, capabilities, and config health
    Status,

    /// Config helpers: init, get, set, validate, resolve-user-id, snippet
    Config {
        #[command(subcommand)]
        action: ConfigAction,
    },

    /// Read local Zotero library: query, collections, read, read-search
    Library {
        #[command(subcommand)]
        action: LibraryAction,
    },

    /// Write Zotero items: create, update, delete, validate
    Item {
        #[command(subcommand)]
        action: ItemAction,
    },

    /// Write Zotero collections: create, update, delete
    Collection {
        #[command(subcommand)]
        action: CollectionAction,
    },

    /// Start, stop, or inspect the dedicated Chrome that `papers fetch` drives
    #[command(
        after_help = "The institutional session lives in the Chrome profile directory. `start` sets that profile to \"Continue where you left off\", so the proxy's session cookie survives closing the browser.\nPaperbridge never reads, stores, or prints a cookie value or a credential.\n\nExamples:\n  paperbridge browser start            # sign in to your institution in the window that opens\n  paperbridge browser status\n  paperbridge papers fetch --doi 10.1145/3460120.3484766\n  paperbridge browser stop\n  paperbridge papers fetch --doi-file dois.txt --launch-browser --headless"
    )]
    Browser {
        #[command(subcommand)]
        action: BrowserAction,
    },

    /// Search, resolve, and inspect papers
    Papers {
        #[command(subcommand)]
        action: PapersAction,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge papers structure' or 'paperbridge papers query' instead."
    )]
    Paper {
        #[command(subcommand)]
        action: PaperAction,
    },

    /// Manage Paperseed local corpus and seed manifests
    Paperseed {
        #[command(subcommand)]
        action: PaperseedAction,
    },

    /// Print the agent operating guide (same content served over MCP as the `paperbridge_skill` prompt)
    Skill,

    /// Update paperbridge to the latest version via npm
    Update,

    // ---------- Hidden legacy aliases (removal targeted for 0.4.0) ----------
    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge status' instead."
    )]
    BackendInfo,

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge library query' instead."
    )]
    Query {
        #[arg(short = 'q', long)]
        q: Option<String>,
        #[arg(long)]
        qmode: Option<String>,
        #[arg(long)]
        item_type: Option<String>,
        #[arg(long)]
        tag: Option<String>,
        #[arg(long)]
        limit: Option<u32>,
        #[arg(long)]
        start: Option<u32>,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge library collections' instead."
    )]
    Collections {
        #[arg(long)]
        top_only: bool,
        #[arg(long)]
        limit: Option<u32>,
        #[arg(long)]
        start: Option<u32>,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge library read' instead."
    )]
    Read {
        #[arg(long)]
        item_key: String,
        #[arg(long)]
        attachment_key: Option<String>,
        #[arg(long)]
        max_chars_per_chunk: Option<usize>,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge library read-search' instead."
    )]
    ReadSearch {
        #[arg(short = 'q', long)]
        q: String,
        #[arg(long)]
        qmode: Option<String>,
        #[arg(long)]
        item_type: Option<String>,
        #[arg(long)]
        tag: Option<String>,
        #[arg(long)]
        result_index: Option<usize>,
        #[arg(long)]
        search_limit: Option<u32>,
        #[arg(long)]
        max_chars_per_chunk: Option<usize>,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge collection create' instead."
    )]
    CreateCollection {
        #[arg(long)]
        name: String,
        #[arg(long)]
        parent_collection: Option<String>,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge papers resolve-doi' instead."
    )]
    ResolveDoi {
        #[arg(long)]
        doi: String,
        /// Emit a formatted BibTeX entry instead of metadata output
        #[arg(long)]
        bibtex: bool,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge item validate' instead."
    )]
    ValidateItem {
        #[arg(long)]
        file: String,
        #[arg(long)]
        online: bool,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge item create' instead."
    )]
    CreateItem {
        #[arg(long)]
        file: String,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge collection update' instead."
    )]
    UpdateCollection {
        #[arg(long)]
        file: String,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge item update' instead."
    )]
    UpdateItem {
        #[arg(long)]
        file: String,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge collection delete' instead."
    )]
    DeleteCollection {
        #[arg(long)]
        file: String,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge item delete' instead."
    )]
    DeleteItem {
        #[arg(long)]
        file: String,
    },

    #[command(
        hide = true,
        after_help = "Deprecated. Use 'paperbridge papers search' instead."
    )]
    SearchPapers {
        #[arg(short = 'q', long, value_name = "Q", required_unless_present = "query")]
        q: Option<String>,
        #[arg(value_name = "QUERY")]
        query: Option<String>,
        #[arg(long)]
        limit: Option<u32>,
        #[arg(long, value_enum, value_delimiter = ',')]
        sources: Option<Vec<PaperSource>>,
        #[arg(long)]
        timeout_ms: Option<u64>,
        #[arg(long, value_enum)]
        cache: Option<SearchCacheMode>,
    },
}

// ---------- Canonical domain subcommands ----------

#[derive(Debug, Subcommand)]
pub enum LibraryAction {
    /// Search items in the local Zotero library
    Query {
        /// Quick search query
        #[arg(short = 'q', long = "query", visible_alias = "q")]
        q: Option<String>,
        /// Query mode (e.g. titleCreatorYear, everything)
        #[arg(long)]
        qmode: Option<String>,
        /// Item type filter (e.g. journalArticle)
        #[arg(long)]
        item_type: Option<String>,
        /// Tag filter
        #[arg(long)]
        tag: Option<String>,
        /// Page size (1-100, default 10)
        #[arg(long)]
        limit: Option<u32>,
        /// Pagination offset (alias: --start)
        #[arg(long, visible_alias = "start")]
        offset: Option<u32>,
    },
    /// List Zotero collections
    Collections {
        /// If true, list only top-level collections
        #[arg(long)]
        top_only: bool,
        /// Page size (1-100, default 10)
        #[arg(long)]
        limit: Option<u32>,
        /// Pagination offset (alias: --start)
        #[arg(long, visible_alias = "start")]
        offset: Option<u32>,
    },
    /// Prepare one item for read-aloud and print Vox-ready chunks
    Read {
        /// Zotero item key
        #[arg(long)]
        item_key: String,
        /// Optional specific attachment key
        #[arg(long)]
        attachment_key: Option<String>,
        /// Max chars per chunk (default 1200)
        #[arg(long)]
        max_chars_per_chunk: Option<usize>,
    },
    /// Search the library then prepare the selected result for read-aloud
    ReadSearch {
        /// Search query
        #[arg(short = 'q', long)]
        q: String,
        /// Query mode (e.g. titleCreatorYear, everything)
        #[arg(long)]
        qmode: Option<String>,
        /// Item type filter
        #[arg(long)]
        item_type: Option<String>,
        /// Tag filter
        #[arg(long)]
        tag: Option<String>,
        /// 0-based search result index (default 0)
        #[arg(long)]
        result_index: Option<usize>,
        /// Number of search results to inspect (default 5)
        #[arg(long)]
        search_limit: Option<u32>,
        /// Max chars per chunk (default 1200)
        #[arg(long)]
        max_chars_per_chunk: Option<usize>,
    },
}

#[derive(Debug, Subcommand)]
pub enum ItemAction {
    /// Validate an item payload JSON file (optionally cross-check DOI with Crossref)
    Validate {
        /// Path to JSON file matching ItemWriteRequest
        #[arg(long)]
        file: String,
        /// Also validate DOI against Crossref (slower, requires network)
        #[arg(long)]
        online: bool,
    },
    /// Create an item from a JSON payload file
    Create {
        /// Path to JSON file matching ItemWriteRequest
        #[arg(long)]
        file: String,
    },
    /// Update an item from a JSON payload file (requires key + version)
    Update {
        /// Path to JSON file matching ItemUpdateRequest
        #[arg(long)]
        file: String,
    },
    /// Delete an item from a JSON payload file (requires key + version)
    Delete {
        /// Path to JSON file matching DeleteItemRequest
        #[arg(long)]
        file: String,
    },
}

#[derive(Debug, Subcommand)]
pub enum CollectionAction {
    /// Create a collection
    Create {
        /// Collection name
        #[arg(long)]
        name: String,
        /// Optional parent collection key
        #[arg(long)]
        parent_collection: Option<String>,
    },
    /// Update a collection from a JSON payload file
    Update {
        /// Path to JSON file matching CollectionUpdateRequest
        #[arg(long)]
        file: String,
    },
    /// Delete a collection from a JSON payload file
    Delete {
        /// Path to JSON file matching DeleteCollectionRequest
        #[arg(long)]
        file: String,
    },
}

#[derive(Debug, Subcommand)]
pub enum PapersAction {
    /// Search the YAMS research workspace, Paperseed cache, and external paper indexes
    Search {
        /// Free-text search query
        #[arg(
            short = 'q',
            long = "query",
            visible_alias = "q",
            value_name = "QUERY",
            required_unless_present = "positional_query"
        )]
        q: Option<String>,
        /// Free-text search query (positional shorthand for --query)
        #[arg(value_name = "QUERY")]
        positional_query: Option<String>,
        /// Fixed candidate prefix per source (default 10, max 200); restart pagination to broaden
        #[arg(long = "per-source", value_parser = clap::value_parser!(u32).range(1..=200))]
        per_source: Option<u32>,
        /// Subset of sources (comma-separated); default is all enabled
        #[arg(long, value_enum, value_delimiter = ',')]
        sources: Option<Vec<PaperSource>>,
        /// Per-source timeout in milliseconds (default 8000)
        #[arg(long)]
        timeout_ms: Option<u64>,
        /// Local Paperseed cache behavior (default auto; --sources paperseed implies only)
        #[arg(long, value_enum)]
        cache: Option<SearchCacheMode>,
        /// Zero-based pagination offset (default 0)
        #[arg(long)]
        offset: Option<u32>,
        /// Page size (default 10, max 50). Alias: --max-results
        #[arg(long, visible_alias = "max-results", value_parser = clap::value_parser!(u32).range(1..=50))]
        limit: Option<u32>,
        /// compact (default) or full (include abstracts)
        #[arg(long, value_enum)]
        detail: Option<SearchDetail>,
        /// Abstract cap for --detail full (default 280; 0 means unlimited)
        #[arg(long)]
        abstract_max_chars: Option<usize>,
        /// Append a structured JSONL search-audit record to this file
        #[arg(long, value_name = "FILE")]
        audit_jsonl: Option<String>,
        /// Log the search-audit JSONL record into the local YAMS store
        #[arg(long)]
        log_yams: bool,
    },
    /// Open a paper by hit_id / DOI / arXiv / research hash / Zotero key / cache id
    Open {
        /// hit_id from papers search (research:…, arxiv:…, doi:…, paperseed:…, url:…)
        #[arg(long)]
        hit_id: Option<String>,
        /// DOI
        #[arg(long)]
        doi: Option<String>,
        /// arXiv id
        #[arg(long)]
        arxiv_id: Option<String>,
        /// ISBN of book to open
        #[arg(long)]
        isbn: Option<String>,
        /// Chapter number to open (requires want to include chapter, fulltext, or chunks)
        #[arg(long)]
        chapter: Option<u32>,
        /// Zotero item key
        #[arg(long)]
        item_key: Option<String>,
        /// Paperseed paper id
        #[arg(long)]
        paper_id: Option<String>,
        /// Zotero attachment key
        #[arg(long)]
        attachment_key: Option<String>,
        /// Direct HTTP(S) paper or PDF URL
        #[arg(long)]
        url: Option<String>,
        /// Comma-separated: metadata,fulltext,structure,chunks,toc,chapter (default metadata)
        #[arg(long, value_delimiter = ',', value_parser = ["metadata", "fulltext", "structure", "chunks", "toc", "chapter"])]
        want: Option<Vec<String>>,
        /// Content character budget per requested view (default 8000, max 32000)
        #[arg(long)]
        max_chars: Option<usize>,
        /// UTF-8 byte offset for fulltext/chunks or a selected structure string (default 0)
        #[arg(long)]
        offset: Option<usize>,
        /// Structure selector when want includes structure
        #[arg(long)]
        selector: Option<String>,
    },
    /// List works a paper cites (cached in the citation store; OpenAlex, then Semantic Scholar)
    Refs {
        #[command(flatten)]
        args: CitationArgs,
        /// Also return citation contexts and intents (Semantic Scholar; needs its API key)
        #[arg(long, value_enum, value_delimiter = ',')]
        include: Vec<CitationInclude>,
    },
    /// List works citing a paper (resumable across calls; OpenAlex, then Semantic Scholar)
    CitedBy {
        #[command(flatten)]
        args: CitationArgs,
        /// Also return citation contexts and intents (Semantic Scholar; needs its API key)
        #[arg(long, value_enum, value_delimiter = ',')]
        include: Vec<CitationInclude>,
    },
    /// List works OpenAlex considers related to a paper (not citations)
    Related {
        #[command(flatten)]
        args: CitationArgs,
    },
    /// Resolve a DOI via Crossref
    ResolveDoi {
        /// DOI to resolve (e.g. 10.1038/nature12373)
        #[arg(long)]
        doi: String,
        /// Emit a formatted BibTeX entry instead of metadata output
        #[arg(long)]
        bibtex: bool,
    },
    /// Check institutional holdings and open the best route in the default browser
    Access {
        /// DOI to resolve before selecting an access route
        #[arg(long, conflicts_with = "url", required_unless_present = "url")]
        doi: Option<String>,
        /// Publisher, article, or PDF URL to route
        #[arg(long, conflicts_with = "doi", required_unless_present = "doi")]
        url: Option<String>,
        /// Resolve access without opening a browser
        #[arg(long)]
        no_open: bool,
        /// Browser command to open the route with (overrides browser_command and $BROWSER)
        #[arg(long, value_name = "CMD", conflicts_with = "no_open")]
        browser: Option<String>,
    },
    /// Fetch a paper's PDF through your signed-in Chrome and ingest it under its DOI
    #[command(
        after_help = "Start Chrome yourself first, with a dedicated profile, and sign in to your institution there:\n  google-chrome-stable --remote-debugging-port=9222 --no-first-run --no-default-browser-check --user-data-dir=\"$HOME/.local/share/paperbridge/chrome-profile\"\n\nKeep that Chrome window open while you fetch: closing it ends the DevTools endpoint and may end the sign-in.\nPaperbridge stores no username, password, or cookie; the session stays in that browser profile.\n\nExamples:\n  paperbridge papers fetch --doi 10.1145/3460120.3484766\n  paperbridge papers fetch --doi-file dois.txt --out ~/papers"
    )]
    Fetch {
        /// DOI of the paper to fetch
        #[arg(
            long,
            conflicts_with = "doi_file",
            required_unless_present = "doi_file"
        )]
        doi: Option<String>,
        /// File of DOIs, one per line (# comments allowed); prints one JSON line per paper
        #[arg(long, value_name = "FILE")]
        doi_file: Option<String>,
        /// Chrome DevTools endpoint of the browser you launched (loopback only)
        #[arg(long, value_name = "URL", default_value = "http://127.0.0.1:9222")]
        cdp_url: String,
        /// Save the PDF without adding it to the Paperseed corpus
        #[arg(long)]
        no_ingest: bool,
        /// Directory that keeps a copy of the PDF (default with --no-ingest: current directory)
        #[arg(long, value_name = "DIR")]
        out: Option<String>,
        /// Fetch again even when the corpus already has full text for the DOI
        #[arg(long)]
        force: bool,
        /// Seconds to wait between papers when using --doi-file
        #[arg(long, value_name = "SECS", default_value_t = 5, value_parser = clap::value_parser!(u64).range(1..=600))]
        delay_secs: u64,
        /// Start Chrome on the Paperbridge profile if none answers at --cdp-url, and close it afterwards
        #[arg(long)]
        launch_browser: bool,
        /// With --launch-browser: run Chrome without a window (sign in once without this first)
        #[arg(long, requires = "launch_browser")]
        headless: bool,
        /// With --launch-browser: leave the started Chrome running
        #[arg(long, requires = "launch_browser")]
        keep_browser: bool,
    },
    /// Fetch the full paper structure for a Zotero item or cached paper
    Structure {
        /// Zotero item key or cached paper id
        #[arg(long)]
        key: String,
        /// Optional attachment key override
        #[arg(long)]
        attachment: Option<String>,
    },
    /// Query a paper's structure (--selector) or extract page-anchored verbatim snippets (--snippet / --page)
    Query {
        /// Zotero item key or cached paper id
        #[arg(long)]
        key: String,
        /// Dotted-path selector (e.g. "metadata.title", "sections[0].heading")
        #[arg(
            long,
            required_unless_present_any = ["snippet", "page"],
            conflicts_with_all = ["snippet", "page", "context_chars", "max_snippets", "case_sensitive"]
        )]
        selector: Option<String>,
        /// Extract page-anchored verbatim snippets matching this text
        #[arg(long, visible_alias = "verbatim", value_name = "TEXT")]
        snippet: Option<String>,
        /// 1-based page number to filter snippets (or return full verbatim page text when --snippet is omitted)
        #[arg(long, value_name = "N", value_parser = clap::value_parser!(u32).range(1..))]
        page: Option<u32>,
        /// Characters of verbatim context before and after each match (default 160, max 4000)
        #[arg(long, value_name = "CHARS", value_parser = clap::value_parser!(u32).range(0..=4000))]
        context_chars: Option<u32>,
        /// Maximum number of snippets to return (default 10, max 100)
        #[arg(long, value_name = "N", value_parser = clap::value_parser!(u32).range(1..=100))]
        max_snippets: Option<u32>,
        /// Match --snippet with case sensitivity
        #[arg(long)]
        case_sensitive: bool,
        /// Optional attachment key override
        #[arg(long)]
        attachment: Option<String>,
    },
    /// Generate a deterministic SKILL.md scaffold from a paper's structure
    Skill {
        /// Zotero item key or cached paper id
        #[arg(long)]
        key: String,
        /// Optional attachment key override
        #[arg(long)]
        attachment: Option<String>,
    },
}

/// Target and paging shared by `papers refs|cited-by|related`.
#[derive(Debug, clap::Args)]
pub struct CitationArgs {
    /// hit_id (doi:…, arxiv:…, pmid:…, url:https://openalex.org/W…) or a bare DOI / arXiv id
    #[arg(value_name = "ID")]
    pub id: String,
    /// Page size (default 10, max 25)
    #[arg(long, value_parser = clap::value_parser!(u32).range(1..=25))]
    pub limit: Option<u32>,
    /// Zero-based offset into the list (default 0); use next_offset to continue
    #[arg(long)]
    pub offset: Option<u32>,
    /// Refetch from the sources instead of using the cached list (starts a new generation)
    #[arg(long)]
    pub refresh: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, ValueEnum)]
pub enum CitationInclude {
    /// Citation contexts, intents and influence flags
    Contexts,
}

#[derive(Debug, Subcommand)]
pub enum PaperAction {
    /// Fetch the full paper structure for a Zotero item
    Structure {
        /// Zotero item key
        #[arg(long)]
        key: String,
        /// Optional attachment key override
        #[arg(long)]
        attachment: Option<String>,
    },
    /// Evaluate a dotted-path selector against a paper's structure
    Query {
        /// Zotero item key
        #[arg(long)]
        key: String,
        /// Dotted-path selector (e.g. "metadata.title", "sections[0].heading")
        #[arg(long)]
        selector: String,
        /// Optional attachment key override
        #[arg(long)]
        attachment: Option<String>,
    },
}

#[derive(Debug, Subcommand)]
pub enum PaperseedAction {
    /// Manage the local Paperseed corpus
    Corpus {
        #[command(subcommand)]
        action: PaperseedCorpusAction,
    },

    /// Manage license-gated seed manifests
    Seed {
        #[command(subcommand)]
        action: PaperseedSeedAction,
    },
}

#[derive(Debug, Subcommand)]
pub enum BrowserAction {
    /// Start Chrome on the dedicated profile with session restore enabled
    Start {
        /// DevTools endpoint to open (loopback only)
        #[arg(long, value_name = "URL", default_value = "http://127.0.0.1:9222")]
        cdp_url: String,
        /// Chrome profile directory (default: the Paperbridge profile in your data directory)
        #[arg(long, value_name = "DIR")]
        profile: Option<String>,
        /// Chrome command (default: browser_command if it is Chrome, else google-chrome-stable)
        #[arg(long, value_name = "CMD")]
        chrome: Option<String>,
        /// Run without a window (sign in once without this first)
        #[arg(long)]
        headless: bool,
    },
    /// Close the Chrome running on the Paperbridge profile cleanly, so its cookies are saved
    Stop {
        /// DevTools endpoint of the browser to close (loopback only)
        #[arg(long, value_name = "URL", default_value = "http://127.0.0.1:9222")]
        cdp_url: String,
        /// Chrome profile directory; only the Chrome running on it is closed
        #[arg(long, value_name = "DIR")]
        profile: Option<String>,
        /// Report what would be closed without closing it
        #[arg(long)]
        dry_run: bool,
    },
    /// Report the endpoint, the profile, session restore, and gateway cookie counts (never values)
    Status {
        /// DevTools endpoint to inspect (loopback only)
        #[arg(long, value_name = "URL", default_value = "http://127.0.0.1:9222")]
        cdp_url: String,
        /// Chrome profile directory
        #[arg(long, value_name = "DIR")]
        profile: Option<String>,
    },
}

#[derive(Debug, Subcommand)]
pub enum PaperseedCorpusAction {
    /// Show Paperseed corpus status using Paperbridge config
    Status,

    /// List papers in the local Paperseed corpus
    List,

    /// Show one cached paper by exact id or unique hash prefix
    Show {
        /// Local paper id or unique content-hash prefix
        id: String,
    },

    /// Remove one cached paper and its stored file
    Remove {
        /// Local paper id or unique content-hash prefix
        id: String,
    },

    /// Import a PDF/text file that the user has rights to store locally
    Import {
        /// File path to import
        file: String,
        /// Optional title override
        #[arg(long)]
        title: Option<String>,
        /// Optional license, e.g. cc-by, cc0, public-domain, user-owned-private
        #[arg(long)]
        license: Option<String>,
        /// Defer full-text extraction until first read
        #[arg(long)]
        no_fulltext: bool,
    },

    /// Ingest Paperbridge/Zotero-style metadata plus an authorized local file
    Ingest {
        /// Paperbridge/Zotero-style JSON metadata file
        #[arg(long)]
        metadata: String,
        /// Authorized local PDF/text file to store
        #[arg(long)]
        file: String,
        /// License override
        #[arg(long)]
        license: Option<String>,
        /// Defer full-text extraction until first read
        #[arg(long)]
        no_fulltext: bool,
    },

    /// Search the local Paperseed full-text corpus
    Query {
        /// Local full-text query
        #[arg(short = 'q', long)]
        q: String,
    },

    /// Export the local Paperseed corpus (BibTeX by default; use --json for JSON)
    Export {
        /// Export format override (JSON also requires the global --json flag)
        #[arg(long, value_enum)]
        format: Option<PaperseedExportFormat>,
    },

    /// Rebuild the Paperseed search index from corpus metadata and text blobs
    Reindex,
}

#[derive(Debug, Subcommand)]
pub enum PaperseedSeedAction {
    /// Check whether a corpus paper may be seeded
    Check {
        /// Local paper id or content hash
        #[arg(long)]
        paper_id: String,
    },

    /// Create a license-gated seed manifest
    Create {
        /// Local paper id or content hash
        #[arg(long)]
        paper_id: String,
    },
}

#[derive(Debug, Clone, Copy, ValueEnum, Eq, PartialEq)]
pub enum PaperseedExportFormat {
    Json,
    Bibtex,
}

#[derive(Debug, Clone, Copy, ValueEnum, Eq, PartialEq)]
pub enum SnippetTarget {
    Opencode,
    Claude,
    Pi,
}

#[derive(Debug, Subcommand)]
pub enum ConfigAction {
    /// Print resolved config file path
    Path,
    /// Initialize config file (writes defaults unless --interactive)
    Init {
        /// Overwrite existing config file
        #[arg(long)]
        force: bool,
        /// Prompt for key settings interactively
        #[arg(long)]
        interactive: bool,
    },
    /// Validate loaded config and print safe values
    Validate,
    /// Diagnose config drift, risky defaults, and Paperseed corpus/P2P settings
    Doctor {
        /// Print all checks, including informational advanced/setup hints
        #[arg(long)]
        verbose: bool,
        /// Interactively add missing important config values
        #[arg(long)]
        setup: bool,
    },
    /// Get one config key or print all safe values
    Get {
        /// Optional config key
        key: Option<String>,
        /// Print sensitive values (api_key, hf_token, semantic_scholar_api_key) verbatim instead of redacting
        #[arg(long)]
        show_secret: bool,
    },
    /// Set one config key/value in config.toml
    Set {
        /// Config key to update
        key: String,
        /// Config value to write
        value: String,
    },
    /// Resolve username/login to numeric Zotero user ID
    ResolveUserId {
        /// Username or numeric user ID
        #[arg(long)]
        login: String,
        /// Optional API key override (otherwise uses config value)
        #[arg(long)]
        api_key: Option<String>,
        /// Optional API base override (otherwise uses config/default)
        #[arg(long)]
        api_base: Option<String>,
    },
    /// Print client configuration snippet
    Snippet {
        /// Target client for snippet output
        #[arg(long, value_enum)]
        target: SnippetTarget,
        /// Optional absolute binary path override
        #[arg(long)]
        binary_path: Option<String>,
    },
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_serve() {
        let cli = Cli::try_parse_from(["paperbridge", "serve"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Serve {
                profile: crate::server::McpProfile::Full
            })
        ));
        let core = Cli::try_parse_from(["paperbridge", "serve", "--profile", "core"]).unwrap();
        assert!(matches!(
            core.command,
            Some(Command::Serve {
                profile: crate::server::McpProfile::Core
            })
        ));
        assert!(Cli::try_parse_from(["paperbridge", "serve", "--profile", "invalid"]).is_err());
    }

    #[test]
    fn parse_default_command_none() {
        let cli = Cli::try_parse_from(["paperbridge"]).unwrap();
        assert!(!cli.json);
        assert!(cli.command.is_none());
    }

    #[test]
    fn parse_global_json_before_or_after_subcommands() {
        let before = Cli::try_parse_from([
            "paperbridge",
            "--json",
            "papers",
            "search",
            "--query",
            "attention",
        ])
        .unwrap();
        let after = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "search",
            "--query",
            "attention",
            "--json",
        ])
        .unwrap();
        assert!(before.json);
        assert!(after.json);
    }

    #[test]
    fn parse_config_path() {
        let cli = Cli::try_parse_from(["paperbridge", "config", "path"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::Path
            })
        ));
    }

    #[test]
    fn parse_config_doctor() {
        let cli = Cli::try_parse_from(["paperbridge", "config", "doctor", "--json"]).unwrap();
        assert!(cli.json);
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::Doctor {
                    verbose: false,
                    setup: false,
                }
            })
        ));
    }

    #[test]
    fn parse_paperseed_export_defaults_to_native_output() {
        let cli = Cli::try_parse_from(["paperbridge", "paperseed", "corpus", "export"]).unwrap();
        assert!(!cli.json);
        assert!(matches!(
            cli.command,
            Some(Command::Paperseed {
                action: PaperseedAction::Corpus {
                    action: PaperseedCorpusAction::Export { format: None }
                }
            })
        ));
    }

    #[test]
    fn parse_paperseed_corpus_admin_commands() {
        for args in [
            vec!["paperbridge", "paperseed", "corpus", "list"],
            vec!["paperbridge", "paperseed", "corpus", "show", "abc123"],
            vec!["paperbridge", "paperseed", "corpus", "remove", "abc123"],
            vec!["paperbridge", "paperseed", "corpus", "reindex"],
        ] {
            Cli::try_parse_from(args).expect("paperseed corpus command should parse");
        }
    }

    #[test]
    fn parse_canonical_library_query() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "library",
            "query",
            "-q",
            "vision transformers",
            "--limit",
            "10",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Library {
                action: LibraryAction::Query {
                    limit: Some(10),
                    ..
                }
            })
        ));
    }

    #[test]
    fn parse_canonical_item_create() {
        let cli =
            Cli::try_parse_from(["paperbridge", "item", "create", "--file", "item.json"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Item {
                action: ItemAction::Create { .. }
            })
        ));
    }

    #[test]
    fn parse_canonical_papers_search_with_value_enum() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "search",
            "-q",
            "attention",
            "--sources",
            "arxiv,crossref",
            "--cache",
            "off",
        ])
        .unwrap();
        match cli.command {
            Some(Command::Papers {
                action:
                    PapersAction::Search {
                        q, sources, cache, ..
                    },
            }) => {
                assert_eq!(q.as_deref(), Some("attention"));
                let s = sources.expect("sources parsed");
                assert_eq!(s, vec![PaperSource::Arxiv, PaperSource::Crossref]);
                assert_eq!(cache, Some(SearchCacheMode::Off));
            }
            other => panic!("unexpected: {other:?}"),
        }
    }

    #[test]
    fn parse_canonical_papers_search_accepts_positional_query() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "search",
            "implicit feedback skip recommendation systems",
            "--per-source",
            "3",
            "--limit",
            "5",
        ])
        .unwrap();
        match cli.command {
            Some(Command::Papers {
                action:
                    PapersAction::Search {
                        q,
                        positional_query,
                        per_source,
                        limit,
                        ..
                    },
            }) => {
                assert!(q.is_none());
                assert_eq!(
                    positional_query.as_deref(),
                    Some("implicit feedback skip recommendation systems")
                );
                assert_eq!(per_source, Some(3));
                assert_eq!(limit, Some(5));
            }
            other => panic!("unexpected: {other:?}"),
        }
    }

    #[test]
    fn parse_canonical_papers_search_rejects_unknown_source_at_parse_time() {
        let err = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "search",
            "-q",
            "x",
            "--sources",
            "bogus",
        ])
        .unwrap_err();
        assert!(err.to_string().to_lowercase().contains("invalid value"));
    }

    #[test]
    fn parse_canonical_papers_access() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "access",
            "--url",
            "https://example.org/article",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Access {
                    doi: None,
                    url: Some(url),
                    no_open: false,
                    browser: None,
                }
            }) if url == "https://example.org/article"
        ));
    }

    #[test]
    fn parse_papers_access_browser_flag() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "access",
            "--doi",
            "10.1000/example",
            "--browser",
            "google-chrome-stable --new-window",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Access {
                    browser: Some(browser),
                    ..
                }
            }) if browser == "google-chrome-stable --new-window"
        ));
        let err = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "access",
            "--doi",
            "10.1000/example",
            "--no-open",
            "--browser",
            "firefox",
        ])
        .unwrap_err();
        assert_eq!(err.kind(), clap::error::ErrorKind::ArgumentConflict);
    }

    #[test]
    fn parse_papers_fetch_single_and_batch() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "fetch",
            "--doi",
            "10.1145/3460120.3484766",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Fetch {
                    doi: Some(doi),
                    doi_file: None,
                    cdp_url,
                    no_ingest: false,
                    out: None,
                    force: false,
                    delay_secs: 5,
                    launch_browser: false,
                    headless: false,
                    keep_browser: false,
                }
            }) if doi == "10.1145/3460120.3484766" && cdp_url == "http://127.0.0.1:9222"
        ));

        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "fetch",
            "--doi-file",
            "dois.txt",
            "--no-ingest",
            "--out",
            "pdfs",
            "--delay-secs",
            "9",
            "--cdp-url",
            "http://localhost:9333",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Fetch {
                    doi: None,
                    doi_file: Some(file),
                    no_ingest: true,
                    out: Some(out),
                    delay_secs: 9,
                    ..
                }
            }) if file == "dois.txt" && out == "pdfs"
        ));

        for args in [
            vec!["paperbridge", "papers", "fetch"],
            vec![
                "paperbridge",
                "papers",
                "fetch",
                "--doi",
                "10.1/x",
                "--doi-file",
                "f",
            ],
            vec![
                "paperbridge",
                "papers",
                "fetch",
                "--doi",
                "10.1/x",
                "--delay-secs",
                "0",
            ],
        ] {
            assert!(Cli::try_parse_from(args).is_err());
        }
    }

    #[test]
    fn parse_browser_commands_and_fetch_launch_flags() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "browser",
            "start",
            "--headless",
            "--profile",
            "/tmp/p",
            "--chrome",
            "chromium",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Browser {
                action: BrowserAction::Start {
                    cdp_url,
                    profile: Some(profile),
                    chrome: Some(chrome),
                    headless: true,
                }
            }) if cdp_url == "http://127.0.0.1:9222" && profile == "/tmp/p" && chrome == "chromium"
        ));
        for action in ["stop", "status"] {
            assert!(Cli::try_parse_from(["paperbridge", "browser", action]).is_ok());
        }
        assert!(Cli::try_parse_from(["paperbridge", "browser"]).is_err());

        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "fetch",
            "--doi",
            "10.1/x",
            "--launch-browser",
            "--headless",
            "--keep-browser",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Fetch {
                    launch_browser: true,
                    headless: true,
                    keep_browser: true,
                    ..
                }
            })
        ));
        // --headless and --keep-browser only mean something with --launch-browser.
        for flag in ["--headless", "--keep-browser"] {
            assert!(
                Cli::try_parse_from(["paperbridge", "papers", "fetch", "--doi", "10.1/x", flag])
                    .is_err()
            );
        }
    }

    #[test]
    fn parse_canonical_papers_access_no_open() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "access",
            "--doi",
            "10.1000/example",
            "--no-open",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Access {
                    doi: Some(doi),
                    url: None,
                    no_open: true,
                    browser: None,
                }
            }) if doi == "10.1000/example"
        ));
    }

    #[test]
    fn parse_canonical_papers_structure() {
        let cli =
            Cli::try_parse_from(["paperbridge", "papers", "structure", "--key", "ITEMA"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Structure { key, attachment: None }
            }) if key == "ITEMA"
        ));
    }

    #[test]
    fn parse_canonical_papers_query() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "query",
            "--key",
            "ITEMA",
            "--selector",
            "metadata.doi",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Query {
                    key,
                    selector,
                    snippet: None,
                    page: None,
                    context_chars: None,
                    max_snippets: None,
                    case_sensitive: false,
                    attachment: None,
                }
            }) if key == "ITEMA" && selector.as_deref() == Some("metadata.doi")
        ));
    }

    #[test]
    fn parse_papers_query_snippet_and_page_flags() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "query",
            "--key",
            "ITEMA",
            "--snippet",
            "constant-time",
            "--page",
            "3",
            "--context-chars",
            "120",
            "--max-snippets",
            "5",
            "--case-sensitive",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::Query {
                    key,
                    selector: None,
                    snippet,
                    page: Some(3),
                    context_chars: Some(120),
                    max_snippets: Some(5),
                    case_sensitive: true,
                    attachment: None,
                }
            }) if key == "ITEMA" && snippet.as_deref() == Some("constant-time")
        ));

        // --selector and --snippet are mutually exclusive.
        assert!(
            Cli::try_parse_from([
                "paperbridge",
                "papers",
                "query",
                "--key",
                "ITEMA",
                "--selector",
                "metadata.title",
                "--snippet",
                "foo",
            ])
            .is_err()
        );
    }

    #[test]
    fn parse_papers_resolve_doi_bibtex_and_search_audit_flags() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "resolve-doi",
            "--doi",
            "10.1145/3460120.3484766",
            "--bibtex",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Papers {
                action: PapersAction::ResolveDoi { doi, bibtex: true }
            }) if doi == "10.1145/3460120.3484766"
        ));

        let search_cli = Cli::try_parse_from([
            "paperbridge",
            "papers",
            "search",
            "--query",
            "transformers",
            "--audit-jsonl",
            "audit.jsonl",
            "--log-yams",
        ])
        .unwrap();
        assert!(matches!(
            search_cli.command,
            Some(Command::Papers {
                action: PapersAction::Search {
                    audit_jsonl,
                    log_yams: true,
                    ..
                }
            }) if audit_jsonl.as_deref() == Some("audit.jsonl")
        ));
    }

    #[test]
    fn parse_canonical_status() {
        let cli = Cli::try_parse_from(["paperbridge", "status"]).unwrap();
        assert!(matches!(cli.command, Some(Command::Status)));
    }

    #[test]
    fn parse_legacy_query_still_works() {
        let cli = Cli::try_parse_from(["paperbridge", "query", "--q", "foo"]).unwrap();
        assert!(matches!(cli.command, Some(Command::Query { .. })));
    }

    #[test]
    fn parse_legacy_backend_info_still_works() {
        let cli = Cli::try_parse_from(["paperbridge", "backend-info"]).unwrap();
        assert!(matches!(cli.command, Some(Command::BackendInfo)));
    }

    #[test]
    fn parse_legacy_search_papers_still_works_with_value_enum() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "search-papers",
            "--q",
            "x",
            "--sources",
            "arxiv,hf,s2",
        ])
        .unwrap();
        match cli.command {
            Some(Command::SearchPapers { sources, .. }) => {
                let s = sources.expect("sources parsed");
                assert_eq!(
                    s,
                    vec![
                        PaperSource::Arxiv,
                        PaperSource::HuggingFace,
                        PaperSource::SemanticScholar
                    ]
                );
            }
            other => panic!("unexpected: {other:?}"),
        }
    }

    #[test]
    fn parse_hidden_paper_alias_still_works() {
        let cli =
            Cli::try_parse_from(["paperbridge", "paper", "structure", "--key", "ITEMA"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Paper {
                action: PaperAction::Structure { key, attachment: None }
            }) if key == "ITEMA"
        ));
    }

    #[test]
    fn parse_config_snippet() {
        let cli =
            Cli::try_parse_from(["paperbridge", "config", "snippet", "--target", "pi"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::Snippet {
                    target: SnippetTarget::Pi,
                    binary_path: None
                }
            })
        ));
    }

    #[test]
    fn parse_config_init_interactive() {
        let cli =
            Cli::try_parse_from(["paperbridge", "config", "init", "--interactive", "--force"])
                .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::Init {
                    force: true,
                    interactive: true
                }
            })
        ));
    }

    #[test]
    fn parse_config_set() {
        let cli =
            Cli::try_parse_from(["paperbridge", "config", "set", "library_type", "group"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::Set { .. }
            })
        ));
    }

    #[test]
    fn parse_config_get() {
        let cli = Cli::try_parse_from(["paperbridge", "config", "get", "timeout_secs"]).unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::Get { key: Some(_), .. }
            })
        ));
    }

    #[test]
    fn parse_config_resolve_user_id() {
        let cli = Cli::try_parse_from([
            "paperbridge",
            "config",
            "resolve-user-id",
            "--login",
            "nottrevon",
        ])
        .unwrap();
        assert!(matches!(
            cli.command,
            Some(Command::Config {
                action: ConfigAction::ResolveUserId { .. }
            })
        ));
    }
}
