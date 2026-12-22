#include "release_store.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

int main() {
  int failures = 0;
  auto expect = [&failures](bool condition, const std::string& message) {
    if (!condition) {
      std::cerr << "FAIL: " << message << std::endl;
      ++failures;
    }
  };

  expect(ReleaseStore::IsPlatform("windows"), "windows is a release platform");
  expect(ReleaseStore::IsPlatform("harmony"), "harmony is a release platform");
  expect(!ReleaseStore::IsPlatform("Windows"), "platforms are case-sensitive");
  expect(!ReleaseStore::IsPlatform("solaris"), "unknown platforms are rejected");
  expect(ReleaseStore::IsValidVersion("1.0.0"), "1.0.0 is a valid version");
  expect(ReleaseStore::IsValidVersion("2026.09.24.1"), "date versions are valid");
  expect(ReleaseStore::IsValidVersion("v1.2.3-20260101-abc"),
         "suffixed versions are valid");
  expect(!ReleaseStore::IsValidVersion(""), "empty versions are rejected");
  expect(!ReleaseStore::IsValidVersion("1 0"), "versions reject spaces");
  expect(!ReleaseStore::IsValidVersion("abc"), "versions require a digit");
  expect(!ReleaseStore::IsValidVersion(std::string(65, '1')),
         "versions are limited to 64 bytes");

  const auto db_path =
      std::filesystem::temp_directory_path() /
      ("steerdesk_release_store_test_" +
       std::to_string(std::chrono::steady_clock::now()
                          .time_since_epoch()
                          .count()) +
       ".db");
  {
    ReleaseStore store(db_path.string());
    expect(store.List().at("items").empty(), "a new registry has no releases");
    expect(store.PublicPlatforms().at("platforms").empty(),
           "nothing is published initially");

    auto draft =
        store.Save("windows", "1.0.0", "notes", "https://example.com/a.exe", "",
                   false);
    expect(draft.item.at("latest") == false,
           "an unpublished save is not the latest release");
    expect(!draft.public_changed,
           "an unpublished save leaves the public snapshot unchanged");

    auto published = store.Save("windows", "1.1.0", "notes",
                                "https://example.com/b.exe", "1.0.0", true);
    expect(published.item.at("latest") == true,
           "a published save is marked latest");
    expect(published.public_changed, "publishing changes the public snapshot");
    auto platforms = store.PublicPlatforms().at("platforms");
    expect(platforms.size() == 1 && platforms[0].at("platform") == "windows" &&
               platforms[0].at("latest_version") == "1.1.0" &&
               platforms[0].at("min_supported_version") == "1.0.0" &&
               platforms[0].at("download_url") == "https://example.com/b.exe",
           "the public snapshot reports the published release");

    auto withdrawn = store.Save("windows", "1.0.0", "notes",
                                "https://example.com/a.exe", "", true);
    expect(withdrawn.public_changed,
           "publishing another release changes the public snapshot");
    platforms = store.PublicPlatforms().at("platforms");
    expect(platforms.size() == 1 && platforms[0].at("latest_version") == "1.0.0",
           "publishing an older release withdraws the previous one");

    auto items = store.List().at("items");
    expect(items.size() == 2, "withdrawn releases stay in the admin list");
    int latest_count = 0;
    for (const auto& item : items) latest_count += item.at("latest") == true;
    expect(latest_count == 1, "one release per platform is latest");

    store.Save("macos", "2.0.0", "", "", "", true);
    expect(store.PublicPlatforms().at("platforms").size() == 2,
           "platforms publish independently");

    store.Save("windows", "1.0.0", "edited", "https://example.com/a.exe", "",
               false);
    platforms = store.PublicPlatforms().at("platforms");
    bool windows_published = false;
    for (const auto& entry : platforms)
      windows_published = windows_published || entry.at("platform") == "windows";
    expect(!windows_published,
           "withdrawing the latest release removes it from the public snapshot");

    const auto withdrawn_removed = store.Delete("windows", "1.0.0");
    expect(withdrawn_removed.removed && !withdrawn_removed.public_changed,
           "deleting a withdrawn release leaves the public snapshot alone");
    expect(!store.Delete("windows", "1.0.0").removed,
           "deleting a missing release reports false");

    store.Save("windows", "1.1.0", "notes", "https://example.com/b.exe", "",
               true);
    const auto published_removed = store.Delete("windows", "1.1.0");
    expect(published_removed.removed && published_removed.public_changed,
           "deleting the published release changes the public snapshot");
  }
  {
    ReleaseStore reopened(db_path.string(), ReleaseStore::OpenMode::ReadOnly);
    expect(reopened.List().at("items").size() == 1,
           "stored releases survive a reopen");
    const auto platforms = reopened.PublicPlatforms().at("platforms");
    expect(platforms.size() == 1 &&
               platforms[0].at("platform") == "macos",
           "the read-only store sees the published snapshot");
  }
  std::filesystem::remove(db_path);
  std::filesystem::remove(db_path.string() + "-wal");
  std::filesystem::remove(db_path.string() + "-shm");
  return failures == 0 ? 0 : 1;
}
