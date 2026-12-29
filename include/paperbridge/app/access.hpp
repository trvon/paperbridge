#pragma once
#include <nlohmann/json_fwd.hpp>
#include <paperbridge/app/research.hpp>

namespace paperbridge {
// Builds an institutional route. Contacts neither the resolver nor the gateway.
[[nodiscard]] Outcome<nlohmann::json> sourceAccess(const nlohmann::json& args);
// The same route after asking for an open-access copy and what the library holds.
[[nodiscard]] Outcome<nlohmann::json> checkedAccess(const nlohmann::json& args,
                                                    ProviderBudget budget);
// The sign-in gateway URL that leads to target. The policy must have a gateway.
[[nodiscard]] std::string throughGateway(const InstitutionPolicy& policy,
                                         const std::string& target);
// One page of references, citing works or related works. Nothing is stored.
[[nodiscard]] Outcome<nlohmann::json> citations(const LocalPolicy& policy,
                                                const nlohmann::json& args, ProviderBudget budget);
} // namespace paperbridge
