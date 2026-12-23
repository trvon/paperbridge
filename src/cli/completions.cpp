#include "completions.hpp"

#include <algorithm>
#include <set>
#include <string_view>
#include <vector>

namespace paperbridge {
namespace {
struct Choice {
    std::vector<std::string> names; // With their dashes. Empty for an argument.
    std::string argument;           // The name of an argument, or empty.
    std::string help;
    std::vector<std::string> values;
    bool flag, file, list;
};
struct Command {
    std::string path; // Words separated by spaces, without the program.
    std::string name, help;
    std::vector<Choice> choices;
    std::vector<Command> children;
};

std::string replaced(std::string text, std::string_view characters, std::string_view before) {
    for (std::size_t at = 0; (at = text.find_first_of(characters, at)) != text.npos;
         at += before.size() + 1)
        text.insert(at, before);
    return text;
}

std::string quoted(const std::string& text) {
    std::string out = "'";
    for (const char c : text)
        out += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return out + '\'';
}

std::string joined(const std::vector<std::string>& words) {
    std::string out;
    for (const auto& word : words)
        out += (out.empty() ? "" : " ") + word;
    return out;
}

Choice describe(const CLI::Option& option) {
    static const std::set<std::string, std::less<>> files{"file",        "metadata",    "output",
                                                          "corpus",      "audit-jsonl", "key-file",
                                                          "binary-path", "profile-dir", "chrome"};
    Choice choice{{},
                  option.get_positional() ? option.get_name(true) : "",
                  option.get_description(),
                  {},
                  option.get_items_expected_max() == 0,
                  false,
                  option.get_delimiter() != '\0'};
    for (const auto& name : option.get_snames())
        choice.names.push_back("-" + name);
    for (const auto& name : option.get_lnames()) {
        choice.names.push_back("--" + name);
        choice.file |= files.contains(name);
    }
    // A fixed set of values is described as {a,b}.
    const auto type = option.get_type_name();
    if (const auto begin = type.find('{'), end = type.find('}');
        begin != type.npos && end != type.npos) {
        std::string word;
        for (const char c : type.substr(begin + 1, end - begin))
            if (c == ',' || c == '}')
                choice.values.push_back(std::exchange(word, {}));
            else
                word += c;
    }
    return choice;
}

Command walk(const CLI::App& app, const std::string& path, const CLI::Option* json) {
    Command command{path, app.get_name(), app.get_description(), {}, {}};
    for (const auto* option : app.get_options())
        if (!option->get_group().empty())
            command.choices.push_back(describe(*option));
    if (json && app.get_fallthrough())
        command.choices.push_back(describe(*json));
    for (const auto* child : app.get_subcommands([](const CLI::App*) { return true; }))
        if (!child->get_group().empty())
            command.children.push_back(walk(*child,
                                            path + (path.empty() ? "" : " ") + child->get_name(),
                                            json ? json : app.get_option_no_throw("--json")));
    return command;
}

template <typename Visit> void each(const Command& command, const Visit& visit) {
    visit(command);
    for (const auto& child : command.children)
        each(child, visit);
}

std::string functionName(const std::string& path) {
    auto name = "_paperbridge" + (path.empty() ? "" : "_" + path);
    std::ranges::replace(name, ' ', '_');
    std::ranges::replace(name, '-', '_');
    return name;
}

std::string zsh(const Command& root) {
    std::string out = "#compdef paperbridge\n";
    each(root, [&](const Command& command) {
        out += '\n' + functionName(command.path) + "() {\n";
        if (!command.children.empty())
            out += "  local curcontext=\"$curcontext\" state line\n  typeset -A opt_args\n";
        out += "  _arguments -C";
        auto add = [&](const std::string& spec) { out += " \\\n    " + quoted(spec); };
        for (const auto& choice : command.choices) {
            std::string action = " ";
            if (!choice.values.empty())
                action = choice.list ? "_values -s , value " + joined(choice.values)
                                     : "(" + joined(choice.values) + ")";
            else if (choice.file)
                action = "_files";
            const auto help = replaced(choice.help, "\\[]:", "\\");
            for (const auto& name : choice.names)
                add(name + (choice.flag || !name.starts_with("--") ? "" : "=") + '[' + help + ']' +
                    (choice.flag ? "" : ":value:" + action));
            if (!choice.argument.empty())
                add(":" + choice.argument + ":" + action);
        }
        if (command.children.empty()) {
            out += "\n}\n";
            return;
        }
        add("1: :->command");
        add("*:: :->rest");
        out += "\n  case $state in\n  command)\n    local -a commands=(";
        for (const auto& child : command.children)
            out += "\n      " + quoted(child.name + ":" + child.help);
        out += "\n    )\n    _describe command commands\n    ;;\n  rest)\n    case $words[1] in\n";
        for (const auto& child : command.children)
            out += "    " + child.name + ") " + functionName(child.path) + " ;;\n";
        out += "    esac\n    ;;\n  esac\n}\n";
    });
    // Works when read from fpath and when sourced.
    return out + "\nif [ \"$funcstack[1]\" = _paperbridge ]; then\n  _paperbridge \"$@\"\nelse\n"
                 "  compdef _paperbridge paperbridge\nfi\n";
}

// Works with the bash 3.2 of macOS and without the bash-completion package.
std::string bash(const Command& root) {
    std::string paths, values, words;
    each(root, [&](const Command& command) {
        if (!command.path.empty())
            paths += (paths.empty() ? "" : "|") + ("\"" + command.path + '"');
        std::vector<std::string> names, plain;
        bool files = false;
        for (const auto& choice : command.choices) {
            names.insert(names.end(), choice.names.begin(), choice.names.end());
            if (!choice.argument.empty()) {
                plain.insert(plain.end(), choice.values.begin(), choice.values.end());
                files |= choice.file;
            }
            if (choice.flag)
                continue;
            for (const auto& name : choice.names)
                values += "    \"" + command.path + ' ' + name + "\") " +
                          (choice.values.empty() ? std::string("return")
                                                 : "words=" + quoted(joined(choice.values))) +
                          " ;;\n";
        }
        for (const auto& child : command.children)
            plain.push_back(child.name);
        // Without a dash, offer commands and values first. A file argument uses the default.
        words += "      \"" + command.path + "\") options=" + quoted(joined(names)) +
                 " words=" + quoted(joined(plain.empty() && !files ? names : plain)) + " ;;\n";
    });
    return "_paperbridge() {\n"
           "  local cur=\"${COMP_WORDS[COMP_CWORD]}\" prev=\"${COMP_WORDS[COMP_CWORD-1]}\"\n"
           "  local path='' next='' words='' options='' i\n"
           "  COMPREPLY=()\n"
           "  for ((i = 1; i < COMP_CWORD; i++)); do\n"
           "    next=\"${path:+$path }${COMP_WORDS[i]}\"\n"
           "    case \"$next\" in\n    " +
           paths +
           ") path=\"$next\" ;;\n    esac\n  done\n"
           "  case \"$path $prev\" in\n" +
           values + "    *)\n      case \"$path\" in\n" + words +
           "      esac\n"
           "      case \"$cur\" in -*) words=\"$options\" ;; esac\n"
           "      ;;\n  esac\n"
           "  COMPREPLY=($(compgen -W \"$words\" -- \"$cur\"))\n"
           "}\n"
           "complete -o default -F _paperbridge paperbridge\n";
}

std::string fish(const Command& root) {
    auto quote = [](const std::string& text) { return "'" + replaced(text, "\\'", "\\") + "'"; };
    std::vector<std::string> paths;
    std::string rules;
    each(root, [&](const Command& command) {
        if (!command.path.empty())
            paths.push_back(quote(command.path));
        const auto start =
            "complete -c paperbridge -n " + quote("__paperbridge_at " + quote(command.path));
        for (const auto& child : command.children)
            rules += start + " -a " + quote(child.name) + " -d " + quote(child.help) + '\n';
        for (const auto& choice : command.choices) {
            const auto offered = choice.values.empty() ? "" : " -a " + quote(joined(choice.values));
            if (!choice.names.empty()) {
                rules += start;
                for (const auto& name : choice.names)
                    rules +=
                        name.starts_with("--") ? " -l " + name.substr(2) : " -s " + name.substr(1);
                rules += (choice.flag   ? ""
                          : choice.file ? " -r -F"
                                        : " -x" + offered) +
                         " -d " + quote(choice.help) + '\n';
            }
            if (!choice.argument.empty() && choice.file)
                rules += start + " -F\n";
            else if (!choice.argument.empty() && !offered.empty())
                rules += start + offered + '\n';
        }
    });
    return "function __paperbridge_at\n"
           "  set -l path ''\n"
           "  for word in (commandline -opc)[2..-1]\n"
           "    set -l next (string trim -- \"$path $word\")\n"
           "    contains -- \"$next\" " +
           joined(paths) +
           "\n    and set path \"$next\"\n  end\n"
           "  test \"$path\" = \"$argv[1]\"\nend\n"
           "complete -c paperbridge -f\n" +
           rules;
}
} // namespace

std::string completionScript(const CLI::App& app, const std::string& shell) {
    const auto root = walk(app, "", nullptr);
    return shell == "zsh" ? zsh(root) : shell == "bash" ? bash(root) : fish(root);
}
} // namespace paperbridge
