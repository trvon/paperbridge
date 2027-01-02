#pragma once
#include <nlohmann/json.hpp>

#include <initializer_list>
#include <string>
#include <vector>

namespace paperbridge {

// The first nonempty text among several spellings of a field.
inline std::string recordText(const nlohmann::json& value,
                              std::initializer_list<const char*> names) {
    for (const auto* name : names)
        if (const auto it = value.find(name); it != value.end() && it->is_string() && *it != "")
            return it->get<std::string>();
    return {};
}

inline bool recordHasText(const nlohmann::json& row) {
    return row.contains("full_text_path") && row.at("full_text_path").is_string();
}

inline std::vector<std::string> recordNames(const nlohmann::json& metadata) {
    std::vector<std::string> result;
    for (const auto* field : {"authors", "creators"})
        for (const auto& who : metadata.value(field, nlohmann::json::array())) {
            if (who.is_string()) {
                result.push_back(who);
                continue;
            }
            auto name = recordText(who, {"name"});
            const auto given = recordText(who, {"firstName", "first_name"});
            const auto family = recordText(who, {"lastName", "last_name"});
            if (name.empty())
                name = given + (given.empty() || family.empty() ? "" : " ") + family;
            if (!name.empty())
                result.push_back(std::move(name));
        }
    return result;
}

} // namespace paperbridge
