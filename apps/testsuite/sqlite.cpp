/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sqlite3.h>
#include <string>
#include <time.h>
#include <unistd.h>

#include "children.h"

// SQLite's own locking over the system's, from two connections in this process and from a child:
// a writer keeps the other out, readers see each commit, and a writer that exits mid-transaction
// leaves nothing behind. In rollback-journal mode and in WAL mode, whose index is a shared mapping
// of the -shm file. See ports/sqlite/README.md.
namespace desktop::sqlite_test {
namespace {

constexpr int kPatienceMilliseconds = 30000;

struct Checks {
  const std::string &root;
  const char *mode;
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("SQLite on %s in %s mode: %s.", root.c_str(), mode, message);
      ++failures;
    }
    return okay;
  }
};

uint64_t milliseconds() {
  timespec time = {};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000 + static_cast<uint64_t>(time.tv_nsec) / 1000000;
}

bool appears(const std::string &path) {
  auto until = milliseconds() + kPatienceMilliseconds;
  while (access(path.c_str(), F_OK)) {
    if (milliseconds() > until) {
      return false;
    }
    usleep(5000);
  }
  return true;
}

void touch(const std::string &path) { close(open(path.c_str(), O_CREAT | O_WRONLY, 0644)); }

sqlite3 *openDatabase(const std::string &path) {
  sqlite3 *database = nullptr;
  if (sqlite3_open_v2(path.c_str(), &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                      nullptr) != SQLITE_OK) {
    sqlite3_close(database);
    return nullptr;
  }
  return database;
}

int run(sqlite3 *database, const char *statements) {
  return sqlite3_exec(database, statements, nullptr, nullptr, nullptr);
}

// The single integer a query returns, or -1 when it fails.
long long single(sqlite3 *database, const char *query) {
  sqlite3_stmt *statement = nullptr;
  long long value = -1;
  if (sqlite3_prepare_v2(database, query, -1, &statement, nullptr) == SQLITE_OK &&
      sqlite3_step(statement) == SQLITE_ROW) {
    value = sqlite3_column_int64(statement, 0);
  }
  sqlite3_finalize(statement);
  return value;
}

void removeDatabase(const std::string &path) {
  for (const char *suffix : {"", "-journal", "-wal", "-shm", ".ready", ".release"}) {
    unlink((path + suffix).c_str());
  }
}

void sharesDatabase(Checks &checks, const std::string &path) {
  removeDatabase(path);
  auto wal = !strcmp(checks.mode, "WAL");

  auto *first = openDatabase(path);
  auto *second = openDatabase(path);
  if (!checks.check(first && second, "opening the database twice failed")) {
    sqlite3_close(first);
    sqlite3_close(second);
    return;
  }

  checks.check(!run(first, wal ? "PRAGMA journal_mode=WAL" : "PRAGMA journal_mode=DELETE"),
               "choosing the journal mode failed");
  checks.check(!run(first, "CREATE TABLE t(x)"), "creating a table failed");

  // Two connections in one process: one writer at a time, and the other reads what was committed.
  checks.check(!run(first, "BEGIN IMMEDIATE; INSERT INTO t VALUES (1)"), "the first write failed");
  checks.check(run(second, "BEGIN IMMEDIATE") == SQLITE_BUSY,
               "a second writer in this process was not kept out");
  checks.check(single(second, "SELECT count(*) FROM t") == 0,
               "the other connection read the uncommitted row");
  checks.check(!run(first, "COMMIT"), "committing failed");
  checks.check(single(second, "SELECT count(*) FROM t") == 1,
               "the other connection missed the commit");

  // A child takes the write lock, writes, and exits without committing.
  auto ready = path + ".ready";
  auto release = path + ".release";
  auto hold = std::string("--sqlite=hold:") + path;
  checks.failures += runTestSuiteChild(hold.c_str(), 0, {}, [&](LaunchedChild &) {
    if (!checks.check(appears(ready), "the child never began its transaction")) {
      touch(release);
      return 0;
    }

    checks.check(run(first, "BEGIN IMMEDIATE") == SQLITE_BUSY,
                 "a writer here was not kept out by the child's");
    if (wal) {
      checks.check(single(second, "SELECT count(*) FROM t") == 1,
                   "a reader was held up by the child's write");
    } else {
      checks.check(single(second, "SELECT count(*) FROM t") == -1,
                   "a reader was not held up by the child's exclusive lock");
    }
    touch(release);
    return 0;
  });

  checks.check(single(first, "SELECT count(*) FROM t") == 1,
               "the child's uncommitted row survived it");
  checks.check(!run(first, "INSERT INTO t VALUES (2)"), "writing after the child failed");

  // A child that commits, which both connections then see.
  auto insert = std::string("--sqlite=insert:") + path;
  checks.failures += runTestSuiteChild(insert.c_str(), 0, {}, {});
  checks.check(single(first, "SELECT sum(x) FROM t") == 6, "the child's commit was not seen");
  checks.check(single(second, "SELECT sum(x) FROM t") == 6,
               "the other connection missed the child's commit");

  sqlite3_stmt *statement = nullptr;
  auto intact =
      sqlite3_prepare_v2(first, "PRAGMA integrity_check", -1, &statement, nullptr) == SQLITE_OK &&
      sqlite3_step(statement) == SQLITE_ROW &&
      !strcmp(reinterpret_cast<const char *>(sqlite3_column_text(statement, 0)), "ok");
  sqlite3_finalize(statement);
  checks.check(intact, "the integrity check failed");

  sqlite3_close(second);
  sqlite3_close(first);
  removeDatabase(path);
}
} // namespace

int usesSqlite(const std::string &root) {
  int failures = 0;
  for (const char *mode : {"rollback", "WAL"}) {
    Checks checks{root, mode};
    sharesDatabase(checks, root + "/sqlite-test.db");
    failures += checks.failures;
  }
  return failures;
}

// The child's half: `request` is what follows --sqlite=.
int sqliteChild(const char *request) {
  constexpr const char kHold[] = "hold:";
  constexpr const char kInsert[] = "insert:";
  auto holding = !strncmp(request, kHold, sizeof(kHold) - 1);
  if (!holding && strncmp(request, kInsert, sizeof(kInsert) - 1)) {
    return 2;
  }

  std::string path = request + (holding ? sizeof(kHold) : sizeof(kInsert)) - 1;
  auto *database = openDatabase(path);
  if (!database) {
    return 1;
  }

  if (!holding) {
    auto failed = run(database, "INSERT INTO t VALUES (3)");
    sqlite3_close(database);
    return failed ? 1 : 0;
  }

  // Exclusive, which in rollback mode keeps readers out too; WAL mode has only the write lock.
  if (run(database, "BEGIN EXCLUSIVE; INSERT INTO t VALUES (100)")) {
    return 1;
  }
  touch(path + ".ready");

  // Ends holding the transaction, as a crash would.
  return appears(path + ".release") ? 0 : 1;
}
} // namespace desktop::sqlite_test
