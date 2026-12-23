#pragma once
#include <paperbridge/app/research.hpp>

namespace paperbridge {
struct LibrarySession;
enum class IdentityKind { Doi, Arxiv, Isbn, Url };
struct DocumentId {
    IdentityKind kind;
    std::string value;
    [[nodiscard]] const char* field() const;
};
[[nodiscard]] Outcome<DocumentId> documentId(std::string_view field, std::string_view value);
[[nodiscard]] Outcome<nlohmann::json> openIdentified(const LocalPolicy& policy,
                                                     const DocumentId& id, OpenRequest request,
                                                     LibrarySession& session);
[[nodiscard]] Outcome<nlohmann::json> openExternal(const DocumentId& id, nlohmann::json resolved,
                                                   const OpenRequest& request);
} // namespace paperbridge
