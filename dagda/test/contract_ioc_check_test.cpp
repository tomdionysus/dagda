//
// Dagda - The Distributed Object Store
//
// Copyright (C) 2026 Tom Cully <mail@tomcully.com>
// Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
//

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

// Inversion of control, enforced: the library names no clock, environment, thread, process,
// randomness, concrete adapter or process-wide state. Its programs under tools/ are the
// composition roots and are not searched. Lugh's check (lugh/test/node_ioc_check_test.cpp), with
// what the library still names listed below by file. Comments are not searched.

namespace dagda {
namespace {

struct Pattern {
  std::string name;
  // Plain text every match contains: only a line holding one goes to the regex, which is slow.
  std::vector<std::string> needles;
  std::regex regex;
  // A line the pattern must catch, so one that has stopped matching fails here.
  std::string example;

  bool matches(const std::string& line) const {
    const auto holds = [&](const std::string& needle) { return line.find(needle) != std::string::npos; };
    return std::any_of(needles.begin(), needles.end(), holds) && std::regex_search(line, regex);
  }
};

std::vector<Pattern> patterns() {
  return {
      // A clock's now(), not a member of ours called now. `clock` alone is a file time's.
      {"clock", {"::now()"}, std::regex(R"(\b(?:\w+_clock|Clock|clock)::now\(\))"), "auto t = std::chrono::system_clock::now();"},
      {"time()", {"time("}, std::regex(R"(std::time\(|[^\w.>:]::time\()"), "const auto t = std::time(nullptr);"},
      {"Dannan clock or environment",
       {"SteadyTimeSource", "SystemWallClock", "steady_time_source", "system_wall_clock", "process_environment"},
       std::regex(R"(\b(?:SteadyTimeSource|SystemWallClock|steady_time_source|system_wall_clock|process_environment)\b)"),
       "const auto& wall = dannan::contract::system_wall_clock();"},
      {"environment", {"getenv", "gethostname"}, std::regex(R"(\b(?:getenv|gethostname)\b)"), "const char* home = std::getenv(\"HOME\");"},
      {"process", {"fork", "exec", "popen", "posix_spawn"}, std::regex(R"(\b(?:v?fork|execv\w*|execl\w*|popen|posix_spawn\w*)\s*\()"), "if (fork() == 0) {"},
      {"randomness", {"RAND_bytes", "random_device"}, std::regex(R"(\bRAND_bytes\b|std::random_device\b)"), "RAND_bytes(out, 32);"},
      // A thread made or held; asking a thread's id or the number of cores is neither.
      {"thread", {"thread"}, std::regex(R"(std::j?thread\b(?!::))"), "std::jthread worker([] {});"},
      {"concrete adapter", {"Posix"}, std::regex(R"(\bPosix(?:LocalStoreFiles|FileSystem)\b)"), "store::PosixLocalStoreFiles files;"},
      {"process-wide state",
       {"static std::atomic", "thread_local"},
       std::regex(R"(\bstatic std::atomic|\bthread_local\b)"),
       "static std::atomic_uint64_t next{0};"},
  };
}

// What the library still names, by pattern. An entry whose file no longer needs it fails, so the
// lists only shrink: add nothing.
std::map<std::string, std::set<std::string>> known() {
  return {
      {"clock",
       {
           // How long a maintenance stage took, for a histogram or a log line.
           "dagda/ledger/collector.cpp",
           "dagda/node.cpp",
           "dagda/store/durability_domain.cpp",
           "dagda/store/repair.cpp",
           "dagda/store/slow_stage.h",
           "dagda/store/storage_pool.cpp",
           // The same, and a file's time against the wall clock's.
           "dagda/store/local_store.cpp",
           // The backstop of a wait on a condition variable, which waits in real time.
           "dagda/store/control_objects.cpp",
           // The migration's elapsed time, in its report.
           "dagda/migrate/manifest.cpp",
           "dagda/migrate/migrate.cpp",
           "dagda/migrate/migrate.h",
       }},
      // The library's own threads, until an executor is handed in for them.
      {"thread",
       {
           "dagda/heads/exchange.cpp",
           "dagda/heads/exchange.h",
           "dagda/heads/spaces.h",
           "dagda/migrate/pipeline.h",
           "dagda/node.cpp",
           "dagda/node.h",
           "dagda/store/distributed_store.cpp",
           "dagda/store/distributed_store.h",
           "dagda/store/durability_domain.cpp",
           "dagda/store/durability_domain.h",
           "dagda/store/local_store.cpp",
           "dagda/store/local_store.h",
           "dagda/store/storage_server.cpp",
           "dagda/store/storage_server.h",
       }},
      // The adapter itself.
      {"concrete adapter", {"dagda/store/local_store_files.cpp", "dagda/store/local_store_files.h"}},
      // The offer a thread is answering, and the number in a migration's temporary names.
      {"process-wide state", {"dagda/heads/exchange.cpp", "dagda/migrate/heads_metadata.cpp"}},
  };
}

// The text with // and /* */ comments blanked, line breaks kept, string literals kept.
std::string strip_comments(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    if (text[i] == '"') {
      std::size_t j = i + 1;
      while (j < text.size() && text[j] != '"') j += text[j] == '\\' ? 2 : 1;
      out.append(text, i, std::min(j + 1, text.size()) - i);
      i = j + 1;
    } else if (text.compare(i, 2, "//") == 0) {
      const auto end = text.find('\n', i);
      i = end == std::string::npos ? text.size() : end;
    } else if (text.compare(i, 2, "/*") == 0) {
      const auto close = text.find("*/", i + 2);
      const auto end = close == std::string::npos ? text.size() : close + 2;
      out.append(static_cast<std::size_t>(std::count(text.begin() + static_cast<std::ptrdiff_t>(i), text.begin() + static_cast<std::ptrdiff_t>(end), '\n')),
                 '\n');
      i = end;
    } else {
      out.push_back(text[i++]);
    }
  }
  return out;
}

// Every .cpp and .h of the library, by repository-relative path.
std::vector<std::string> library_sources(const std::filesystem::path& root) {
  std::vector<std::string> out;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(root / "dagda")) {
    if (!entry.is_regular_file()) continue;
    const auto extension = entry.path().extension();
    if (extension != ".cpp" && extension != ".h") continue;
    const auto relative = entry.path().lexically_relative(root).generic_string();
    if (relative.starts_with("dagda/test/") || relative.starts_with("dagda/fuzz/")) continue;
    out.push_back(relative);
  }
  std::sort(out.begin(), out.end());
  return out;
}

TEST(IocCheck, EveryPatternCatchesWhatItForbids) {
  for (const auto& pattern : patterns()) EXPECT_TRUE(pattern.matches(pattern.example)) << pattern.name;
}

TEST(IocCheck, OursAreNotTheirs) {
  const auto all = patterns();
  const auto find = [&](const std::string& name) { return *std::find_if(all.begin(), all.end(), [&](const Pattern& p) { return p.name == name; }); };
  EXPECT_FALSE(find("clock").matches("const auto t = _time.now();"));
  EXPECT_FALSE(find("thread").matches("const auto cores = std::thread::hardware_concurrency();"));
  EXPECT_FALSE(find("process").matches("_context.time().executor();"));
}

TEST(IocCheck, CommentsAreNotSearched) {
  EXPECT_EQ(strip_comments("a; // getenv\nb;"), "a; \nb;");
  EXPECT_EQ(strip_comments("a; /* getenv\n fork() */ b;"), "a; \n b;");
  EXPECT_EQ(strip_comments("auto s = \"// not a comment\";"), "auto s = \"// not a comment\";");
}

TEST(IocCheck, TheLibraryNamesNothingButWhatIsListed) {
  const std::filesystem::path root(DAGDA_SOURCE_DIR);
  const auto sources = library_sources(root);
  ASSERT_GT(sources.size(), 50U) << "the source tree was not found at " << root;

  const auto all = patterns();
  const auto listed = known();
  std::map<std::string, std::set<std::string>> needed;
  std::string report;
  for (const auto& relative : sources) {
    std::ifstream in(root / relative, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    std::istringstream lines(strip_comments(text.str()));
    std::string line;
    for (int number = 1; std::getline(lines, line); ++number) {
      for (const auto& pattern : all) {
        if (!pattern.matches(line)) continue;
        const auto files = listed.find(pattern.name);
        if (files != listed.end() && files->second.contains(relative))
          needed[pattern.name].insert(relative);
        else
          report += relative + ":" + std::to_string(number) + ": " + pattern.name + ": " + line + "\n";
      }
    }
  }
  EXPECT_TRUE(report.empty()) << "the program's root makes these and hands them in:\n" << report;
  EXPECT_EQ(needed, listed) << "a listed file no longer needs its entry: take it out";
}

}  // namespace
}  // namespace dagda
