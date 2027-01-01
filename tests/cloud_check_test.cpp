// Regression tests for Steam cloud detection (detect_steam_cloud in main.cpp).
//
// Build (MinGW):
//   g++ -std=c++17 -Dmain=app_main -c main.cpp -o main.o
//   g++ -std=c++17 -o cloud_check_test.exe tests/cloud_check_test.cpp main.o -lwinhttp -ladvapi32
// Build (MSVC):
//   cl /nologo /std:c++17 /EHsc /Dmain=app_main /c main.cpp
//   cl /nologo /std:c++17 /EHsc /Fe:cloud_check_test.exe tests\cloud_check_test.cpp main.obj winhttp.lib advapi32.lib

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

// Must match the definitions in main.cpp.
enum class CloudState { Disabled, Enabled, Unknown };

struct CloudCheck {
    CloudState state = CloudState::Unknown;
    std::string evidence;
};

CloudCheck detect_steam_cloud(const fs::path& userdata_dir, const std::string& account_id);

namespace {

int g_failed = 0;

void write_file(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary);
    ofs << content;
}

std::string localconfig_with_730(const std::string& app730_body) {
    return "\"UserLocalConfigStore\"\n{\n"
           "\t\"Software\"\n\t{\n\t\t\"Valve\"\n\t\t{\n\t\t\t\"Steam\"\n\t\t\t{\n"
           "\t\t\t\t\"apps\"\n\t\t\t\t{\n"
           "\t\t\t\t\t\"7\"\n\t\t\t\t\t{\n"
           "\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n"
           "\t\t\t\t\t\t\t\"last_sync_state\"\t\t\"synchronized\"\n"
           "\t\t\t\t\t\t}\n"
           "\t\t\t\t\t}\n"
           "\t\t\t\t\t\"730\"\n\t\t\t\t\t{\n" + app730_body +
           "\t\t\t\t\t}\n"
           "\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n";
}

std::string sharedconfig_with_730(const std::string& app730_body) {
    return "\"UserRoamingConfigStore\"\n{\n"
           "\t\"Software\"\n\t{\n\t\t\"Valve\"\n\t\t{\n\t\t\t\"Steam\"\n\t\t\t{\n"
           "\t\t\t\t\"apps\"\n\t\t\t\t{\n"
           "\t\t\t\t\t\"730\"\n\t\t\t\t\t{\n" + app730_body +
           "\t\t\t\t\t}\n"
           "\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n";
}

void check(const std::string& name, CloudState got, CloudState want) {
    const bool ok = got == want;
    if (!ok) ++g_failed;
    std::cout << (ok ? "PASS " : "FAIL ") << name << " (state=" << static_cast<int>(got) << ")\n";
}

void check_contains(const std::string& name, const std::string& text, const std::string& needle) {
    const bool ok = text.find(needle) != std::string::npos;
    if (!ok) ++g_failed;
    std::cout << (ok ? "PASS " : "FAIL ") << name << " (evidence=" << text << ")\n";
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "cs2cfg_cloud_test";
    fs::remove_all(root);
    std::error_code ec;

    // enabled = 0 -> cloud explicitly disabled
    write_file(root / "101" / "config" / "localconfig.vdf",
               localconfig_with_730("\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n\t\t\t\t\t\t\t\"enabled\"\t\t\"0\"\n\t\t\t\t\t\t}\n"));
    check("disabled by enabled=0", detect_steam_cloud(root, "101").state, CloudState::Disabled);

    // enabled = 1 -> cloud explicitly enabled
    write_file(root / "102" / "config" / "localconfig.vdf",
               localconfig_with_730("\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n\t\t\t\t\t\t\t\"enabled\"\t\t\"1\"\n\t\t\t\t\t\t}\n"));
    check("enabled by enabled=1", detect_steam_cloud(root, "102").state, CloudState::Enabled);

    // no enabled key but sync state present -> cloud is active
    write_file(root / "103" / "config" / "localconfig.vdf",
               localconfig_with_730("\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n\t\t\t\t\t\t\t\"last_sync_state\"\t\t\"synchronized\"\n\t\t\t\t\t\t}\n"));
    const CloudCheck c103 = detect_steam_cloud(root, "103");
    check("enabled by last_sync_state", c103.state, CloudState::Enabled);
    check_contains("evidence names app 730", c103.evidence, "730");

    // no cloud block in localconfig, but a cloud cache file exists
    write_file(root / "104" / "config" / "localconfig.vdf", localconfig_with_730("\t\t\t\t\t\t\"Playtime\"\t\t\"12\"\n"));
    write_file(root / "104" / "730" / "remotecache.vdf", "\"730\"\n{\n\t\"ChangeNumber\"\t\t\"1\"\n}\n");
    check("enabled by remotecache.vdf", detect_steam_cloud(root, "104").state, CloudState::Enabled);

    // nothing at all -> unknown
    fs::create_directories(root / "105" / "730" / "local" / "cfg");
    check("no evidence -> unknown", detect_steam_cloud(root, "105").state, CloudState::Unknown);

    // truncated / malformed vdf must not be read as "enabled" and must not crash
    write_file(root / "106" / "config" / "localconfig.vdf",
               "\"UserLocalConfigStore\"\n{\n\t\"Software\"\n\t{\n\t\t\"Valve\"\n\t\t{\n\t\t\t\"Steam\"\n\t\t\t{\n\t\t\t\t\"apps\"\n");
    check("truncated vdf -> unknown", detect_steam_cloud(root, "106").state, CloudState::Unknown);

    // empty remotecache.vdf alone is not evidence
    write_file(root / "107" / "730" / "remotecache.vdf", "");
    check("empty remotecache -> unknown", detect_steam_cloud(root, "107").state, CloudState::Unknown);

    // sibling app "7" must not be confused with "730"
    write_file(root / "108" / "config" / "localconfig.vdf", localconfig_with_730(""));
    check("sibling app ignored", detect_steam_cloud(root, "108").state, CloudState::Unknown);

    // sharedconfig.vdf: apps -> 730 -> cloudenabled = "0" wins over stale last_sync_state
    write_file(root / "109" / "config" / "localconfig.vdf",
               localconfig_with_730("\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n\t\t\t\t\t\t\t\"last_sync_state\"\t\t\"synchronized\"\n\t\t\t\t\t\t}\n"));
    write_file(root / "109" / "7" / "remote" / "sharedconfig.vdf",
               sharedconfig_with_730("\t\t\t\t\t\t\"cloudenabled\"\t\t\"0\"\n"));
    const CloudCheck c109 = detect_steam_cloud(root, "109");
    check("sharedconfig cloudenabled=0 overrides sync state", c109.state, CloudState::Disabled);
    check_contains("evidence names cloudenabled", c109.evidence, "cloudenabled");

    // sharedconfig.vdf: cloudenabled = "1"
    write_file(root / "110" / "7" / "remote" / "sharedconfig.vdf",
               sharedconfig_with_730("\t\t\t\t\t\t\"cloudenabled\"\t\t\"1\"\n"));
    check("sharedconfig cloudenabled=1", detect_steam_cloud(root, "110").state, CloudState::Enabled);

    // sharedconfig.vdf without a flag falls back to localconfig
    write_file(root / "111" / "config" / "localconfig.vdf",
               localconfig_with_730("\t\t\t\t\t\t\"cloud\"\n\t\t\t\t\t\t{\n\t\t\t\t\t\t\t\"last_sync_state\"\t\t\"synchronized\"\n\t\t\t\t\t\t}\n"));
    write_file(root / "111" / "7" / "remote" / "sharedconfig.vdf",
               sharedconfig_with_730("\t\t\t\t\t\t\"Playtime\"\t\t\"1\"\n"));
    check("sharedconfig without flag falls back", detect_steam_cloud(root, "111").state, CloudState::Enabled);

    fs::remove_all(root, ec);
    std::cout << (g_failed == 0 ? "\nALL PASSED\n" : "\nFAILURES\n");
    return g_failed == 0 ? 0 : 1;
}
