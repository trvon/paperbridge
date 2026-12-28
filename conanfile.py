from conan import ConanFile


class Paperbridge(ConanFile):
    """Libraries that are linked into paperbridge. macOS has its own libcurl and SQLite."""

    settings = "os", "arch", "compiler", "build_type"
    generators = "PkgConfigDeps"
    default_options = {
        "*:shared": False,
        "libcurl/*:with_ca_bundle": "none",
        "libcurl/*:with_ca_path": "none",
        "libcurl/*:with_ldap": False,
        "libcurl/*:with_libpsl": False,
        "sqlite3/*:build_executable": False,
        "sqlite3/*:enable_fts5": True,
    }

    def requirements(self):
        for library in (
            "blake3/1.8.9",
            "cli11/2.7.2",
            "nlohmann_json/3.12.0",
            "pugixml/1.15",
            "tomlplusplus/3.4.0",
            "utf8proc/2.12.0",
        ):
            self.requires(library)
        if self.settings.os != "Macos":
            self.requires("libcurl/8.24.0")
            self.requires("sqlite3/3.55.0")
        self.test_requires("catch2/3.16.1")

    def configure(self):
        if self.settings.os == "Windows":
            self.options["libcurl/*"].with_ssl = "schannel"
