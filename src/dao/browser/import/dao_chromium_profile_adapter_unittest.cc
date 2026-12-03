// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/import/dao_chromium_profile_adapter.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/string_view_util.h"
#include "base/task/single_thread_task_runner.h"
#include "base/test/run_until.h"
#include "base/test/scoped_path_override.h"
#include "base/test/task_environment.h"
#include "base/test/test_future.h"
#include "base/threading/thread_restrictions.h"
#include "build/build_config.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "components/sessions/core/command_storage_backend.h"
#include "components/sessions/core/serialized_navigation_entry.h"
#include "components/sessions/core/session_service_commands.h"
#include "components/sessions/core/session_types.h"
#include "content/public/test/browser_test.h"
#include "dao/browser/import/dao_migration_service.h"
#include "dao/browser/import/dao_migration_service_factory.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "sql/test/test_helpers.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace dao::import {
namespace {

class FakePasswordDecryptor : public PasswordDecryptor {
public:
  std::optional<std::u16string>
  Decrypt(base::span<const uint8_t> encrypted_value) override {
    if (std::string(base::as_string_view(encrypted_value)) != "cipher") {
      return std::nullopt;
    }
    return u"secret";
  }
};

TEST(DaoChromiumProfileAdapterTest, ReadsBookmarkHierarchyAndToolbarOrigin) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Bookmarks"),
      R"({"roots":{"bookmark_bar":{"type":"folder","name":"Bookmarks bar","children":[{"type":"folder","name":"Work","children":[{"type":"url","name":"Docs","url":"https://docs.example/","date_added":"13300000000000000"}]}]},"other":{"type":"folder","name":"Other bookmarks","children":[{"type":"url","name":"News","url":"https://news.example/"}]}}})"));

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  ReadBatch<BookmarkEntry> batch = adapter.ReadBookmarks();

  ASSERT_TRUE(batch.success);
  ASSERT_EQ(3u, batch.records.size());
  EXPECT_TRUE(batch.records[0].is_folder);
  EXPECT_EQ(u"Work", batch.records[0].title);
  EXPECT_TRUE(batch.records[1].in_toolbar);
  EXPECT_EQ(std::vector<std::u16string>({u"Work"}), batch.records[1].path);
  EXPECT_EQ("https://docs.example/", batch.records[1].url.spec());
  EXPECT_FALSE(batch.records[2].in_toolbar);
  EXPECT_EQ(3u, adapter.CountCandidates(DataCategory::kBookmarks));
}

TEST(DaoChromiumProfileAdapterTest, ReadsHistoryVisitsInStableOrder) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  sql::Database database(sql::test::kTestTag);
  ASSERT_TRUE(database.Open(profile_dir.GetPath().AppendASCII("History")));
  ASSERT_TRUE(database.Execute(
      "CREATE TABLE urls (id INTEGER PRIMARY KEY, url LONGVARCHAR, title "
      "LONGVARCHAR)"));
  ASSERT_TRUE(database.Execute(
      "CREATE TABLE visits (id INTEGER PRIMARY KEY, url INTEGER, visit_time "
      "INTEGER)"));
  ASSERT_TRUE(database.Execute(
      "INSERT INTO urls VALUES (1, 'https://example.com/', 'Example')"));
  ASSERT_TRUE(
      database.Execute("INSERT INTO visits VALUES (2, 1, 13300000000000002), "
                       "(1, 1, 13300000000000001)"));
  database.Close();

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  ReadBatch<HistoryVisit> batch = adapter.ReadHistory();

  ASSERT_TRUE(batch.success);
  ASSERT_EQ(2u, batch.records.size());
  EXPECT_LT(batch.records[0].visit_time, batch.records[1].visit_time);
  EXPECT_EQ(u"Example", batch.records[0].title);
  EXPECT_EQ(2u, adapter.CountCandidates(DataCategory::kHistory));
}

TEST(DaoChromiumProfileAdapterTest, PreservesParentPathAfterNestedFolder) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Bookmarks"),
      R"({"roots":{"bookmark_bar":{"children":[{"type":"folder","name":"Parent","children":[{"type":"folder","name":"Child","children":[]},{"type":"url","name":"Sibling","url":"https://example.com/"}]}]}}})"));
  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  const auto batch = adapter.ReadBookmarks();
  ASSERT_TRUE(batch.success);
  ASSERT_EQ(3u, batch.records.size());
  EXPECT_EQ(std::vector<std::u16string>({u"Parent"}), batch.records[2].path);
}

TEST(DaoChromiumProfileAdapterTest, ReadsSavedSessionWithoutRotatingItAway) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  const auto window = SessionID::NewUnique();
  const auto tab = SessionID::NewUnique();
  sessions::SerializedNavigationEntry navigation;
  navigation.set_index(0);
  navigation.set_virtual_url(GURL("https://example.com/session"));
  navigation.set_title(u"Saved tab");
  std::vector<std::unique_ptr<sessions::SessionCommand>> commands;
  commands.push_back(sessions::CreateSetWindowTypeCommand(
      window, sessions::SessionWindow::TYPE_NORMAL));
  commands.push_back(sessions::CreateSetTabWindowCommand(window, tab));
  commands.push_back(sessions::CreateSetTabIndexInWindowCommand(tab, 0));
  commands.push_back(sessions::CreateUpdateTabNavigationCommand(tab, navigation));
  commands.push_back(sessions::CreateSetSelectedNavigationIndexCommand(tab, 0));
  {
    auto backend = base::MakeRefCounted<sessions::CommandStorageBackend>(
        base::SingleThreadTaskRunner::GetCurrentDefault(), profile_dir.GetPath(),
        sessions::CommandStorageManager::SessionType::kSessionRestore, nullptr);
    backend->AppendCommands(std::move(commands), true, base::DoNothing());
  }

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  const auto batch = adapter.ReadTabs();
  ASSERT_TRUE(batch.success) << batch.error_code;
  ASSERT_EQ(1u, batch.records.size());
  EXPECT_EQ(navigation.virtual_url(), batch.records[0].url);
  EXPECT_EQ(u"Saved tab", batch.records[0].title);
  EXPECT_EQ(1u, adapter.CountCandidates(DataCategory::kTabs));
}

#if BUILDFLAG(IS_WIN) || BUILDFLAG(IS_MAC)
using DaoMigrationSessionBrowserTest = InProcessBrowserTest;

IN_PROC_BROWSER_TEST_F(DaoMigrationSessionBrowserTest,
                       CountsAndImportsOnlyReadableTabSessions) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  base::ScopedTempDir app_data;
  ASSERT_TRUE(app_data.CreateUniqueTempDir());
#if BUILDFLAG(IS_WIN)
  base::ScopedPathOverride override_app_data(base::DIR_LOCAL_APP_DATA,
                                            app_data.GetPath());
  const auto root = app_data.GetPath().AppendASCII("Google/Chrome/User Data");
#else
  base::ScopedPathOverride override_app_data(base::DIR_APP_DATA,
                                            app_data.GetPath());
  const auto root = app_data.GetPath().AppendASCII("Google/Chrome");
#endif
  const auto profile = root.AppendASCII("Default");
  ASSERT_TRUE(base::CreateDirectory(profile));
  ASSERT_TRUE(base::WriteFile(root.AppendASCII("Local State"),
                              R"({"profile":{"info_cache":{"Default":{}}}})"));
  auto* service = DaoMigrationServiceFactory::GetForProfile(GetProfile());
  base::test::TestFuture<std::vector<SourceProfile>> detected;
  service->DetectSources(detected.GetCallback());
  const auto& sources = detected.Get();
  const auto source = std::ranges::find(sources, SourceKind::kChrome,
                                        &SourceProfile::kind);
  ASSERT_NE(sources.end(), source);

  auto check_import = [&](std::optional<uint64_t> count,
                          CategoryPhase expected_phase, uint64_t imported) {
    base::test::TestFuture<std::optional<uint64_t>> counted;
    service->CountSourceItems(source->id, DataCategory::kTabs,
                              counted.GetCallback());
    EXPECT_EQ(count, counted.Get());
    ASSERT_TRUE(service->Start(source->id, {DataCategory::kTabs}));
    ASSERT_TRUE(base::test::RunUntil([&] {
      return IsTerminalPhase(service->GetState()->category_states.front().phase);
    }));
    const auto state = service->GetState()->category_states.front();
    EXPECT_EQ(expected_phase, state.phase);
    EXPECT_EQ(imported, state.result.imported);
    if (expected_phase == CategoryPhase::kFailed) {
      EXPECT_EQ("session_read_failed", state.error_code);
    }
  };
  check_import(0, CategoryPhase::kSucceeded, 0);

  const auto encrypted = profile.AppendASCII("Sessions_Encrypted");
  ASSERT_TRUE(base::CreateDirectory(encrypted));
  ASSERT_TRUE(base::WriteFile(encrypted.AppendASCII("Tabs_10"), "closed tabs"));
  ASSERT_TRUE(base::WriteFile(encrypted.AppendASCII("Session_backup"), "junk"));
  check_import(0, CategoryPhase::kSucceeded, 0);
  ASSERT_TRUE(base::WriteFile(encrypted.AppendASCII("Session_11"), "opaque"));
  check_import(std::nullopt, CategoryPhase::kFailed, 0);
  ASSERT_TRUE(base::CreateDirectory(profile.AppendASCII("Sessions")));
  check_import(std::nullopt, CategoryPhase::kFailed, 0);

  const auto window = SessionID::NewUnique();
  const auto tab = SessionID::NewUnique();
  sessions::SerializedNavigationEntry navigation;
  navigation.set_index(0);
  navigation.set_virtual_url(GURL("https://import.example/"));
  auto save_session = [&](bool corrupt) {
    std::vector<std::unique_ptr<sessions::SessionCommand>> commands;
    commands.push_back(std::make_unique<sessions::SessionCommand>(132, 0));
    commands.push_back(sessions::CreateSetWindowTypeCommand(
        window, sessions::SessionWindow::TYPE_NORMAL));
    commands.push_back(sessions::CreateSetTabWindowCommand(window, tab));
    commands.push_back(
        sessions::CreateUpdateTabNavigationCommand(tab, navigation));
    if (corrupt) {
      // SetTabWindow needs two IDs. The command framing itself is intact.
      commands.push_back(std::make_unique<sessions::SessionCommand>(0, 0));
    }
    auto backend = base::MakeRefCounted<sessions::CommandStorageBackend>(
        base::SingleThreadTaskRunner::GetCurrentDefault(), profile,
        sessions::CommandStorageManager::SessionType::kSessionRestore, nullptr);
    backend->AppendCommands(std::move(commands), true, base::DoNothing());
  };
  save_session(true);
  check_import(std::nullopt, CategoryPhase::kFailed, 0);
  save_session(false);
  check_import(1, CategoryPhase::kSucceeded, 1);
}
#endif

TEST(DaoChromiumProfileAdapterTest, DistinguishesMissingAndTruncatedSessions) {
  base::test::TaskEnvironment task_environment;
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(
      base::CreateDirectory(profile_dir.GetPath().AppendASCII("Sessions")));
  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  const auto empty = adapter.ReadTabCommands();
  EXPECT_TRUE(empty.success);
  EXPECT_TRUE(empty.records.empty());

  base::FilePath session_file;
  {
    auto backend = base::MakeRefCounted<sessions::CommandStorageBackend>(
        base::SingleThreadTaskRunner::GetCurrentDefault(), profile_dir.GetPath(),
        sessions::CommandStorageManager::SessionType::kSessionRestore, nullptr);
    std::vector<std::unique_ptr<sessions::SessionCommand>> commands;
    commands.push_back(sessions::CreateSetWindowTypeCommand(
        SessionID::NewUnique(), sessions::SessionWindow::TYPE_NORMAL));
    backend->AppendCommands(std::move(commands), true, base::DoNothing());
    session_file = backend->current_path_for_testing();
  }
  // Append a command size without its payload after the readable command.
  ASSERT_TRUE(base::AppendToFile(session_file, "xx"));
  const auto truncated = adapter.ReadTabCommands();
  EXPECT_FALSE(truncated.success);
  EXPECT_EQ("session_read_failed", truncated.error_code);
  EXPECT_TRUE(truncated.records.empty());
}

TEST(DaoChromiumProfileAdapterTest, ReadsExtensionEnabledState) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Preferences"),
      R"({"extensions":{"settings":{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa":{"state":1,"from_webstore":true,"manifest":{"name":"Enabled"}},"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb":{"state":0,"from_webstore":true,"manifest":{"name":"Disabled"}},"cccccccccccccccccccccccccccccccc":{"state":1,"manifest":{"name":"Component"}}}}})"));

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  ReadBatch<ExtensionEntry> batch = adapter.ReadExtensions();

  ASSERT_TRUE(batch.success);
  ASSERT_EQ(2u, batch.records.size());
  EXPECT_EQ("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", batch.records[0].id);
  EXPECT_TRUE(batch.records[0].enabled);
  EXPECT_FALSE(batch.records[1].enabled);
  EXPECT_EQ(2u, adapter.CountCandidates(DataCategory::kExtensions));
}

TEST(DaoChromiumProfileAdapterTest, ReadsProtectedExtensionsAndOverridesById) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Preferences"),
      R"({"extensions":{"settings":{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa":{"state":1,"from_webstore":true},"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb":{"state":1,"from_webstore":true}}}})"));
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Secure Preferences"),
      R"({"extensions":{"settings":{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa":{"state":0,"from_webstore":true},"cccccccccccccccccccccccccccccccc":{"state":1,"from_webstore":true}}}})"));

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  const auto batch = adapter.ReadExtensions();

  ASSERT_TRUE(batch.success);
  ASSERT_EQ(3u, batch.records.size());
  EXPECT_EQ("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", batch.records[0].id);
  EXPECT_FALSE(batch.records[0].enabled);
  EXPECT_TRUE(batch.records[1].enabled);
  EXPECT_TRUE(batch.records[2].enabled);
  EXPECT_EQ(3u, adapter.CountCandidates(DataCategory::kExtensions));
}

TEST(DaoChromiumProfileAdapterTest, ReadsExtensionsOnlyInSecurePreferences) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Preferences"), "{}"));
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Secure Preferences"),
      R"({"extensions":{"settings":{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa":{"state":1,"from_webstore":true}}}})"));

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  EXPECT_EQ(1u, adapter.CountCandidates(DataCategory::kExtensions));
}

TEST(DaoChromiumProfileAdapterTest, RejectsCorruptSecurePreferences) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Preferences"), "{}"));
  ASSERT_TRUE(base::WriteFile(
      profile_dir.GetPath().AppendASCII("Secure Preferences"), "{"));

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());
  EXPECT_FALSE(adapter.ReadExtensions().success);
  EXPECT_FALSE(adapter.CountCandidates(DataCategory::kExtensions).has_value());
}

TEST(DaoChromiumProfileAdapterTest, ReadsPasswordMetadataWithDecryptor) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  sql::Database database(sql::test::kTestTag);
  ASSERT_TRUE(database.Open(profile_dir.GetPath().AppendASCII("Login Data")));
  ASSERT_TRUE(database.Execute(
      "CREATE TABLE logins (origin_url VARCHAR, username_value VARCHAR, "
      "password_value BLOB, signon_realm VARCHAR, date_created INTEGER, "
      "blacklisted_by_user INTEGER)"));
  {
    sql::Statement insert(database.GetUniqueStatement(
        "INSERT INTO logins VALUES (?, ?, ?, ?, ?, 0)"));
    insert.BindString(0, "https://example.com/login");
    insert.BindString16(1, u"person@example.com");
    insert.BindBlob(2, base::as_byte_span(std::string_view("cipher")));
    insert.BindString(3, "https://example.com/");
    insert.BindInt64(4, 13300000000000000);
    ASSERT_TRUE(insert.Run());
  }
  database.Close();

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath(),
                                    std::make_unique<FakePasswordDecryptor>());
  ReadBatch<PasswordEntry> batch = adapter.ReadPasswords();

  ASSERT_TRUE(batch.success);
  ASSERT_EQ(1u, batch.records.size());
  EXPECT_EQ(u"person@example.com", batch.records[0].username);
  EXPECT_EQ(u"secret", batch.records[0].password);
  EXPECT_EQ("https://example.com/", batch.records[0].signon_realm);
}

TEST(DaoChromiumProfileAdapterTest,
     CountsPasswordCandidatesWithoutDecryptingThem) {
  base::ScopedTempDir profile_dir;
  ASSERT_TRUE(profile_dir.CreateUniqueTempDir());
  sql::Database database(sql::test::kTestTag);
  ASSERT_TRUE(database.Open(profile_dir.GetPath().AppendASCII("Login Data")));
  ASSERT_TRUE(
      database.Execute("CREATE TABLE logins (blacklisted_by_user INTEGER)"));
  ASSERT_TRUE(database.Execute("INSERT INTO logins VALUES (0), (0), (1)"));
  database.Close();

  DaoChromiumProfileAdapter adapter(profile_dir.GetPath());

  EXPECT_EQ(2u, adapter.CountCandidates(DataCategory::kPasswords));
}

} // namespace
} // namespace dao::import
