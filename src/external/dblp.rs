use crate::error::{Result, ZoteroMcpError};
use crate::external::send_with_retry;
use crate::models::{PaperHit, PaperSource};
use reqwest::Client;
use serde::Deserialize;
use std::time::Duration;

const DEFAULT_BASE_URL: &str = "https://dblp.org";
const USER_AGENT: &str = "paperbridge/0.1.0 (mailto:paperbridge@users.noreply.github.com)";

#[derive(Clone)]
pub struct DblpClient {
    client: Client,
    base_url: String,
}

impl DblpClient {
    pub fn new(base_url: Option<&str>) -> Self {
        let client = Client::builder()
            .timeout(Duration::from_secs(10))
            .user_agent(USER_AGENT)
            .build()
            .expect("failed to build reqwest client");

        Self {
            client,
            base_url: base_url
                .unwrap_or(DEFAULT_BASE_URL)
                .trim_end_matches('/')
                .to_string(),
        }
    }

    pub async fn search(&self, query: &str, limit: u32) -> Result<Vec<PaperHit>> {
        let trimmed = query.trim();
        if trimmed.is_empty() {
            return Err(ZoteroMcpError::InvalidInput(
                "DBLP search query must not be empty".to_string(),
            ));
        }

        let encoded = urlencoding::encode(trimmed);
        let url = format!(
            "{}/search/publ/api?q={encoded}&format=json&h={limit}",
            self.base_url
        );

        let response = send_with_retry(
            "dblp",
            self.client
                .get(&url)
                .header(reqwest::header::ACCEPT, "application/json"),
        )
        .await?;
        let status = response.status();
        let content_type = response
            .headers()
            .get(reqwest::header::CONTENT_TYPE)
            .and_then(|v| v.to_str().ok())
            .unwrap_or("")
            .to_ascii_lowercase();
        let body = response.text().await?;

        if is_bot_challenge(status, &content_type, &body) {
            return Err(ZoteroMcpError::Api {
                status: status.as_u16(),
                message: format!(
                    "DBLP blocked automated request with anti-bot challenge (HTTP {})",
                    status.as_u16()
                ),
            });
        }
        if status != reqwest::StatusCode::OK {
            return Err(ZoteroMcpError::Api {
                status: status.as_u16(),
                message: format!("DBLP API error (HTTP {}) at {url}", status.as_u16()),
            });
        }

        let raw: RawDblpResponse = serde_json::from_str(&body)
            .map_err(|err| ZoteroMcpError::Serde(format!("DBLP JSON decode error: {err}")))?;
        Ok(raw
            .result
            .hits
            .and_then(|h| h.hit)
            .map(|hits| {
                hits.into_vec()
                    .into_iter()
                    .map(|h| convert_info(h.info))
                    .collect()
            })
            .unwrap_or_default())
    }
}

impl std::fmt::Debug for DblpClient {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("DblpClient")
            .field("base_url", &self.base_url)
            .finish()
    }
}

fn is_bot_challenge(status: reqwest::StatusCode, content_type: &str, body: &str) -> bool {
    let lower_body = body.to_ascii_lowercase();
    if lower_body.contains("anubis_challenge")
        || lower_body.contains("making sure you&#39;re not a bot")
        || lower_body.contains("making sure you're not a bot")
    {
        return true;
    }
    status == reqwest::StatusCode::ACCEPTED && content_type.contains("text/html")
}

#[derive(Debug, Deserialize)]
#[serde(untagged)]
enum OneOrMany<T> {
    Many(Vec<T>),
    One(T),
}

impl<T> OneOrMany<T> {
    fn into_vec(self) -> Vec<T> {
        match self {
            Self::One(item) => vec![item],
            Self::Many(items) => items,
        }
    }
}

#[derive(Debug, Deserialize)]
#[serde(untagged)]
enum StringOrNumber {
    Str(String),
    Int(i64),
    Uint(u64),
}

impl StringOrNumber {
    fn into_string(self) -> String {
        match self {
            Self::Str(s) => s,
            Self::Int(n) => n.to_string(),
            Self::Uint(n) => n.to_string(),
        }
    }
}

#[derive(Debug, Deserialize)]
struct RawDblpResponse {
    result: RawDblpResult,
}

#[derive(Debug, Deserialize)]
struct RawDblpResult {
    hits: Option<RawDblpHits>,
}

#[derive(Debug, Deserialize)]
struct RawDblpHits {
    hit: Option<OneOrMany<RawDblpHit>>,
}

#[derive(Debug, Deserialize)]
struct RawDblpHit {
    info: RawDblpInfo,
}

#[derive(Debug, Deserialize)]
struct RawDblpInfo {
    title: Option<OneOrMany<String>>,
    venue: Option<OneOrMany<String>>,
    year: Option<StringOrNumber>,
    doi: Option<OneOrMany<String>>,
    url: Option<OneOrMany<String>>,
    authors: Option<RawDblpAuthors>,
}

#[derive(Debug, Deserialize)]
struct RawDblpAuthors {
    author: Option<OneOrMany<RawDblpAuthorItem>>,
}

#[derive(Debug, Deserialize)]
#[serde(untagged)]
enum RawDblpAuthorItem {
    Text(String),
    Obj { text: Option<String> },
}

impl RawDblpAuthorItem {
    fn into_text(self) -> Option<String> {
        match self {
            Self::Text(s) => Some(s),
            Self::Obj { text } => text,
        }
    }
}

fn convert_info(info: RawDblpInfo) -> PaperHit {
    let authors: Vec<String> = info
        .authors
        .and_then(|a| a.author)
        .map(|field| {
            field
                .into_vec()
                .into_iter()
                .filter_map(RawDblpAuthorItem::into_text)
                .map(decode_html_entities)
                .collect()
        })
        .unwrap_or_default();

    let title = info
        .title
        .and_then(|t| t.into_vec().into_iter().find(|s| !s.trim().is_empty()))
        .map(decode_html_entities)
        .unwrap_or_default();

    let venue = info.venue.and_then(|v| {
        let parts: Vec<String> = v
            .into_vec()
            .into_iter()
            .map(decode_html_entities)
            .filter(|s| !s.trim().is_empty())
            .collect();
        if parts.is_empty() {
            None
        } else {
            Some(parts.join(", "))
        }
    });

    let doi = info
        .doi
        .and_then(|d| d.into_vec().into_iter().find(|s| !s.trim().is_empty()));
    let url = info
        .url
        .and_then(|u| u.into_vec().into_iter().find(|s| !s.trim().is_empty()));

    PaperHit {
        hit_id: None,
        truncation: None,
        source: PaperSource::Dblp,
        title,
        authors,
        year: info.year.map(StringOrNumber::into_string),
        doi,
        arxiv_id: None,
        pmid: None,
        abstract_note: None,
        url,
        pdf_url: None,
        oa_pdf_url: None,
        venue,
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

fn decode_html_entities(input: String) -> String {
    quick_xml::escape::unescape(&input)
        .map(|decoded| decoded.into_owned())
        .unwrap_or(input)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn convert_info_with_multiple_authors() {
        let json = serde_json::json!({
            "title": "DBLP Paper",
            "venue": "ICLR",
            "year": "2024",
            "doi": "10.1/dblp",
            "url": "https://dblp.org/rec/x",
            "authors": {
                "author": [
                    {"@pid": "1", "text": "Alice"},
                    {"@pid": "2", "text": "Bob"}
                ]
            }
        });
        let info: RawDblpInfo = serde_json::from_value(json).unwrap();
        let hit = convert_info(info);
        assert_eq!(hit.title, "DBLP Paper");
        assert_eq!(hit.authors, vec!["Alice", "Bob"]);
        assert_eq!(hit.venue.as_deref(), Some("ICLR"));
        assert_eq!(hit.year.as_deref(), Some("2024"));
        assert_eq!(hit.doi.as_deref(), Some("10.1/dblp"));
        assert_eq!(hit.source, PaperSource::Dblp);
    }

    #[test]
    fn convert_info_with_single_author() {
        let json = serde_json::json!({
            "title": "Solo",
            "authors": {"author": {"@pid": "1", "text": "Alice"}}
        });
        let info: RawDblpInfo = serde_json::from_value(json).unwrap();
        let hit = convert_info(info);
        assert_eq!(hit.authors, vec!["Alice"]);
    }

    #[test]
    fn convert_info_handles_missing_fields() {
        let json = serde_json::json!({"title": "Minimal"});
        let info: RawDblpInfo = serde_json::from_value(json).unwrap();
        let hit = convert_info(info);
        assert_eq!(hit.title, "Minimal");
        assert!(hit.authors.is_empty());
    }

    #[test]
    fn convert_info_decodes_html_entities() {
        let json = serde_json::json!({
            "title": "Attention Is All You Need But You Don&apos;t Need All Of It",
            "venue": "Research &amp; Practice",
            "authors": {"author": {"text": "Tom &amp; Jerry"}}
        });
        let info: RawDblpInfo = serde_json::from_value(json).unwrap();
        let hit = convert_info(info);
        assert_eq!(
            hit.title,
            "Attention Is All You Need But You Don't Need All Of It"
        );
        assert_eq!(hit.venue.as_deref(), Some("Research & Practice"));
        assert_eq!(hit.authors, vec!["Tom & Jerry"]);
    }

    #[test]
    fn search_rejects_empty_query() {
        let client = DblpClient::new(None);
        let rt = tokio::runtime::Runtime::new().unwrap();
        let err = rt.block_on(client.search("  ", 5)).unwrap_err();
        assert!(err.to_string().contains("must not be empty"));
    }

    #[tokio::test]
    async fn search_hits_publ_api() {
        use wiremock::matchers::{method, path, query_param};
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        let body = serde_json::json!({
            "result": {
                "hits": {
                    "hit": [{
                        "info": {
                            "title": "DBLP Mock",
                            "venue": "NeurIPS",
                            "year": "2023",
                            "authors": {"author": [{"@pid": "1", "text": "Jane Doe"}]}
                        }
                    }]
                }
            }
        });
        Mock::given(method("GET"))
            .and(path("/search/publ/api"))
            .and(query_param("q", "transformers"))
            .and(query_param("format", "json"))
            .respond_with(ResponseTemplate::new(200).set_body_json(body))
            .expect(1)
            .mount(&server)
            .await;

        let client = DblpClient::new(Some(&server.uri()));
        let hits = client.search("transformers", 5).await.unwrap();
        assert_eq!(hits.len(), 1);
        assert_eq!(hits[0].title, "DBLP Mock");
        assert_eq!(hits[0].venue.as_deref(), Some("NeurIPS"));
    }

    #[tokio::test]
    async fn search_handles_malformed_json() {
        use wiremock::matchers::method;
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        Mock::given(method("GET"))
            .respond_with(ResponseTemplate::new(200).set_body_string("<not json>"))
            .mount(&server)
            .await;

        let client = DblpClient::new(Some(&server.uri()));
        let err = client.search("q", 5).await.unwrap_err();
        assert!(
            matches!(err, ZoteroMcpError::Http(_) | ZoteroMcpError::Serde(_)),
            "expected decode error, got {err:?}"
        );
    }

    #[test]
    fn convert_info_handles_array_venue_string_authors_and_numeric_year() {
        let json = serde_json::json!({
            "title": "Flexible DBLP Entry",
            "venue": ["CoRR", "ICLR"],
            "year": 2025,
            "doi": ["10.1/a", "10.1/b"],
            "url": "https://dblp.org/rec/flex",
            "authors": {
                "author": ["Alice Smith", {"@pid": "2", "text": "Bob Jones"}]
            }
        });
        let info: RawDblpInfo = serde_json::from_value(json).unwrap();
        let hit = convert_info(info);
        assert_eq!(hit.title, "Flexible DBLP Entry");
        assert_eq!(hit.venue.as_deref(), Some("CoRR, ICLR"));
        assert_eq!(hit.year.as_deref(), Some("2025"));
        assert_eq!(hit.doi.as_deref(), Some("10.1/a"));
        assert_eq!(hit.authors, vec!["Alice Smith", "Bob Jones"]);
    }

    #[tokio::test]
    async fn search_handles_single_hit_object() {
        use wiremock::matchers::method;
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        let body = serde_json::json!({
            "result": {
                "hits": {
                    "hit": {
                        "info": {
                            "title": "Single Hit Paper",
                            "venue": ["NeurIPS"],
                            "year": "2024",
                            "authors": {"author": "Solo Author"}
                        }
                    }
                }
            }
        });
        Mock::given(method("GET"))
            .respond_with(ResponseTemplate::new(200).set_body_json(body))
            .mount(&server)
            .await;

        let client = DblpClient::new(Some(&server.uri()));
        let hits = client.search("solo", 5).await.unwrap();
        assert_eq!(hits.len(), 1);
        assert_eq!(hits[0].title, "Single Hit Paper");
        assert_eq!(hits[0].venue.as_deref(), Some("NeurIPS"));
        assert_eq!(hits[0].authors, vec!["Solo Author"]);
    }

    #[tokio::test]
    async fn search_reports_anubis_bot_challenge_cleanly() {
        use wiremock::matchers::method;
        use wiremock::{Mock, MockServer, ResponseTemplate};

        let server = MockServer::start().await;
        Mock::given(method("GET"))
            .respond_with(
                ResponseTemplate::new(202).set_body_raw(
                    b"<!doctype html><title>Making sure you&#39;re not a bot!</title><script id=\"anubis_challenge\">{}</script>".to_vec(),
                    "text/html; charset=utf-8",
                ),
            )
            .mount(&server)
            .await;

        let client = DblpClient::new(Some(&server.uri()));
        let err = client.search("attention", 5).await.unwrap_err();
        match err {
            ZoteroMcpError::Api { status, message } => {
                assert_eq!(status, 202);
                assert!(
                    message.contains("anti-bot challenge"),
                    "unexpected message: {message}"
                );
            }
            other => panic!("expected Api error for bot challenge, got {other:?}"),
        }
    }
}
