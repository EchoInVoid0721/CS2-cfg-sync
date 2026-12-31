// Regression tests for the pure ID helpers in main.cpp.
//
// Build (MinGW):
//   g++ -std=c++17 -Dmain=app_main -c main.cpp -o main.o
//   g++ -std=c++17 -o parse_id_test.exe tests/parse_id_test.cpp main.o -lwinhttp -ladvapi32
// Build (MSVC):
//   cl /nologo /std:c++17 /EHsc /Dmain=app_main /c main.cpp
//   cl /nologo /std:c++17 /EHsc /Fe:parse_id_test.exe tests\parse_id_test.cpp main.obj winhttp.lib advapi32.lib

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

std::string trim_input(std::string_view sv);
std::string parse_local_steamid3(std::string_view raw);
bool is_valid_utf8(std::string_view s);

namespace {

int g_failed = 0;

void check_eq(const char* name, const std::string& got, const std::string& want) {
    const bool ok = got == want;
    if (!ok) ++g_failed;
    if (!ok) {
        std::cout << "FAIL " << name << ": got [" << got << "] want [" << want << "]\n";
    } else {
        std::cout << "PASS " << name << "\n";
    }
}

void check_bool(const char* name, bool got, bool want) {
    const bool ok = got == want;
    if (!ok) ++g_failed;
    std::cout << (ok ? "PASS " : "FAIL ") << name << "\n";
}

}  // namespace

int main() {
    // trim_input: trailing-only trimmable input must yield empty, not the remainder
    check_eq("trim slash only", trim_input(" / "), "");
    check_eq("trim surrounded", trim_input("  abc  "), "abc");
    check_eq("trim quotes", trim_input("\"76561198000000000\""), "76561198000000000");
    check_eq("trim blanks", trim_input("   "), "");

    // parse_local_steamid3
    check_eq("id64 digits", parse_local_steamid3("76561198000000000"), "39734272");
    check_eq("profiles url", parse_local_steamid3("https://steamcommunity.com/profiles/76561198000000000/"), "39734272");
    check_eq("legacy y=1", parse_local_steamid3("STEAM_0:1:12345"), "24691");
    check_eq("legacy y=0", parse_local_steamid3("STEAM_0:0:12345"), "24690");
    check_eq("legacy bad universe", parse_local_steamid3("STEAM_9:1:12345"), "");
    check_eq("u1 bracketed", parse_local_steamid3("[U:1:12345]"), "12345");
    check_eq("u1 bare", parse_local_steamid3("U:1:12345"), "12345");
    check_eq("u1 too long", parse_local_steamid3("[U:1:99999999999]"), "");
    check_eq("raw id3", parse_local_steamid3("39734272"), "39734272");
    check_eq("zero", parse_local_steamid3("0"), "");
    check_eq("id64 base only", parse_local_steamid3("76561197960265728"), "");
    check_eq("digit overflow", parse_local_steamid3("99999999999999999999"), "");
    check_eq("garbage", parse_local_steamid3("abc"), "");
    check_eq("blank", parse_local_steamid3("   "), "");

    // compiler execution charset probe
    check_bool("utf8 probe", is_valid_utf8("\xE5\x90\x8C\xE6\xAD\xA5"), true);
    check_bool("gbk probe", is_valid_utf8("\xCD\xAC\xB2\xBD"), false);

    std::cout << (g_failed == 0 ? "\nALL PASSED\n" : "\nFAILURES: ") << (g_failed ? std::to_string(g_failed) : "") << "\n";
    return g_failed == 0 ? 0 : 1;
}
