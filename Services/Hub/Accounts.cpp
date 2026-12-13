#include "Accounts.hpp"
#include "Config.hpp"
#include "Security.hpp"

#ifdef _WIN32
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>
#include <array>
#include <chrono>
#include <iostream>
#include <stdexcept>

namespace hub
{
    namespace
    {
        constexpr std::int64_t AccessTtl = 3600, RefreshTtl = 30 * 86400, InviteTtl = 86400;
        constexpr std::int64_t RefreshRetryTtl = 300;
        constexpr std::int64_t RelayInviteTtl = 15 * 60;
        constexpr int MaxRelayDevices = 512;
        constexpr std::string_view RelayInvitePrefix = "relay:";
        constexpr int ApplicationId = 0x4c524832; // LRH2

        std::int64_t Now()
        {
            return std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count();
        }

        std::string TokenHash(std::string_view Token)
        {
            if (Token.size() != 64 || NormalizeId(Token) != Token)
                return {};
            std::array<unsigned char, SHA256_DIGEST_LENGTH> Bytes{};
            if (!SHA256(reinterpret_cast<const unsigned char*>(Token.data()), Token.size(), Bytes.data()))
                throw std::runtime_error("token hash failed");
            return EncodeHex({reinterpret_cast<const char*>(Bytes.data()), Bytes.size()});
        }

        void Execute(sqlite3* Db, const char* Sql)
        {
            if (sqlite3_exec(Db, Sql, nullptr, nullptr, nullptr) != SQLITE_OK)
                throw std::runtime_error("account database operation failed");
        }

        struct Transaction
        {
            sqlite3* Db;
            bool Active = true;

            explicit Transaction(sqlite3* Handle) : Db(Handle)
            {
                Execute(Db, "BEGIN IMMEDIATE");
            }

            void Commit()
            {
                Execute(Db, "COMMIT");
                Active = false;
            }

            ~Transaction()
            {
                if (Active)
                    sqlite3_exec(Db, "ROLLBACK", nullptr, nullptr, nullptr);
            }
        };

        class Query
        {
        public:
            Query(sqlite3* Db, const char* Sql)
            {
                if (sqlite3_prepare_v2(Db, Sql, -1, &Stmt, nullptr) != SQLITE_OK)
                    throw std::runtime_error("cannot prepare account query");
            }

            ~Query()
            {
                sqlite3_finalize(Stmt);
            }

            Query(const Query&) = delete;
            Query& operator=(const Query&) = delete;

            Query& Arg(std::string_view S)
            {
                if (sqlite3_bind_text(Stmt, ++Index, S.data(), static_cast<int>(S.size()),
                        SQLITE_TRANSIENT) != SQLITE_OK)
                    throw std::runtime_error("cannot bind account query");
                return *this;
            }

            Query& Arg(std::int64_t I)
            {
                if (sqlite3_bind_int64(Stmt, ++Index, I) != SQLITE_OK)
                    throw std::runtime_error("cannot bind account number");
                return *this;
            }

            bool Row()
            {
                const auto Rc = sqlite3_step(Stmt);
                if (Rc != SQLITE_ROW && Rc != SQLITE_DONE)
                    throw std::runtime_error("cannot execute account query");
                return Rc == SQLITE_ROW;
            }

            std::string Text(int Column = 0) const
            {
                auto* Value = sqlite3_column_text(Stmt, Column);
                return Value ? reinterpret_cast<const char*>(Value) : "";
            }

            std::int64_t Integer(int Column = 0) const
            {
                return sqlite3_column_int64(Stmt, Column);
            }

        private:
            sqlite3_stmt* Stmt = nullptr;
            int Index = 0;
        };

        int Scalar(sqlite3* Db, const char* Sql)
        {
            Query Query(Db, Sql);
            return Query.Row() ? static_cast<int>(Query.Integer()) : 0;
        }

        std::string AuthFrame(const std::string& Access, const std::string& Refresh,
            std::int64_t AccessSeconds = AccessTtl, std::int64_t RefreshSeconds = RefreshTtl)
        {
            return "AUTH " + Access + " " + Refresh + " " + std::to_string(AccessSeconds) + " " +
                std::to_string(RefreshSeconds);
        }

        auto RefreshToken(std::string_view Purpose, std::string_view Cert, std::string_view Previous,
            std::string_view Secret)
            -> std::string
        {
            const auto Message = std::string(Purpose) + " " + std::string(Cert) + " " + std::string(Previous);
            std::array<unsigned char, SHA256_DIGEST_LENGTH> Bytes{};
            unsigned int Size = 0;
            if (!HMAC(EVP_sha256(), Secret.data(), static_cast<int>(Secret.size()),
                    reinterpret_cast<const unsigned char*>(Message.data()), Message.size(), Bytes.data(), &Size) ||
                Size != Bytes.size())
            {
                throw std::runtime_error("session token generation failed");
            }
            return EncodeHex({reinterpret_cast<const char*>(Bytes.data()), Bytes.size()});
        }
    } // namespace

    Accounts::Accounts(const std::filesystem::path& Path)
    {
        const auto Utf8 = Path.u8string();
        if (sqlite3_open_v2(reinterpret_cast<const char*>(Utf8.c_str()), &Db,
                SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK)
        {
            sqlite3_close(Db);
            throw std::runtime_error("cannot open account database");
        }
        try
        {
            sqlite3_busy_timeout(Db, 100);
            Execute(Db, "PRAGMA foreign_keys=ON");
            Transaction Transaction(Db);
            const auto App = Scalar(Db, "PRAGMA application_id");
            const auto Version = Scalar(Db, "PRAGMA user_version");
            if (Version == 0 && App == 0 && !Scalar(Db, "SELECT count(*) FROM sqlite_master"))
            {
                Execute(Db,
                    "CREATE TABLE accounts(name TEXT PRIMARY KEY,salt TEXT NOT NULL,digest TEXT NOT NULL);"
                    "CREATE TABLE devices(cert TEXT PRIMARY KEY,name TEXT NOT NULL REFERENCES "
                    "accounts(name),label TEXT NOT NULL);"
                    "CREATE INDEX devices_owner ON devices(name);"
                    "CREATE TABLE sessions(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL "
                    "REFERENCES accounts(name),"
                    " cert TEXT NOT NULL,access TEXT NOT NULL UNIQUE,refresh TEXT NOT NULL UNIQUE,"
                    " access_end INTEGER NOT NULL,refresh_end INTEGER NOT NULL,UNIQUE(name,cert));"
                    "CREATE INDEX sessions_expiry ON sessions(refresh_end);"
                    "CREATE TABLE invites(hash TEXT PRIMARY KEY,kind TEXT NOT NULL,expires INTEGER NOT NULL);"
                    "PRAGMA application_id=0x4c524832; PRAGMA user_version=1");
            }
            else if (App != ApplicationId || Version != 1)
            {
                throw std::runtime_error("unsupported account database schema");
            }
            Execute(Db,
                "CREATE TABLE IF NOT EXISTS relay_devices(cert TEXT PRIMARY KEY,label TEXT NOT NULL UNIQUE,"
                "invite_hash TEXT NOT NULL UNIQUE,retry_until INTEGER NOT NULL);"
                "CREATE TABLE IF NOT EXISTS session_refresh_retry(session_id INTEGER PRIMARY KEY "
                "REFERENCES sessions(id) ON DELETE CASCADE,previous TEXT NOT NULL UNIQUE,retry_until INTEGER NOT NULL)");
            Transaction.Commit();
        }
        catch (...)
        {
            sqlite3_close(Db);
            throw;
        }
    }

    Accounts::~Accounts()
    {
        sqlite3_close(Db);
    }

    std::string Accounts::Invite(std::string_view Kind)
    {
        Transaction Txn(Db);
        Query(Db, "DELETE FROM invites WHERE expires<=?").Arg(Now()).Row();
        auto Token = NewTicket();
        Query(Db, "INSERT INTO invites VALUES(?,?,?)")
            .Arg(TokenHash(Token))
            .Arg(Kind)
            .Arg(Now() + InviteTtl)
            .Row();
        Txn.Commit();
        return Token;
    }

    bool Accounts::HasInvite(std::string_view Token, std::string_view Kind)
    {
        return Query(Db, "SELECT 1 FROM invites WHERE hash=? AND kind=? AND expires>?")
            .Arg(TokenHash(Token))
            .Arg(Kind)
            .Arg(Now())
            .Row();
    }

    bool Accounts::ConsumeInvite(std::string_view Token, std::string_view Kind)
    {
        Query(Db, "DELETE FROM invites WHERE hash=? AND kind=? AND expires>?")
            .Arg(TokenHash(Token))
            .Arg(Kind)
            .Arg(Now())
            .Row();
        return sqlite3_changes(Db) == 1;
    }

    std::string Accounts::InviteRelayDevice(std::string_view Name)
    {
        if (!ValidName(Name))
            throw std::runtime_error(
                "device name must use 3-64 lowercase letters, digits, dots, dashes or underscores");
        Transaction Txn(Db);
        if (Query(Db, "SELECT 1 FROM relay_devices WHERE label=?").Arg(Name).Row())
            throw std::runtime_error("device name already registered; revoke it before replacing the device");
        const auto Time = Now();
        const auto Kind = std::string(RelayInvitePrefix) + std::string(Name);
        Query(Db, "DELETE FROM invites WHERE expires<=? OR kind=?").Arg(Time).Arg(Kind).Row();
        if (Scalar(Db, "SELECT count(*) FROM invites WHERE kind GLOB 'relay:*'") >= MaxRelayDevices)
            throw std::runtime_error("too many pending device invitations");
        auto Token = NewTicket();
        Query(Db, "INSERT INTO invites VALUES(?,?,?)")
            .Arg(TokenHash(Token))
            .Arg(Kind)
            .Arg(Time + RelayInviteTtl)
            .Row();
        Txn.Commit();
        return Token;
    }

    bool Accounts::EnrollRelayDevice(std::string_view Token, std::string_view Cert)
    {
        const auto Hash = TokenHash(Token);
        if (Hash.empty())
            return false;
        const auto Time = Now();
        Transaction Txn(Db);
        // An interrupted reply can be retried only by the TLS identity that already redeemed the code.
        if (Query(Db, "SELECT 1 FROM relay_devices WHERE cert=? AND invite_hash=? AND retry_until>?")
                .Arg(Cert)
                .Arg(Hash)
                .Arg(Time)
                .Row())
            return true;
        std::string Name;
        std::int64_t Expires = 0;
        {
            Query Pending(Db,
                "SELECT kind,expires FROM invites WHERE hash=? AND kind GLOB 'relay:*' AND expires>?");
            if (!Pending.Arg(Hash).Arg(Time).Row())
                return false;
            Name = Pending.Text().substr(RelayInvitePrefix.size());
            Expires = Pending.Integer(1);
        }
        if (Scalar(Db, "SELECT count(*) FROM relay_devices") >= MaxRelayDevices)
            return false;
        Query(Db, "INSERT OR IGNORE INTO relay_devices VALUES(?,?,?,?)")
            .Arg(Cert)
            .Arg(Name)
            .Arg(Hash)
            .Arg(Expires)
            .Row();
        if (sqlite3_changes(Db) != 1)
            return false;
        Query(Db, "DELETE FROM invites WHERE hash=?").Arg(Hash).Row();
        Txn.Commit();
        return true;
    }

    bool Accounts::RevokeRelayDevice(std::string_view Name)
    {
        if (!ValidName(Name))
            return false;
        Transaction Txn(Db);
        Query(Db, "DELETE FROM relay_devices WHERE label=?").Arg(Name).Row();
        const auto Removed = sqlite3_changes(Db);
        Query(Db, "DELETE FROM invites WHERE kind=?")
            .Arg(std::string(RelayInvitePrefix) + std::string(Name))
            .Row();
        const bool Changed = Removed || sqlite3_changes(Db);
        Txn.Commit();
        return Changed;
    }

    DeviceList Accounts::RelayDevices()
    {
        DeviceList Result;
        Query Rows(Db, "SELECT cert FROM relay_devices");
        while (Rows.Row())
            Result.insert(Rows.Text());
        return Result;
    }

    std::vector<std::string> Accounts::RelayDeviceNames()
    {
        std::vector<std::string> Result;
        Query Rows(Db, "SELECT label FROM relay_devices ORDER BY label");
        while (Rows.Row())
            Result.push_back(Rows.Text());
        return Result;
    }

    PasswordRecord Accounts::Password(std::string_view Name)
    {
        Query Q(Db, "SELECT salt,digest FROM accounts WHERE name=?");
        if (!Q.Arg(Name).Row())
            return {};
        return {Q.Text(), Q.Text(1)};
    }

    bool Accounts::SetPassword(std::string_view Name, const PasswordRecord& Record, bool Reset)
    {
        Transaction Txn(Db);
        if (Reset)
        {
            Query(Db, "UPDATE accounts SET salt=?,digest=? WHERE name=?")
                .Arg(Record.Salt)
                .Arg(Record.Digest)
                .Arg(Name)
                .Row();
            if (sqlite3_changes(Db) != 1)
                return false;
            Query(Db, "DELETE FROM sessions WHERE name=?").Arg(Name).Row();
        }
        else
        {
            Query(Db, "INSERT OR IGNORE INTO accounts VALUES(?,?,?)")
                .Arg(Name)
                .Arg(Record.Salt)
                .Arg(Record.Digest)
                .Row();
            if (!sqlite3_changes(Db))
                return false;
        }
        Txn.Commit();
        return true;
    }

    std::string Accounts::IssueSession(std::string_view Name, std::string_view Cert)
    {
        const auto Time = Now();
        Query(Db, "DELETE FROM sessions WHERE refresh_end<=? OR (name=? AND cert=?)")
            .Arg(Time)
            .Arg(Name)
            .Arg(Cert)
            .Row();
        auto Access = NewTicket(), Refresh = NewTicket();
        Query(Db,
            "INSERT INTO sessions(name,cert,access,refresh,access_end,refresh_end) SELECT ?,?,?,?,?,? "
            "WHERE (SELECT count(*) FROM sessions WHERE name=?)<64")
            .Arg(Name)
            .Arg(Cert)
            .Arg(TokenHash(Access))
            .Arg(TokenHash(Refresh))
            .Arg(Time + AccessTtl)
            .Arg(Time + RefreshTtl)
            .Arg(Name)
            .Row();
        return sqlite3_changes(Db) ? AuthFrame(Access, Refresh) : "ERR quota";
    }

    std::string Accounts::RegisterUser(std::string_view Token, std::string_view Name,
        const PasswordRecord& Rec, std::string_view Cert)
    {
        Transaction Txn(Db);
        if (!ConsumeInvite(Token, "account"))
            return "ERR denied";
        Query(Db, "INSERT OR IGNORE INTO accounts VALUES(?,?,?)")
            .Arg(Name)
            .Arg(Rec.Salt)
            .Arg(Rec.Digest)
            .Row();
        if (!sqlite3_changes(Db))
            return "ERR denied";
        auto Reply = IssueSession(Name, Cert);
        Txn.Commit();
        return Reply;
    }

    std::string Accounts::SignIn(std::string_view Name, const PasswordRecord& Verified, std::string_view Cert)
    {
        Transaction Txn(Db);
        const auto Record = Password(Name);
        if (Record.Salt != Verified.Salt || Record.Digest.size() != 64 || Verified.Digest.size() != 64 ||
            CRYPTO_memcmp(Record.Digest.data(), Verified.Digest.data(), 64) != 0)
            return "ERR denied";
        auto Reply = IssueSession(Name, Cert);
        Txn.Commit();
        return Reply;
    }

    std::string Accounts::Refresh(std::string_view Token, std::string_view Cert)
    {
        Transaction Txn(Db);
        const auto Time = Now();
        auto Access = NewTicket(), Refresh = NewTicket();
        Query(Db,
            "UPDATE sessions SET access=?,refresh=?,access_end=?,refresh_end=? WHERE refresh=? AND cert=? "
            "AND refresh_end>?")
            .Arg(TokenHash(Access))
            .Arg(TokenHash(Refresh))
            .Arg(Time + AccessTtl)
            .Arg(Time + RefreshTtl)
            .Arg(TokenHash(Token))
            .Arg(Cert)
            .Arg(Time)
            .Row();
        if (!sqlite3_changes(Db))
            return "ERR denied";
        Txn.Commit();
        return AuthFrame(Access, Refresh);
    }

    auto Accounts::RefreshRetry(std::string_view Token, std::string_view Cert, std::string_view Secret)
        -> std::string
    {
        const auto Previous = TokenHash(Token);
        if (Previous.empty())
        {
            return "ERR denied";
        }
        // A lost reply can be regenerated from the authenticated request. SQLite stores only token hashes.
        const auto Access = RefreshToken("lanremote-account-access-v1", Cert, Token, Secret);
        const auto Refresh = RefreshToken("lanremote-account-refresh-v1", Cert, Token, Secret);
        const auto AccessHash = TokenHash(Access);
        const auto RefreshHash = TokenHash(Refresh);
        const auto Time = Now();
        Transaction Txn(Db);
        std::int64_t Session = 0;
        {
            Query Current(Db, "SELECT id FROM sessions WHERE refresh=? AND cert=? AND refresh_end>?");
            if (Current.Arg(Previous).Arg(Cert).Arg(Time).Row())
            {
                Session = Current.Integer();
            }
        }
        if (!Session)
        {
            Query Retry(Db,
                "SELECT s.access_end,s.refresh_end FROM session_refresh_retry r JOIN sessions s ON s.id=r.session_id "
                "WHERE r.previous=? AND r.retry_until>? AND s.cert=? AND s.access=? AND s.refresh=? "
                "AND s.access_end>? AND s.refresh_end>?");
            if (Retry.Arg(Previous).Arg(Time).Arg(Cert).Arg(AccessHash).Arg(RefreshHash).Arg(Time).Arg(Time).Row())
            {
                return AuthFrame(Access, Refresh, Retry.Integer() - Time, Retry.Integer(1) - Time);
            }
            return "ERR denied";
        }
        Query(Db, "UPDATE sessions SET access=?,refresh=?,access_end=?,refresh_end=? WHERE id=?")
            .Arg(AccessHash).Arg(RefreshHash).Arg(Time + AccessTtl).Arg(Time + RefreshTtl).Arg(Session).Row();
        Query(Db, "INSERT INTO session_refresh_retry(session_id,previous,retry_until) VALUES(?,?,?) "
            "ON CONFLICT(session_id) DO UPDATE SET previous=excluded.previous,retry_until=excluded.retry_until")
            .Arg(Session).Arg(Previous).Arg(Time + RefreshRetryTtl).Row();
        Txn.Commit();
        return AuthFrame(Access, Refresh);
    }

    Login Accounts::Authorize(std::string_view Access, std::string_view Cert)
    {
        Query Q(Db, "SELECT id,name FROM sessions WHERE access=? AND cert=? AND access_end>?");
        if (!Q.Arg(TokenHash(Access)).Arg(Cert).Arg(Now()).Row())
            return {};
        return {Q.Integer(), Q.Text(1)};
    }

    bool Accounts::Logout(const Login& Login)
    {
        Query(Db, "DELETE FROM sessions WHERE id=?").Arg(Login.Session).Row();
        return sqlite3_changes(Db) == 1;
    }

    bool Accounts::Bind(const Login& Login, std::string_view Cert, std::string_view Label)
    {
        Transaction Txn(Db);
        Query(Db, "UPDATE devices SET label=? WHERE name=? AND cert=?")
            .Arg(Label)
            .Arg(Login.Account)
            .Arg(Cert)
            .Row();
        if (!sqlite3_changes(Db))
        {
            Query(Db,
                "INSERT OR IGNORE INTO devices SELECT ?,?,? WHERE (SELECT count(*) FROM devices WHERE "
                "name=?)<32")
                .Arg(Cert)
                .Arg(Login.Account)
                .Arg(Label)
                .Arg(Login.Account)
                .Row();
            if (!sqlite3_changes(Db))
                return false;
        }
        Txn.Commit();
        return true;
    }

    bool Accounts::Unbind(const Login& Login, std::string_view Cert)
    {
        Transaction Txn(Db);
        Query(Db, "DELETE FROM devices WHERE name=? AND cert=?").Arg(Login.Account).Arg(Cert).Row();
        if (!sqlite3_changes(Db))
            return false;
        Query(Db, "DELETE FROM sessions WHERE name=? AND cert=?").Arg(Login.Account).Arg(Cert).Row();
        Txn.Commit();
        return true;
    }

    bool Accounts::Bound(const Login& Login, std::string_view Cert)
    {
        return Query(Db,
            "SELECT 1 FROM sessions s JOIN devices d ON d.name=s.name AND d.cert=s.cert "
            "WHERE s.id=? AND s.name=? AND s.cert=? AND s.refresh_end>?")
            .Arg(Login.Session)
            .Arg(Login.Account)
            .Arg(Cert)
            .Arg(Now())
            .Row();
    }

    std::vector<Device> Accounts::Directory(const Login& Login)
    {
        std::vector<Device> Rows;
        Query Q(Db, "SELECT cert,label FROM devices WHERE name=? ORDER BY cert LIMIT 32");
        Q.Arg(Login.Account);
        while (Q.Row())
            Rows.push_back({Q.Text(), Q.Text(1)});
        return Rows;
    }

    int AccountAdmin(const std::filesystem::path& Config, std::string_view Action, std::string_view User)
    {
        auto Settings = LoadConfig(Config);
        if (Settings.AccountDb.empty())
            throw std::runtime_error("account_db is disabled");
        Accounts Db(Settings.AccountDb);
        if (User.empty() && (Action == "invite-account" || Action == "invite-guest"))
        {
            std::cout << Db.Invite(Action == "invite-guest" ? "guest" : "account") << '\n';
            return 0;
        }
        if (Action == "invite-device" || Action == "revoke-device" || Action == "list-devices")
        {
            if (!Settings.DeviceEnrollment)
                throw std::runtime_error("device enrollment is disabled");
            if (Action == "invite-device")
                std::cout << Db.InviteRelayDevice(User) << '\n';
            else if (Action == "revoke-device")
            {
                if (!Db.RevokeRelayDevice(User))
                    throw std::runtime_error("device or pending invitation not found");
            }
            else
            {
                if (!User.empty())
                    throw std::runtime_error("list-devices does not take a name");
                for (const auto& Name : Db.RelayDeviceNames())
                    std::cout << Name << '\n';
            }
            return 0;
        }
        if ((Action != "create-user" && Action != "reset-password") || !ValidName(User))
            throw std::runtime_error(
                "expected invite-account, invite-guest, create-user NAME or reset-password NAME");
        std::string Pass;
        if (!std::getline(std::cin, Pass) || DecodeText(EncodeHex(Pass), 12, 96).empty())
            throw std::runtime_error("supply a 12..96 byte UTF-8 password on standard input");
        auto Salt = NewTicket().substr(0, 32);
        if (!Db.SetPassword(User, {Salt, PasswordDigest(std::move(Pass), Salt)}, Action == "reset-password"))
            throw std::runtime_error("account creation or reset declined");
        return 0;
    }
} // namespace hub
