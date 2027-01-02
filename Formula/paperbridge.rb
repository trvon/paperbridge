class Paperbridge < Formula
  desc "MCP and CLI bridge for Zotero search and PDF/full-text retrieval"
  homepage "https://github.com/trvon/paperbridge"
  version "3.1.1" # x-release-please-version
  license "MIT"

  on_macos do
    if Hardware::CPU.arm?
      url "https://github.com/trvon/paperbridge/releases/download/v#{version}/paperbridge-v#{version}-aarch64-apple-darwin.tar.gz"
      sha256 "52974a040060cce057e856c096f3cc07033a880388ec4182f4513cb8f01c48af"
    else
      url "https://github.com/trvon/paperbridge/releases/download/v#{version}/paperbridge-v#{version}-x86_64-apple-darwin.tar.gz"
      sha256 "9dcfc95b48692eaf51d1c32a65dd38d04ea1910755ff3d1025701b528029d11e"
    end
  end

  on_linux do
    url "https://github.com/trvon/paperbridge/releases/download/v#{version}/paperbridge-v#{version}-x86_64-unknown-linux-gnu.tar.gz"
    sha256 "69464f8181dc71fadd243fba2521042a6706fc7333d176adf497d91cc1e3de0b"
  end

  def install
    bin.install "paperbridge"
  end

  test do
    assert_match "paperbridge", shell_output("#{bin}/paperbridge --version")
  end
end
