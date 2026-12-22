#ifndef _RELEASE_STORE_H_
#define _RELEASE_STORE_H_

#include <sqlite3.h>

#include <cstdint>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

// Client release registry. Owns its schema on the shared database file and
// keeps the published snapshot in memory, so public version lookups never
// touch SQLite.
class ReleaseStore {
 public:
  enum class OpenMode { ReadWrite, ReadOnly };
  explicit ReleaseStore(const std::string& db_path,
                        OpenMode mode = OpenMode::ReadWrite);
  ~ReleaseStore();
  ReleaseStore(const ReleaseStore&) = delete;
  ReleaseStore& operator=(const ReleaseStore&) = delete;

  // Release channels; must match the admin page choices.
  static const std::vector<std::string>& Platforms();
  static bool IsPlatform(const std::string& platform);
  // Accepts 1.0.0, 2026.09.24.1 and v1.2.3-20260101-abc: 1-64 ASCII
  // characters of [0-9A-Za-z._+-] containing at least one digit.
  static bool IsValidVersion(const std::string& version);

  // Every stored release, newest first within each platform.
  nlohmann::json List();

  // {"platforms": [...]} with the latest published release per platform.
  nlohmann::json PublicPlatforms() const;

  struct SaveResult {
    nlohmann::json item;
    bool public_changed = false;
  };
  // Upserts (platform, version). publish=true makes it the platform's latest
  // release and withdraws the previous one; publish=false on the latest
  // release leaves the platform without a published version.
  SaveResult Save(const std::string& platform, const std::string& version,
                  const std::string& release_notes,
                  const std::string& download_url,
                  const std::string& min_supported_version, bool publish);
  struct DeleteResult {
    bool removed = false;
    bool public_changed = false;
  };
  DeleteResult Delete(const std::string& platform, const std::string& version);

 private:
  void InitializeSchema();
  void LoadPublicPlatforms();
  sqlite3* db_ = nullptr;
  mutable std::mutex mutex_;
  nlohmann::json public_platforms_;
};

#endif