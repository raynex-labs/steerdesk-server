#include "release_store.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace {
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Statement Prepare(sqlite3* db, const char* sql) {
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK)
    throw std::runtime_error("Release database operation failed");
  return Statement(stmt, sqlite3_finalize);
}

int Step(sqlite3_stmt* stmt) {
  const int result = sqlite3_step(stmt);
  if (result != SQLITE_ROW && result != SQLITE_DONE)
    throw std::runtime_error("Release database operation failed");
  return result;
}

void Bind(sqlite3_stmt* stmt, int index, const std::string& value) {
  if (sqlite3_bind_text(stmt, index, value.data(),
                        static_cast<int>(value.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK)
    throw std::runtime_error("Release binding failed");
}

std::string Text(sqlite3_stmt* stmt, int column) {
  const auto* text = sqlite3_column_text(stmt, column);
  return text ? reinterpret_cast<const char*>(text) : "";
}

int64_t NowSeconds() { return static_cast<int64_t>(std::time(nullptr)); }

class Transaction {
 public:
  enum Mode { Read, Write };
  Transaction(sqlite3* db, Mode mode) : db_(db) {
    if (sqlite3_exec(db_, mode == Write ? "BEGIN IMMEDIATE" : "BEGIN", nullptr,
                     nullptr, nullptr) != SQLITE_OK)
      throw std::runtime_error("Failed to begin release transaction");
  }
  ~Transaction() {
    if (db_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
  }
  void Commit() {
    if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK)
      throw std::runtime_error("Failed to commit release transaction");
    db_ = nullptr;
  }

 private:
  sqlite3* db_;
};

nlohmann::json PlatformEntry(const nlohmann::json& snapshot,
                             const std::string& platform) {
  for (const auto& entry : snapshot.at("platforms")) {
    if (entry.at("platform") == platform) return entry;
  }
  return nlohmann::json();
}
}  // namespace

ReleaseStore::ReleaseStore(const std::string& db_path, OpenMode mode) {
  const auto path = std::filesystem::path(db_path);
  if (mode == OpenMode::ReadWrite && !path.parent_path().empty())
    std::filesystem::create_directories(path.parent_path());
  const int flags = mode == OpenMode::ReadOnly
                        ? SQLITE_OPEN_READONLY
                        : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  if (sqlite3_open_v2(db_path.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    throw std::runtime_error("Failed to open release database");
  }
  try {
    sqlite3_busy_timeout(db_, 1000);
    if (mode == OpenMode::ReadWrite) {
      if (sqlite3_exec(db_, "PRAGMA journal_mode=WAL; PRAGMA secure_delete=ON;",
                       nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error("Failed to configure release database");
      InitializeSchema();
    }
    LoadPublicPlatforms();
  } catch (...) {
    sqlite3_close(db_);
    db_ = nullptr;
    throw;
  }
}

ReleaseStore::~ReleaseStore() {
  if (db_) sqlite3_close(db_);
}

const std::vector<std::string>& ReleaseStore::Platforms() {
  static const std::vector<std::string> kPlatforms = {
      "windows", "macos", "linux", "android", "ios", "harmony", "web", "cli"};
  return kPlatforms;
}

bool ReleaseStore::IsPlatform(const std::string& platform) {
  const auto& platforms = Platforms();
  return std::find(platforms.begin(), platforms.end(), platform) !=
         platforms.end();
}

bool ReleaseStore::IsValidVersion(const std::string& version) {
  if (version.empty() || version.size() > 64) return false;
  bool has_digit = false;
  for (const char ch : version) {
    const auto byte = static_cast<unsigned char>(ch);
    if (std::isdigit(byte) != 0) {
      has_digit = true;
    } else if (std::isalpha(byte) == 0 && ch != '.' && ch != '-' &&
               ch != '_' && ch != '+') {
      return false;
    }
  }
  return has_digit;
}

void ReleaseStore::InitializeSchema() {
  Transaction transaction(db_, Transaction::Write);
  const char* sql =
      "CREATE TABLE IF NOT EXISTS client_releases ("
      "platform TEXT NOT NULL, version TEXT NOT NULL,"
      "release_notes TEXT NOT NULL DEFAULT '',"
      "download_url TEXT NOT NULL DEFAULT '',"
      "min_supported_version TEXT NOT NULL DEFAULT '',"
      "latest INTEGER NOT NULL DEFAULT 0,"
      "created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL,"
      "PRIMARY KEY (platform, version));"
      // At most one published release per platform.
      "CREATE UNIQUE INDEX IF NOT EXISTS idx_client_releases_latest "
      "ON client_releases(platform) WHERE latest = 1;";
  if (sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
    throw std::runtime_error("Failed to initialize client releases");
  transaction.Commit();
}

void ReleaseStore::LoadPublicPlatforms() {
  auto stmt = Prepare(
      db_,
      "SELECT platform, version, min_supported_version, release_notes, "
      "download_url, updated_at FROM client_releases WHERE latest = 1 "
      "ORDER BY platform");
  auto platforms = nlohmann::json::array();
  while (Step(stmt.get()) == SQLITE_ROW) {
    platforms.push_back(
        {{"platform", Text(stmt.get(), 0)},
         {"latest_version", Text(stmt.get(), 1)},
         {"min_supported_version", Text(stmt.get(), 2)},
         {"release_notes", Text(stmt.get(), 3)},
         {"download_url", Text(stmt.get(), 4)},
         {"published_at", sqlite3_column_int64(stmt.get(), 5)}});
  }
  public_platforms_ = {{"platforms", std::move(platforms)}};
}

nlohmann::json ReleaseStore::List() {
  std::lock_guard<std::mutex> lock(mutex_);
  Transaction snapshot(db_, Transaction::Read);
  auto stmt = Prepare(
      db_,
      "SELECT platform, version, latest, min_supported_version, download_url, "
      "release_notes, created_at, updated_at FROM client_releases "
      "ORDER BY platform, latest DESC, updated_at DESC, version DESC");
  auto items = nlohmann::json::array();
  while (Step(stmt.get()) == SQLITE_ROW) {
    items.push_back(
        {{"platform", Text(stmt.get(), 0)},
         {"version", Text(stmt.get(), 1)},
         {"latest", sqlite3_column_int(stmt.get(), 2) != 0},
         {"min_supported_version", Text(stmt.get(), 3)},
         {"download_url", Text(stmt.get(), 4)},
         {"release_notes", Text(stmt.get(), 5)},
         {"created_at", sqlite3_column_int64(stmt.get(), 6)},
         {"updated_at", sqlite3_column_int64(stmt.get(), 7)}});
  }
  return {{"items", std::move(items)}};
}

nlohmann::json ReleaseStore::PublicPlatforms() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return public_platforms_;
}

ReleaseStore::SaveResult ReleaseStore::Save(
    const std::string& platform, const std::string& version,
    const std::string& release_notes, const std::string& download_url,
    const std::string& min_supported_version, bool publish) {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = NowSeconds();
  Transaction transaction(db_, Transaction::Write);
  if (publish) {
    auto clear = Prepare(db_,
                         "UPDATE client_releases SET latest = 0 "
                         "WHERE platform = ? AND version <> ?");
    Bind(clear.get(), 1, platform);
    Bind(clear.get(), 2, version);
    Step(clear.get());
  }
  auto upsert = Prepare(
      db_,
      "INSERT INTO client_releases (platform, version, release_notes, "
      "download_url, min_supported_version, latest, created_at, updated_at) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
      "ON CONFLICT(platform, version) DO UPDATE SET "
      "release_notes=excluded.release_notes, "
      "download_url=excluded.download_url, "
      "min_supported_version=excluded.min_supported_version, "
      "latest=excluded.latest, updated_at=excluded.updated_at");
  Bind(upsert.get(), 1, platform);
  Bind(upsert.get(), 2, version);
  Bind(upsert.get(), 3, release_notes);
  Bind(upsert.get(), 4, download_url);
  Bind(upsert.get(), 5, min_supported_version);
  sqlite3_bind_int(upsert.get(), 6, publish ? 1 : 0);
  sqlite3_bind_int64(upsert.get(), 7, now);
  sqlite3_bind_int64(upsert.get(), 8, now);
  Step(upsert.get());

  auto select = Prepare(
      db_,
      "SELECT latest, min_supported_version, download_url, release_notes, "
      "created_at, updated_at FROM client_releases "
      "WHERE platform = ? AND version = ?");
  Bind(select.get(), 1, platform);
  Bind(select.get(), 2, version);
  if (Step(select.get()) != SQLITE_ROW)
    throw std::runtime_error("Release write was not persisted");
  SaveResult result;
  result.item = {{"platform", platform},
                 {"version", version},
                 {"latest", sqlite3_column_int(select.get(), 0) != 0},
                 {"min_supported_version", Text(select.get(), 1)},
                 {"download_url", Text(select.get(), 2)},
                 {"release_notes", Text(select.get(), 3)},
                 {"created_at", sqlite3_column_int64(select.get(), 4)},
                 {"updated_at", sqlite3_column_int64(select.get(), 5)}};

  const auto before = PlatformEntry(public_platforms_, platform);
  LoadPublicPlatforms();
  result.public_changed = before != PlatformEntry(public_platforms_, platform);
  transaction.Commit();
  return result;
}

ReleaseStore::DeleteResult ReleaseStore::Delete(const std::string& platform,
                                               const std::string& version) {
  std::lock_guard<std::mutex> lock(mutex_);
  Transaction transaction(db_, Transaction::Write);
  auto remove =
      Prepare(db_, "DELETE FROM client_releases WHERE platform = ? AND version = ?");
  Bind(remove.get(), 1, platform);
  Bind(remove.get(), 2, version);
  Step(remove.get());
  DeleteResult result;
  if (sqlite3_changes(db_) == 0) return result;
  result.removed = true;
  const auto before = public_platforms_;
  LoadPublicPlatforms();
  result.public_changed = before != public_platforms_;
  transaction.Commit();
  return result;
}
