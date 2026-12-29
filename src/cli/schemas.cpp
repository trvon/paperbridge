#include "schemas.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <limits>
#include <string>
#include "contract.hpp"

namespace paperbridge::schema {
namespace {
using Json = nlohmann::json;

bool integer(const Json& value, const Json& spec) {
    if (!value.is_number_unsigned())
        return false;
    const auto number = value.get<std::uint64_t>();
    const auto format = spec.value("format", "");
    const std::uint64_t widest = format == "uint32"  ? std::numeric_limits<std::uint32_t>::max()
                                 : format == "uint8" ? std::numeric_limits<std::uint8_t>::max()
                                                     : std::numeric_limits<std::uint64_t>::max();
    return number >= spec.value("minimum", std::uint64_t{0}) &&
           number <= std::min(widest, spec.value("maximum", widest));
}

bool array(const Json& value, const Json& spec, const Json& root) {
    if (!value.is_array() || value.size() < spec.value("minItems", 0uz) ||
        value.size() > spec.value("maxItems", value.size()))
        return false;
    if (spec.value("uniqueItems", false))
        for (auto it = value.begin(); it != value.end(); ++it)
            if (std::find(value.begin(), it, *it) != it)
                return false;
    return !spec.contains("items") || std::ranges::all_of(value, [&](const Json& item) {
        return accepts(item, spec.at("items"), root);
    });
}

bool object(const Json& value, const Json& spec, const Json& root) {
    if (!value.is_object())
        return false;
    if (spec.contains("required") && !std::ranges::all_of(spec.at("required"), [&](const Json& k) {
            return value.contains(k.get_ref<const std::string&>());
        }))
        return false;
    const auto known = spec.value("properties", Json::object());
    for (const auto& [key, field] : value.items()) {
        if (known.contains(key) ? !accepts(field, known.at(key), root)
                                : !spec.value("additionalProperties", true))
            return false;
    }
    return true;
}
} // namespace

Json tool(std::string_view name) {
    static const auto contract = [] {
        std::string text;
        for (auto part : kContract)
            text += part;
        return Json::parse(text);
    }();
    auto descriptor = contract.at(std::string(name));
    descriptor["name"] = name;
    return descriptor;
}

bool accepts(const Json& value, const Json& spec, const Json& root) {
    if (spec.is_boolean())
        return spec.get<bool>();
    if (spec.contains("$ref")) {
        const auto pointer = spec.at("$ref").get<std::string>().substr(1);
        return accepts(value, root.at(Json::json_pointer(pointer)), root);
    }
    for (auto choice : {"anyOf", "oneOf"})
        if (spec.contains(choice) && !std::ranges::any_of(spec.at(choice), [&](const Json& one) {
                return accepts(value, one, root);
            }))
            return false;
    if (spec.contains("enum") && std::ranges::find(spec.at("enum"), value) == spec.at("enum").end())
        return false;
    if (spec.contains("const") && spec.at("const") != value)
        return false;
    if (!spec.contains("type"))
        return true;
    const auto& type = spec.at("type");
    if (type.is_array())
        return std::ranges::any_of(type, [&](const Json& name) {
            auto single = spec;
            single["type"] = name;
            return accepts(value, single, root);
        });
    if (type == "null")
        return value.is_null();
    if (type == "boolean")
        return value.is_boolean();
    if (type == "integer")
        return integer(value, spec);
    if (type == "array")
        return array(value, spec, root);
    if (type == "object")
        return object(value, spec, root);
    if (!value.is_string())
        return false;
    const auto& text = value.get_ref<const std::string&>();
    return text.size() >= spec.value("minLength", 0uz) && !text.contains('\0');
}
} // namespace paperbridge::schema
