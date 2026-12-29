# Shell completions

```bash
# zsh: put the file in a directory of $fpath, before compinit
mkdir -p ~/.zfunc && paperbridge completions zsh > ~/.zfunc/_paperbridge

# bash
paperbridge completions bash > ~/.local/share/bash-completion/completions/paperbridge

# fish
paperbridge completions fish > ~/.config/fish/completions/paperbridge.fish
```

For one session: `source <(paperbridge completions zsh)`, or `bash`;
`paperbridge completions fish | source`.
