// One connection to MariaDB: running statements, kept prepared ones, joining
// again. What other files may use from here is listed in database_manager.hpp.

#include "csgo_project/database_manager.hpp"

#if HAVE_MARIADB
#include <mysql.h>
#endif

#include "csgo_project/launcher_log.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace cs {

namespace {

// Database names are the only identifier we ever splice into SQL (CREATE
// DATABASE cannot be parameterised). Restrict them to a safe character set.
// Only data statements are kept prepared (see statementCache_). Table set-up
// (CREATE, ALTER and the like) runs once and is not worth a slot.
bool is_cacheable_statement(const std::string& sql)
{
    std::size_t at = 0;
    while (at < sql.size() && (std::isspace(static_cast<unsigned char>(sql[at])) != 0 || sql[at] == '(')) {
        ++at;
    }
    std::string word;
    while (at < sql.size() && std::isalpha(static_cast<unsigned char>(sql[at])) != 0 && word.size() < 8) {
        word.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(sql[at]))));
        ++at;
    }
    return word == "SELECT" || word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "REPLACE" ||
           word == "WITH";
}

bool is_safe_identifier(const std::string& name)
{
    if (name.empty() || name.size() > 64) {
        return false;
    }
    for (const char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '_') {
            return false;
        }
    }
    return true;
}

}  // namespace

DatabaseManager::~DatabaseManager()
{
    disconnect();
}

// Connects using the given settings. If the configured database does not exist
// yet it is created (CREATE DATABASE IF NOT EXISTS, utf8mb4).
bool DatabaseManager::connect(const DatabaseSettings& settings)
{
#if HAVE_MARIADB
    disconnect();

    if (!is_safe_identifier(settings.database)) {
        lastError_ = "Invalid database name (use letters, digits and underscores only).";
        return false;
    }

    connection_ = mysql_init(nullptr);
    if (!connection_) {
        lastError_ = "mysql_init failed (out of memory).";
        return false;
    }

    unsigned int timeout = settings.connectTimeoutSeconds > 0 ? static_cast<unsigned int>(settings.connectTimeoutSeconds) : 4U;
    unsigned int readTimeout =
        settings.readTimeoutSeconds > 0 ? static_cast<unsigned int>(settings.readTimeoutSeconds) : timeout;
    mysql_options(connection_, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    mysql_options(connection_, MYSQL_OPT_READ_TIMEOUT, &readTimeout);
    mysql_options(connection_, MYSQL_OPT_WRITE_TIMEOUT, &readTimeout);
    mysql_options(connection_, MYSQL_SET_CHARSET_NAME, "utf8mb4");

    // 8 Nov 2026: the DATABASE gives up on a statement too, half a second
    // before this connection stops waiting for it. Before, only this side
    // gave up: the database carried on, and the host's database check that
    // evening found five statements from closed hosts still running after 16
    // to 37 minutes, reading 18 GB tables and starving everything else. A
    // statement stopped this way is undone by the database, so nothing is
    // half applied, and the connection stays usable. Older servers that do not
    // know the setting simply refuse it, which changes nothing.
    const auto limit_statements_on_server = [this, readTimeout]() {
        const double limitSeconds = readTimeout > 1U ? static_cast<double>(readTimeout) - 0.5 : 1.0;
        char sql[96];
        std::snprintf(sql, sizeof(sql), "SET SESSION max_statement_time = %.1f", limitSeconds);
        if (mysql_real_query(connection_, sql, static_cast<unsigned long>(std::strlen(sql))) != 0) {
            log_warn("db", std::string("the database refused a statement time limit: ") + mysql_error(connection_));
        }
    };

    // First try connecting straight to the configured database.
    if (mysql_real_connect(connection_, settings.host.c_str(), settings.user.c_str(),
                           settings.password.c_str(), settings.database.c_str(),
                           settings.port, nullptr, 0) != nullptr) {
        settings_ = settings;
        settingsValid_ = true;
        inTransaction_ = false;
        stats_ = Stats{};
        limit_statements_on_server();
        // Phase 0 (M24): local or remote decides which repairs matter -- a
        // remote database makes every statement a network round trip, and
        // Phase 2's pool and statement cache come before its lock split.
        log_info("db", "connected to MariaDB at " + settings.host + ":" + std::to_string(settings.port) +
                           (is_local() ? " (local)" : " (REMOTE - every statement is a network round trip)"));
        return true;
    }

    const unsigned int connectError = mysql_errno(connection_);
    if (connectError != 1049U) {  // 1049 = ER_BAD_DB_ERROR (unknown database)
        lastError_ = mysql_error(connection_);
        mysql_close(connection_);
        connection_ = nullptr;
        return false;
    }

    // Database missing: connect without one, create it, then select it.
    mysql_close(connection_);
    connection_ = mysql_init(nullptr);
    if (!connection_) {
        lastError_ = "mysql_init failed (out of memory).";
        return false;
    }
    mysql_options(connection_, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    mysql_options(connection_, MYSQL_SET_CHARSET_NAME, "utf8mb4");

    if (mysql_real_connect(connection_, settings.host.c_str(), settings.user.c_str(),
                           settings.password.c_str(), nullptr,
                           settings.port, nullptr, 0) == nullptr) {
        lastError_ = mysql_error(connection_);
        mysql_close(connection_);
        connection_ = nullptr;
        return false;
    }

    const std::string createSql =
        "CREATE DATABASE IF NOT EXISTS `" + settings.database +
        "` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci";
    if (mysql_real_query(connection_, createSql.c_str(), static_cast<unsigned long>(createSql.size())) != 0 ||
        mysql_select_db(connection_, settings.database.c_str()) != 0) {
        lastError_ = mysql_error(connection_);
        mysql_close(connection_);
        connection_ = nullptr;
        return false;
    }

    settings_ = settings;
    settingsValid_ = true;
    inTransaction_ = false;
    stats_ = Stats{};
    limit_statements_on_server();
    log_info("db", "created and connected to MariaDB at " + settings.host + ":" + std::to_string(settings.port) +
                       (is_local() ? " (local)" : " (REMOTE - every statement is a network round trip)"));
    return true;
#else
    (void)settings;
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

void DatabaseManager::disconnect()
{
#if HAVE_MARIADB
    if (connection_) {
        // Closing the connection first detaches every kept statement from it,
        // so closing them afterwards only frees memory and sends nothing down
        // a connection that may already be dead.
        mysql_close(connection_);
        connection_ = nullptr;
    }
    close_cached_statements();
#else
    connection_ = nullptr;
#endif
}

void DatabaseManager::close_cached_statements()
{
#if HAVE_MARIADB
    for (auto& entry : statementCache_) {
        mysql_stmt_close(entry.second.statement);
    }
#endif
    statementCache_.clear();
    statementLru_.clear();
}

bool DatabaseManager::is_connected() const
{
#if HAVE_MARIADB
    return connection_ != nullptr;
#else
    return false;
#endif
}

bool DatabaseManager::execute(const std::string& sql, const std::vector<DbValue>& params)
{
#if HAVE_MARIADB
    return run_statement(sql, params, nullptr);
#else
    (void)sql;
    (void)params;
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

// Executes a SELECT and collects every row.
bool DatabaseManager::query(const std::string& sql, const std::vector<DbValue>& params, std::vector<DbRow>& rows)
{
#if HAVE_MARIADB
    rows.clear();
    return run_statement(sql, params, &rows);
#else
    (void)sql;
    (void)params;
    rows.clear();
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

bool DatabaseManager::begin_transaction()
{
#if HAVE_MARIADB
    // Safe to retry on a dead connection — nothing is pending yet.
    if (!run_simple("START TRANSACTION", /*allowReconnectRetry=*/true)) {
        return false;
    }
    inTransaction_ = true;
    return true;
#else
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

bool DatabaseManager::commit()
{
#if HAVE_MARIADB
    // Never retried: if the connection died mid-transaction the server has
    // already rolled everything back, and "retrying" a COMMIT on a fresh
    // connection would silently commit nothing.
    inTransaction_ = false;
    return run_simple("COMMIT", /*allowReconnectRetry=*/false);
#else
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

bool DatabaseManager::rollback()
{
#if HAVE_MARIADB
    inTransaction_ = false;
    return run_simple("ROLLBACK", /*allowReconnectRetry=*/false);
#else
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

bool DatabaseManager::is_connection_lost_error(unsigned int errorCode)
{
    return errorCode == 2006U ||  // CR_SERVER_GONE_ERROR
           errorCode == 2013U ||  // CR_SERVER_LOST
           errorCode == 2055U ||  // CR_SERVER_LOST_EXTENDED
           errorCode == 1927U;    // ER_CONNECTION_KILLED
}

// Drops the dead handle and reopens it with the settings from the last
// successful connect(). Used to survive MariaDB's idle wait_timeout.
bool DatabaseManager::reconnect()
{
#if HAVE_MARIADB
    if (!settingsValid_) {
        return false;
    }
    const DatabaseSettings settings = settings_;  // connect() overwrites members
    return connect(settings);
#else
    return false;
#endif
}

// Runs a statement that has no values in it.
bool DatabaseManager::run_simple(const char* sql, bool allowReconnectRetry)
{
#if HAVE_MARIADB
    if (!connection_) {
        lastError_ = "Not connected.";
        lastErrorCode_ = 0;
        if (!allowReconnectRetry || !reconnect()) {
            return false;
        }
    }
    if (mysql_real_query(connection_, sql, static_cast<unsigned long>(std::strlen(sql))) != 0) {
        lastError_ = mysql_error(connection_);
        lastErrorCode_ = mysql_errno(connection_);
        if (allowReconnectRetry && is_connection_lost_error(lastErrorCode_) && reconnect()) {
            if (mysql_real_query(connection_, sql, static_cast<unsigned long>(std::strlen(sql))) == 0) {
                return true;
            }
            lastError_ = mysql_error(connection_);
            lastErrorCode_ = mysql_errno(connection_);
        }
        return false;
    }
    return true;
#else
    (void)sql;
    (void)allowReconnectRetry;
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

// Runs the statement, transparently reconnecting and retrying ONCE when the
// server dropped the idle connection (MariaDB wait_timeout — "server has
// gone away"). Statements inside an open transaction are never retried: the
// server already rolled the transaction back, so the caller must fail and
// restart it.
bool DatabaseManager::run_statement(const std::string& sql, const std::vector<DbValue>& params, std::vector<DbRow>* rows)
{
#if HAVE_MARIADB
    if (!connection_ && !inTransaction_ && settingsValid_ && !reconnect()) {
        lastError_ = "Not connected.";
        return false;
    }
    // Phase 0 (M24): every statement timed and bucketed; a slow one named.
    const auto startedAt = std::chrono::steady_clock::now();
    const auto finish = [&](bool ok) {
        const long long micros = std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now() - startedAt).count();
        note_statement(micros, ok);
        if (micros >= 200000) {
            // The SQL text only, never the parameters: the values are the
            // players' data, and the text is what an index is built for.
            // 8 Nov 2026: say when it was stopped, not just slow. The evening
            // speed check showed hundreds of item saves "slow" at exactly 3.5
            // seconds: they were waiting on a lock and the database stopped
            // them, so they never saved, and the log did not say so.
            log_warn("db", "slow statement (" + std::to_string(micros / 1000) + "ms" +
                               (ok ? std::string() : std::string(", FAILED: ") + log_abbreviate(lastError_, 80)) +
                               // 19 Dec 2026: the database's own time and the
                               // time its answer took to arrive, told apart.
                               (ok && rows ? ", answer after " + std::to_string(lastAnswerMicros_ / 1000) + "ms, " +
                                                 std::to_string(rows->size()) + " rows fetched in " +
                                                 std::to_string(lastFetchMicros_ / 1000) + "ms"
                                           : std::string()) +
                               "): " + log_abbreviate(sql, 120));
        }
        return ok;
    };
    if (run_statement_once(sql, params, rows)) {
        return finish(true);
    }
    // A "lost connection" that arrived only after the whole read timeout is
    // NOT the idle wait_timeout drop the retry below exists for (that one
    // fails at once). It is a statement that was still running when the
    // client stopped waiting -- and the server carries on and commits it.
    // Running it again would apply an UPDATE or INSERT twice (a double grant
    // or payout) and would double the load of a slow read, so it is reported
    // as failed instead. The next statement reconnects as usual.
    const long long failedAfterMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now() - startedAt).count();
    const long long readTimeoutMs =
        static_cast<long long>(settings_.readTimeoutSeconds > 0     ? settings_.readTimeoutSeconds
                               : settings_.connectTimeoutSeconds > 0 ? settings_.connectTimeoutSeconds
                                                                     : 4) * 1000;
    if (is_connection_lost_error(lastErrorCode_) && failedAfterMs + 250 >= readTimeoutMs) {
        log_warn("db", "statement timed out after " + std::to_string(failedAfterMs) +
                           "ms and was not retried (it may still have run): " + log_abbreviate(sql, 120));
        return finish(false);
    }
    if (inTransaction_ || !is_connection_lost_error(lastErrorCode_) || !reconnect()) {
        return finish(false);
    }
    ++stats_.reconnects;
    if (rows) {
        rows->clear();  // drop any partial result from the failed attempt
    }
    return finish(run_statement_once(sql, params, rows));
#else
    (void)sql;
    (void)params;
    (void)rows;
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

// Runs a statement with values, which are sent apart from the words so nobody
// can slip a command in.
bool DatabaseManager::run_statement_once(const std::string& sql, const std::vector<DbValue>& params, std::vector<DbRow>* rows)
{
#if HAVE_MARIADB
    if (!connection_) {
        lastError_ = "Not connected.";
        lastErrorCode_ = 0;
        return false;
    }

    // A statement already prepared on this connection is reused (one trip to
    // the database instead of two); anything else is prepared now.
    const bool cacheable = is_cacheable_statement(sql);
    MYSQL_STMT* statement = nullptr;
    bool alreadyPrepared = false;
    if (cacheable) {
        const auto cached = statementCache_.find(sql);
        if (cached != statementCache_.end()) {
            statement = cached->second.statement;
            statementLru_.splice(statementLru_.begin(), statementLru_, cached->second.lruPosition);
            alreadyPrepared = true;
        }
    }
    if (!statement) {
        statement = mysql_stmt_init(connection_);
    }
    if (!statement) {
        lastError_ = mysql_error(connection_);
        lastErrorCode_ = mysql_errno(connection_);
        return false;
    }

    bool success = false;
    bool paramCountMismatch = false;
    lastAnswerMicros_ = 0;
    lastFetchMicros_ = 0;
    const auto askedAt = std::chrono::steady_clock::now();
    // Storage that must stay alive until mysql_stmt_execute completes.
    std::vector<MYSQL_BIND> binds(params.size());
    std::vector<long long> signedStorage(params.size());
    std::vector<unsigned long long> unsignedStorage(params.size());
    std::vector<double> doubleStorage(params.size());
    std::vector<unsigned long> lengthStorage(params.size());

    do {
        if (!alreadyPrepared &&
            mysql_stmt_prepare(statement, sql.c_str(), static_cast<unsigned long>(sql.size())) != 0) {
            lastError_ = mysql_stmt_error(statement);
            break;
        }

        // A kept statement remembers the parameter buffers of its last run,
        // and those were locals that are gone. A call that brings a different
        // number of values than the SQL has placeholders is refused here,
        // before anything is sent, just as a freshly prepared statement
        // refused it before the statement cache existed.
        if (mysql_stmt_param_count(statement) != params.size()) {
            paramCountMismatch = true;
            lastError_ = "Statement expects " + std::to_string(mysql_stmt_param_count(statement)) +
                         " value(s) but was given " + std::to_string(params.size()) + ".";
            break;
        }

        if (!params.empty()) {
            std::memset(binds.data(), 0, sizeof(MYSQL_BIND) * binds.size());
            for (std::size_t i = 0; i < params.size(); ++i) {
                MYSQL_BIND& bind = binds[i];
                const DbValue& value = params[i];
                if (std::holds_alternative<std::nullptr_t>(value)) {
                    bind.buffer_type = MYSQL_TYPE_NULL;
                } else if (std::holds_alternative<long long>(value)) {
                    signedStorage[i] = std::get<long long>(value);
                    bind.buffer_type = MYSQL_TYPE_LONGLONG;
                    bind.buffer = &signedStorage[i];
                } else if (std::holds_alternative<unsigned long long>(value)) {
                    unsignedStorage[i] = std::get<unsigned long long>(value);
                    bind.buffer_type = MYSQL_TYPE_LONGLONG;
                    bind.buffer = &unsignedStorage[i];
                    bind.is_unsigned = 1;
                } else if (std::holds_alternative<double>(value)) {
                    doubleStorage[i] = std::get<double>(value);
                    bind.buffer_type = MYSQL_TYPE_DOUBLE;
                    bind.buffer = &doubleStorage[i];
                } else {
                    const std::string& text = std::get<std::string>(value);
                    lengthStorage[i] = static_cast<unsigned long>(text.size());
                    bind.buffer_type = MYSQL_TYPE_STRING;
                    bind.buffer = const_cast<char*>(text.data());
                    bind.buffer_length = lengthStorage[i];
                    bind.length = &lengthStorage[i];
                }
            }
            if (mysql_stmt_bind_param(statement, binds.data()) != 0) {
                lastError_ = mysql_stmt_error(statement);
                break;
            }
        }

        if (mysql_stmt_execute(statement) != 0) {
            lastError_ = mysql_stmt_error(statement);
            break;
        }

        const auto answeredAt = std::chrono::steady_clock::now();
        lastAnswerMicros_ = std::chrono::duration_cast<std::chrono::microseconds>(answeredAt - askedAt).count();

        lastInsertId_ = mysql_stmt_insert_id(statement);
        // Captured here, next to the insert id, because both are properties of
        // the statement that just ran and both are gone the moment another
        // one does. An INSERT IGNORE that affected 0 rows is not a failure --
        // it is the answer.
        lastAffectedRows_ = mysql_stmt_affected_rows(statement);

        if (rows) {
            MYSQL_RES* metadata = mysql_stmt_result_metadata(statement);
            if (!metadata) {
                // Statement produced no result set (e.g. UPDATE via query()).
                success = true;
                break;
            }
            const unsigned int columnCount = mysql_num_fields(metadata);
            mysql_free_result(metadata);

            // Bind every column as text with a fixed-size initial buffer. The
            // connector converts numeric columns to strings during fetch and
            // asserts on zero-length buffers (ma_dtoa), so each column gets
            // real space up front; longer values are re-fetched below.
            constexpr unsigned long kInitialCellBuffer = 256;
            std::vector<MYSQL_BIND> resultBinds(columnCount);
            std::vector<std::vector<char>> resultBuffers(columnCount, std::vector<char>(kInitialCellBuffer));
            std::vector<unsigned long> resultLengths(columnCount, 0);
            std::vector<char> resultNulls(columnCount, 0);
            std::memset(resultBinds.data(), 0, sizeof(MYSQL_BIND) * resultBinds.size());
            for (unsigned int i = 0; i < columnCount; ++i) {
                resultBinds[i].buffer_type = MYSQL_TYPE_STRING;
                resultBinds[i].buffer = resultBuffers[i].data();
                resultBinds[i].buffer_length = kInitialCellBuffer;
                resultBinds[i].length = &resultLengths[i];
                resultBinds[i].is_null = reinterpret_cast<my_bool*>(&resultNulls[i]);
            }
            if (mysql_stmt_bind_result(statement, resultBinds.data()) != 0) {
                lastError_ = mysql_stmt_error(statement);
                break;
            }
            if (mysql_stmt_store_result(statement) != 0) {
                lastError_ = mysql_stmt_error(statement);
                break;
            }

            bool fetchFailed = false;
            while (true) {
                const int fetchResult = mysql_stmt_fetch(statement);
                if (fetchResult == MYSQL_NO_DATA) {
                    break;
                }
                if (fetchResult == 1) {
                    lastError_ = mysql_stmt_error(statement);
                    fetchFailed = true;
                    break;
                }
                // fetchResult is 0 or MYSQL_DATA_TRUNCATED (a cell exceeded
                // the initial buffer; those cells are re-fetched below).
                DbRow row;
                row.columns.resize(columnCount);
                for (unsigned int i = 0; i < columnCount; ++i) {
                    if (resultNulls[i]) {
                        continue;  // stays std::nullopt
                    }
                    const unsigned long cellLength = resultLengths[i];
                    if (cellLength <= kInitialCellBuffer) {
                        row.columns[i] = std::string(resultBuffers[i].data(), cellLength);
                        continue;
                    }
                    // Oversized cell: fetch it again into a big-enough buffer.
                    std::string cell(cellLength, '\0');
                    MYSQL_BIND cellBind{};
                    cellBind.buffer_type = MYSQL_TYPE_STRING;
                    cellBind.buffer = cell.data();
                    cellBind.buffer_length = cellLength;
                    if (mysql_stmt_fetch_column(statement, &cellBind, i, 0) != 0) {
                        lastError_ = mysql_stmt_error(statement);
                        fetchFailed = true;
                        break;
                    }
                    row.columns[i] = std::move(cell);
                }
                if (fetchFailed) {
                    break;
                }
                rows->push_back(std::move(row));
            }
            lastFetchMicros_ = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                                                                     answeredAt).count();
            if (fetchFailed) {
                break;
            }
        }

        success = true;
    } while (false);

    // One capture point covers every failure branch above (prepare, bind,
    // execute, fetch): the code decides whether run_statement() may
    // reconnect-and-retry.
    // 2031 is CR_PARAMS_NOT_BOUND, the code MariaDB gave this mistake before
    // statements were kept.
    lastErrorCode_ = success ? 0U : (paramCountMismatch ? 2031U : mysql_stmt_errno(statement));

    // Kept for next time only when it worked and nothing is left unread on
    // the connection (a result set nobody asked to read is never kept). A
    // statement that failed is closed, and forgotten if it was kept, so the
    // next use prepares it afresh.
    const bool keep = cacheable && success && (rows != nullptr || mysql_stmt_field_count(statement) == 0);
    if (keep) {
        mysql_stmt_free_result(statement);
        if (!alreadyPrepared) {
            if (statementCache_.size() >= kMaxCachedStatements && !statementLru_.empty()) {
                const auto oldest = statementCache_.find(statementLru_.back());
                if (oldest != statementCache_.end()) {
                    mysql_stmt_close(oldest->second.statement);
                    statementCache_.erase(oldest);
                }
                statementLru_.pop_back();
            }
            statementLru_.push_front(sql);
            statementCache_[sql] = CachedStatement{statement, statementLru_.begin()};
        }
    } else {
        if (alreadyPrepared) {
            const auto cached = statementCache_.find(sql);
            if (cached != statementCache_.end()) {
                statementLru_.erase(cached->second.lruPosition);
                statementCache_.erase(cached);
            }
        }
        mysql_stmt_close(statement);
        // A kept statement whose table changed shape since it was prepared
        // (a column added by a set-up ALTER on another connection) is refused
        // with 2057 (CR_NEW_STMT_METADATA) or 1615 (ER_NEED_REPREPARE) before
        // anything is read. It is prepared afresh once; that fresh attempt is
        // not a kept statement, so this cannot repeat.
        if (alreadyPrepared && (lastErrorCode_ == 2057U || lastErrorCode_ == 1615U)) {
            if (rows) {
                rows->clear();
            }
            return run_statement_once(sql, params, rows);
        }
    }
    return success;
#else
    (void)sql;
    (void)params;
    (void)rows;
    lastError_ = "MariaDB support is unavailable in this build.";
    return false;
#endif
}

void DatabaseManager::note_statement(long long micros, bool ok)
{
    ++stats_.statements;
    stats_.statementMicros += static_cast<unsigned long long>(micros < 0 ? 0 : micros);
    if (!ok) {
        ++stats_.failures;
    }
    const long long ms = micros / 1000;
    const int bucket = ms < 1 ? 0 : ms < 5 ? 1 : ms < 20 ? 2 : ms < 50 ? 3 : ms < 200 ? 4 : ms < 1000 ? 5 : 6;
    ++stats_.buckets[bucket];
}

DatabaseManager::Stats DatabaseManager::Stats::minus(const Stats& earlier) const
{
    Stats delta;
    delta.statements = statements - earlier.statements;
    delta.statementMicros = statementMicros - earlier.statementMicros;
    delta.failures = failures - earlier.failures;
    delta.reconnects = reconnects - earlier.reconnects;
    for (int i = 0; i < 7; ++i) {
        delta.buckets[i] = buckets[i] - earlier.buckets[i];
    }
    return delta;
}

// "n=12 t=3.4ms max-bucket=<20" style.
std::string DatabaseManager::Stats::describe() const
{
    std::string text = "stmts=" + std::to_string(statements) + " db=" +
                       std::to_string(statementMicros / 1000) + "." +
                       std::to_string((statementMicros / 100) % 10) + "ms";
    if (failures) {
        text += " failed=" + std::to_string(failures);
    }
    if (reconnects) {
        text += " reconnects=" + std::to_string(reconnects);
    }
    // The histogram only when something was slow enough to be worth a look:
    // a request of twelve sub-millisecond statements needs no breakdown.
    if (buckets[3] + buckets[4] + buckets[5] + buckets[6] > 0) {
        text += " hist[";
        for (int i = 0; i < 7; ++i) {
            if (buckets[i] == 0) {
                continue;
            }
            text += std::string(kBucketNames[i]) + "ms:" + std::to_string(buckets[i]) + " ";
        }
        text.back() = ']';
    }
    return text;
}

bool DatabaseManager::is_local() const
{
    const std::string& host = settings_.host;
    return host.empty() || host == "localhost" || host == "127.0.0.1" || host == "::1" ||
           host.rfind("127.", 0) == 0;
}

}  // namespace cs
