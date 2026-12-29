class Paperbridge < Formula
  desc "MCP and CLI bridge for Zotero search and PDF/full-text retrieval"
  homepage "https://github.com/trvon/paperbridge"
  version "3.0.0" # x-release-please-version
  license "MIT"

  on_macos do
    if Hardware::CPU.arm?
      url "https://github.com/trvon/paperbridge/releases/download/v#{version}/paperbridge-v#{version}-aarch64-apple-darwin.tar.gz"
      sha256 "d01d9e37910d70960e2e0968beeb2bf57bb57b1fc8be9048a12ccf8cf431c79f"
    else
      url "https://github.com/trvon/paperbridge/releases/download/v#{version}/paperbridge-v#{version}-x86_64-apple-darwin.tar.gz"
      sha256 "6475d1df62d11c4488450cc179eefe7b3143ace998a8685024440b6ac8eb6a01"
    end
  end

  on_linux do
    url "https://github.com/trvon/paperbridge/releases/download/v#{version}/paperbridge-v#{version}-x86_64-unknown-linux-gnu.tar.gz"
    sha256 "0587a10d69378ca1c3a71147b019c6b0c6d9d32eb3dd8f249a952150103bb00b"
  end

  def install
    bin.install "paperbridge"
  end

  test do
    assert_match "paperbridge", shell_output("#{bin}/paperbridge --version")
  end
end
