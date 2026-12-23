// Runs one replacing import: ROOT FILE METADATA-JSON. Prints the paper and the
// removed IDs.
#include <iostream>
#include <paperbridge/app/corpus.hpp>
#include <paperbridge/app/import.hpp>

int main(int argc, char** argv) {
    using namespace paperbridge;
    if (argc != 4)
        return 2;
    ImportRequest request;
    auto bytes = loadFile(argv[2]);
    if (!bytes)
        return 2;
    request.bytes = std::move(*bytes);
    request.name = std::filesystem::path(argv[2]).filename();
    request.metadata = nlohmann::ordered_json::parse(argv[3]);
    request.replaceCopies = true;
    request.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    auto result = importPaper(argv[1], request);
    if (!result) {
        std::cerr << result.error().code << '\n';
        return 1;
    }
    std::cout << nlohmann::ordered_json{{"paper", result->paper}, {"replaced", result->replaced}}
              << '\n';
}
