#include <nlohmann/json.hpp>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/import.hpp>
#include <paperbridge/app/platform.hpp>
#include <paperbridge/app/records.hpp>
#include <paperbridge/app/research.hpp>
#include <paperbridge/app/settings.hpp>
#include <paperbridge/app/yams.hpp>

namespace paperbridge {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

// yams splits metadata at commas.
std::string plain(std::string value) {
    for (char& c : value)
        if (c == ',' || static_cast<unsigned char>(c) < ' ')
            c = ' ';
    return value;
}

std::string hashIn(const std::string& output) {
    const auto answer = Json::parse(output, nullptr, false);
    const auto* row = answer.is_array() && !answer.empty() ? &answer.front() : &answer;
    if (!row->is_object() || !row->contains("hash") || !row->at("hash").is_string())
        return {};
    auto hash = row->at("hash").get<std::string>();
    return hash.size() == 64 && hash.find_first_not_of("0123456789abcdef") == hash.npos
               ? hash
               : std::string{};
}
} // namespace

bool Yams::installed() {
    return !platform::findProgram("yams").empty();
}

Outcome<std::string> Yams::operator()(const std::vector<std::string>& arguments) const {
    const auto program = platform::findProgram("yams");
    if (program.empty())
        return std::unexpected(Failure{"yams_not_ready", "YAMS is not installed."});
    auto run = platform::runWorker(program.string(), arguments, {}, 4 << 20, stop, deadline,
                                   platform::Environment::User);
    using enum platform::Worker::End;
    if (run.end == Cancelled)
        return std::unexpected(kCancelled);
    if (run.end == TimedOut)
        return std::unexpected(kTimeout);
    if (run.end != Exited || run.status != 0)
        return std::unexpected(Failure{"yams_not_ready", "YAMS did not answer. Run yams doctor."});
    return std::move(run.output);
}

Outcome<std::string> Yams::text(const std::string& hash) const {
    auto output = (*this)({"cat", "--hash", hash});
    if (!output)
        return std::string_view(output.error().code) == "yams_not_ready" ? std::string{}
                                                                         : std::move(output);
    output->erase(output->find_last_not_of(" \t\r\n\f") + 1);
    if (output->contains('\0') || output->starts_with("%PDF-") || !readPage(*output, 0, 1, stop))
        return stop.stop_requested() ? Outcome<std::string>(std::unexpected(kCancelled))
                                     : std::string{};
    return output;
}

void copyToYams(const std::filesystem::path& root, const std::string& id, std::stop_token stop,
                Json& result) try {
    const auto wanted = readSetting(*findSetting("paperseed_yams_enabled"));
    if (!wanted || wanted->value != "true")
        return;
    result["yams_indexed"] = false;
    const auto row = findPaper(root, id);
    if (!row)
        return;
    if (row->contains("yams_hash") && row->at("yams_hash").is_string()) {
        result["yams_indexed"] = true;
        return;
    }
    const auto& metadata = row->at("paper").at("metadata");
    const auto& file = row->at("paper").at("file");
    const auto hash = file.at("hash").get<std::string>();
    const auto name = hash + std::filesystem::path(file.value("path", "")).extension().string();
    std::vector<std::string> words{
        "--json",
        "add",
        (std::filesystem::absolute(root) / "files" / hash.substr(0, 2) / name).string(),
        "--name=" + metadata.at("title").get<std::string>(),
        "--tags=paperseed,paperbridge,paper",
        "--collection=paperbridge",
        "--no-session",
        "--sync",
        "--sync-timeout=30",
        "--verify",
        "--metadata=paperseed_id=" + metadata.at("id").get<std::string>()};
    for (const auto* field : {"doi", "arxiv_id", "venue", "source_url", "year"})
        if (metadata.contains(field) && !metadata.at(field).is_null()) {
            const auto& value = metadata.at(field);
            words.push_back("--metadata=" + std::string(field) + "=" +
                            plain(value.is_string() ? value.get<std::string>() : value.dump()));
        }
    if (metadata.contains("authors") && metadata.at("authors").is_array()) {
        std::string authors;
        for (const auto& author : metadata.at("authors"))
            if (author.is_string())
                authors += (authors.empty() ? "" : "; ") + author.get<std::string>();
        if (!authors.empty())
            words.push_back("--metadata=authors=" + plain(authors));
    }
    const auto added = Yams{stop, Clock::now() + std::chrono::seconds(45)}(words);
    const auto stored = added ? hashIn(*added) : std::string{};
    result["yams_indexed"] = !stored.empty() && noteYamsHash(root, id, stored, stop).has_value();
} catch (const Json::exception&) {
    result["yams_indexed"] = false;
}
} // namespace paperbridge
